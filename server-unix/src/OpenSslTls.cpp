// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

#ifdef TACHYON_HAS_OPENSSL

#include "OpenSslTls.h"

#include <openssl/bn.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

namespace tachyon {

namespace {

constexpr uint32_t kSecTypeX509None = 260;
constexpr uint32_t kSecTypeX509Vnc  = 261;

std::string LastOpenSslError()
{
	unsigned long err = ERR_get_error();
	if (err == 0)
		return "unknown OpenSSL error";
	char buf[256] = {};
	ERR_error_string_n(err, buf, sizeof(buf));
	return buf;
}

bool SendAllRaw(int fd, const void* data, size_t len)
{
	const uint8_t* p = static_cast<const uint8_t*>(data);
	size_t off = 0;
	while (off < len) {
		ssize_t n = ::send(fd, p + off, len - off, MSG_NOSIGNAL);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		if (n == 0)
			return false;
		off += static_cast<size_t>(n);
	}
	return true;
}

bool RecvAllRaw(int fd, void* data, size_t len)
{
	uint8_t* p = static_cast<uint8_t*>(data);
	size_t off = 0;
	while (off < len) {
		ssize_t n = ::recv(fd, p + off, len - off, 0);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		if (n == 0)
			return false;
		off += static_cast<size_t>(n);
	}
	return true;
}

bool FileExists(const std::string& path)
{
	return !path.empty() && ::access(path.c_str(), R_OK) == 0;
}

} // namespace

OpenSslTlsContext::OpenSslTlsContext() = default;

OpenSslTlsContext::~OpenSslTlsContext()
{
	if (m_ctx) {
		SSL_CTX_free(m_ctx);
		m_ctx = nullptr;
	}
}

void OpenSslTlsContext::UpdateFingerprint(X509* cert)
{
	unsigned char md[EVP_MAX_MD_SIZE];
	unsigned int mdLen = 0;
	if (!X509_digest(cert, EVP_sha256(), md, &mdLen))
		return;
	std::string hex;
	hex.reserve(mdLen * 3);
	static const char kHex[] = "0123456789ABCDEF";
	for (unsigned int i = 0; i < mdLen; ++i) {
		if (i > 0)
			hex.push_back(':');
		hex.push_back(kHex[(md[i] >> 4) & 0x0F]);
		hex.push_back(kHex[md[i] & 0x0F]);
	}
	m_fingerprintSha256 = std::move(hex);
}

bool OpenSslTlsContext::GenerateSelfSigned(const std::string& saveCertPath,
                                           const std::string& saveKeyPath,
                                           std::string& errOut)
{
	EVP_PKEY* pkey = nullptr;
	X509* cert = X509_new();
	if (!cert) {
		errOut = "failed to allocate X509";
		return false;
	}

#if OPENSSL_VERSION_NUMBER >= 0x30000000L
	pkey = EVP_RSA_gen(2048);
	if (!pkey) {
		X509_free(cert);
		errOut = "EVP_RSA_gen failed: " + LastOpenSslError();
		return false;
	}
#else
	pkey = EVP_PKEY_new();
	BIGNUM* bn = BN_new();
	RSA* rsa = RSA_new();
	if (!pkey || !bn || !rsa) {
		if (pkey) EVP_PKEY_free(pkey);
		if (bn) BN_free(bn);
		if (rsa) RSA_free(rsa);
		X509_free(cert);
		errOut = "failed to allocate OpenSSL objects";
		return false;
	}
	BN_set_word(bn, RSA_F4);
	if (RSA_generate_key_ex(rsa, 2048, bn, nullptr) != 1 ||
	    EVP_PKEY_assign_RSA(pkey, rsa) != 1) {
		BN_free(bn);
		RSA_free(rsa);
		EVP_PKEY_free(pkey);
		X509_free(cert);
		errOut = "RSA key generation failed: " + LastOpenSslError();
		return false;
	}
	BN_free(bn); // rsa is now owned by pkey
#endif

	X509_set_version(cert, 2);
	ASN1_INTEGER_set(X509_get_serialNumber(cert), 1);
	X509_gmtime_adj(X509_get_notBefore(cert), 0);
	X509_gmtime_adj(X509_get_notAfter(cert), 60L * 60L * 24L * 365L * 5L);
	X509_set_pubkey(cert, pkey);

	X509_NAME* name = X509_get_subject_name(cert);
	X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
	                           reinterpret_cast<const unsigned char*>("TachyonDesk-Unix"), -1, -1, 0);
	X509_set_issuer_name(cert, name);

	if (X509_sign(cert, pkey, EVP_sha256()) == 0) {
		EVP_PKEY_free(pkey);
		X509_free(cert);
		errOut = "X509_sign failed: " + LastOpenSslError();
		return false;
	}

	bool ok = (SSL_CTX_use_certificate(m_ctx, cert) == 1) &&
	          (SSL_CTX_use_PrivateKey(m_ctx, pkey) == 1) &&
	          (SSL_CTX_check_private_key(m_ctx) == 1);
	if (!ok) {
		errOut = "failed to attach generated cert/key: " + LastOpenSslError();
		EVP_PKEY_free(pkey);
		X509_free(cert);
		return false;
	}

	UpdateFingerprint(cert);

	if (!saveCertPath.empty() && !saveKeyPath.empty()) {
		if (FILE* f = std::fopen(saveCertPath.c_str(), "wb")) {
			PEM_write_X509(f, cert);
			std::fclose(f);
		}
		if (FILE* f = std::fopen(saveKeyPath.c_str(), "wb")) {
			PEM_write_PrivateKey(f, pkey, nullptr, nullptr, 0, nullptr, nullptr);
			std::fclose(f);
		}
	}

	EVP_PKEY_free(pkey);
	X509_free(cert);
	return true;
}

bool OpenSslTlsContext::Init(const std::string& certPath, const std::string& keyPath,
                             std::string& errOut)
{
	m_ctx = SSL_CTX_new(TLS_server_method());
	if (!m_ctx) {
		errOut = "SSL_CTX_new failed: " + LastOpenSslError();
		return false;
	}

	SSL_CTX_set_min_proto_version(m_ctx, TLS1_2_VERSION);

	if (FileExists(certPath) && FileExists(keyPath)) {
		if (SSL_CTX_use_certificate_file(m_ctx, certPath.c_str(), SSL_FILETYPE_PEM) != 1 ||
		    SSL_CTX_use_PrivateKey_file(m_ctx, keyPath.c_str(), SSL_FILETYPE_PEM) != 1 ||
		    SSL_CTX_check_private_key(m_ctx) != 1) {
			errOut = "failed to load TLS cert/key: " + LastOpenSslError();
			return false;
		}
		if (FILE* f = std::fopen(certPath.c_str(), "rb")) {
			if (X509* cert = PEM_read_X509(f, nullptr, nullptr, nullptr)) {
				UpdateFingerprint(cert);
				X509_free(cert);
			}
			std::fclose(f);
		}
		return true;
	}

	return GenerateSelfSigned(certPath, keyPath, errOut);
}

SSL* OpenSslTlsContext::AcceptVeNCrypt(int rawFd, bool needVncAuth, std::string& errOut) const
{
	if (!m_ctx) {
		errOut = "TLS context not initialized";
		return nullptr;
	}

	// 1. Version negotiation (server offers 0.2 = 0x0002 big-endian)
	const uint16_t srvVer = htons(0x0002);
	if (!SendAllRaw(rawFd, &srvVer, sizeof(srvVer))) {
		errOut = "failed to send VeNCrypt version";
		return nullptr;
	}
	uint16_t cliVerNet = 0;
	if (!RecvAllRaw(rawFd, &cliVerNet, sizeof(cliVerNet))) {
		errOut = "failed to read client VeNCrypt version";
		return nullptr;
	}
	if (ntohs(cliVerNet) < 0x0002) {
		const uint8_t status = 1; // unsupported
		(void)SendAllRaw(rawFd, &status, sizeof(status));
		errOut = "VeNCrypt version unsupported";
		return nullptr;
	}
	{
		const uint8_t status = 0; // supported
		if (!SendAllRaw(rawFd, &status, sizeof(status))) {
			errOut = "failed to send VeNCrypt version status";
			return nullptr;
		}
	}

	// 2. Sub-type negotiation (260 = X509None, 261 = X509Vnc)
	const uint32_t offered = needVncAuth ? kSecTypeX509Vnc : kSecTypeX509None;
	uint8_t buf[5];
	buf[0] = 1; // count
	const uint32_t offeredNet = htonl(offered);
	std::memcpy(buf + 1, &offeredNet, sizeof(offeredNet));
	if (!SendAllRaw(rawFd, buf, sizeof(buf))) {
		errOut = "failed to send VeNCrypt sub-type list";
		return nullptr;
	}

	uint32_t chosenNet = 0;
	if (!RecvAllRaw(rawFd, &chosenNet, sizeof(chosenNet))) {
		errOut = "failed to read client VeNCrypt sub-type";
		return nullptr;
	}
	if (ntohl(chosenNet) != offered) {
		const uint8_t ack = 0;
		(void)SendAllRaw(rawFd, &ack, sizeof(ack));
		errOut = "VeNCrypt sub-type mismatch";
		return nullptr;
	}
	{
		const uint8_t ack = 1; // proceed to TLS handshake
		if (!SendAllRaw(rawFd, &ack, sizeof(ack))) {
			errOut = "failed to send VeNCrypt ack";
			return nullptr;
		}
	}

	// 3. OpenSSL server TLS handshake
	SSL* ssl = SSL_new(m_ctx);
	if (!ssl) {
		errOut = "SSL_new failed: " + LastOpenSslError();
		return nullptr;
	}
	if (SSL_set_fd(ssl, rawFd) != 1 || SSL_accept(ssl) != 1) {
		errOut = "SSL_accept failed: " + LastOpenSslError();
		SSL_free(ssl);
		return nullptr;
	}
	return ssl;
}

void OpenSslTlsContext::RunTlsPump(int rawFd, int plainFd, SSL* ssl,
                                   const std::atomic<bool>* runningFlag)
{
	std::vector<uint8_t> buf(32 * 1024);

	while (!runningFlag || runningFlag->load()) {
		struct pollfd fds[2]{};
		fds[0].fd = rawFd;
		fds[0].events = POLLIN;
		fds[1].fd = plainFd;
		fds[1].events = POLLIN;

		int rc = ::poll(fds, 2, 100);
		if (rc < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (rc == 0)
			continue;

		// Encrypted -> plaintext
		if (fds[0].revents & (POLLIN | POLLERR | POLLHUP)) {
			do {
				int n = SSL_read(ssl, buf.data(), static_cast<int>(buf.size()));
				if (n > 0) {
					if (!SendAllRaw(plainFd, buf.data(), static_cast<size_t>(n)))
						goto done;
				} else {
					int err = SSL_get_error(ssl, n);
					if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE)
						break;
					goto done;
				}
			} while (SSL_pending(ssl) > 0);
		}

		// Plaintext -> encrypted
		if (fds[1].revents & (POLLIN | POLLERR | POLLHUP)) {
			ssize_t n = ::recv(plainFd, buf.data(), buf.size(), 0);
			if (n <= 0)
				break;
			int off = 0;
			while (off < n) {
				int w = SSL_write(ssl, buf.data() + off, static_cast<int>(n - off));
				if (w > 0) {
					off += w;
				} else {
					int err = SSL_get_error(ssl, w);
					if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE)
						continue;
					goto done;
				}
			}
		}
	}

done:
	SSL_shutdown(ssl);
	SSL_free(ssl);
	::close(rawFd);
	::close(plainFd);
}

} // namespace tachyon

#endif // TACHYON_HAS_OPENSSL
