// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

// OpenSSL-backed VeNCrypt 0.2 TLS wrapper for tachyon-server-unix.
// Matches the exact wire handshake in server/server/vncclient.cpp:
//   - RFB security type 19 (VeNCrypt)
//   - Version 0.2 (0x0002 big-endian)
//   - Sub-type 260 (X509None) or 261 (X509Vnc)

#pragma once

#ifdef TACHYON_HAS_OPENSSL

#include <openssl/ssl.h>

#include <atomic>
#include <cstdint>
#include <string>

namespace tachyon {

class OpenSslTlsContext {
public:
	OpenSslTlsContext();
	~OpenSslTlsContext();

	OpenSslTlsContext(const OpenSslTlsContext&) = delete;
	OpenSslTlsContext& operator=(const OpenSslTlsContext&) = delete;

	// Loads cert/key PEM files if provided and both exist; otherwise generates
	// a self-signed RSA 2048-bit certificate in memory (and saves to disk if
	// paths are non-empty).
	bool Init(const std::string& certPath, const std::string& keyPath, std::string& errOut);

	SSL_CTX* Ctx() const { return m_ctx; }
	const std::string& FingerprintSha256() const { return m_fingerprintSha256; }

	// Performs the VeNCrypt 0.2 negotiation (after client selected type 19)
	// followed by SSL_accept() on rawFd. Returns an owning SSL* on success.
	SSL* AcceptVeNCrypt(int rawFd, bool needVncAuth, std::string& errOut) const;

	// Performs bidirectional encrypted <-> plaintext pumping between rawFd
	// (TLS) and plainFd (LibVNCServer socketpair end) until EOF or runningFlag turns false.
	static void RunTlsPump(int rawFd, int plainFd, SSL* ssl, const std::atomic<bool>* runningFlag = nullptr);

private:
	bool GenerateSelfSigned(const std::string& saveCertPath, const std::string& saveKeyPath,
	                        std::string& errOut);
	void UpdateFingerprint(X509* cert);

	SSL_CTX* m_ctx = nullptr;
	std::string m_fingerprintSha256;
};

} // namespace tachyon

#endif // TACHYON_HAS_OPENSSL
