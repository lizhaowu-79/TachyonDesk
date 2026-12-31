// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

#include <atomic>
#include <chrono>
#include <csignal>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unistd.h>
#include <vector>

#include "HeadlessBackend.h"
#include "PosixAgentServer.h"
#include "PosixFileMan.h"
#include "PosixShell.h"
#ifdef TACHYON_HAS_OPENSSL
#include "OpenSslTls.h"
#include <arpa/inet.h>
#include <sys/socket.h>
#include <thread>
#endif

using namespace tachyon;

// Always evaluates expr even under -DNDEBUG (Release builds).
#define TEST_CHECK(expr)                                                          \
	do {                                                                          \
		if (!(expr)) {                                                            \
			std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #expr);\
			std::abort();                                                         \
		}                                                                         \
	} while (0)

static void TestPosixShell()
{
	std::printf("[START] TestPosixShell\n");
	std::mutex m;
	std::condition_variable cv;
	bool done = false;
	agentproto::ShellExit exitMsg;
	std::string stdoutData;
	std::string stderrData;
	uint32_t stdoutChunks = 0;
	uint32_t stderrChunks = 0;

	PosixShellManager::Callbacks cb;
	cb.onOutput = [&](const agentproto::ShellOutput& out) {
		std::lock_guard<std::mutex> lk(m);
		if (out.stream == agentproto::kStreamStdout) {
			stdoutData.append(reinterpret_cast<const char*>(out.data.data()), out.data.size());
			stdoutChunks++;
		} else {
			stderrData.append(reinterpret_cast<const char*>(out.data.data()), out.data.size());
			stderrChunks++;
		}
	};
	cb.onExit = [&](const agentproto::ShellExit& ex) {
		std::lock_guard<std::mutex> lk(m);
		exitMsg = ex;
		done = true;
		cv.notify_all();
	};

	PosixShellManager mgr(std::move(cb));
	agentproto::ShellStart req;
	req.reqId = 1;
	req.shellType = agentproto::kShellRaw;
	req.command = "echo hello-out; echo hello-err >&2; exit 7";
	auto started = mgr.Start(req);
	TEST_CHECK(started.status == agentproto::kOk);
	TEST_CHECK(started.jobId > 0);
	TEST_CHECK(started.pid > 0);

	{
		std::unique_lock<std::mutex> lk(m);
		bool ok = cv.wait_for(lk, std::chrono::seconds(10), [&] { return done; });
		if (!ok) {
			std::fprintf(stderr, "[TIMEOUT] TestPosixShell waiting for exit (stdout=%zu stderr=%zu)\n",
			             stdoutData.size(), stderrData.size());
			std::abort();
		}
	}
	TEST_CHECK(exitMsg.exitCode == 7);
	TEST_CHECK(exitMsg.reason == agentproto::kExitNormal);
	TEST_CHECK(stdoutData.find("hello-out") != std::string::npos);
	TEST_CHECK(stderrData.find("hello-err") != std::string::npos);
	TEST_CHECK(exitMsg.finalStdoutSeq == stdoutChunks);
	TEST_CHECK(exitMsg.finalStderrSeq == stderrChunks);
	std::printf("[PASS] TestPosixShell\n");
}

static void TestPosixFileMan()
{
	std::printf("[START] TestPosixFileMan\n");
	TEST_CHECK(!PosixFileManServer::IsAcceptablePosixPath("relative/path"));
	TEST_CHECK(!PosixFileManServer::IsAcceptablePosixPath("/tmp/../etc/passwd"));
	TEST_CHECK(PosixFileManServer::IsAcceptablePosixPath("/tmp/tachyon-test"));

	std::mutex m;
	std::condition_variable cv;
	struct Msg {
		uint8_t subtype;
		std::vector<uint8_t> payload;
	};
	std::vector<Msg> msgs;

	PosixFileManServer::Callbacks cb;
	cb.send = [&](extmsg::ExtPriority, uint8_t subtype, const std::vector<uint8_t>& payload) {
		std::lock_guard<std::mutex> lk(m);
		msgs.push_back(Msg{subtype, payload});
		cv.notify_all();
		return true;
	};

	auto msgCount = [&]() -> size_t {
		std::lock_guard<std::mutex> lk(m);
		return msgs.size();
	};
	auto waitReply = [&](size_t prevCount, const char* step) -> Msg {
		std::unique_lock<std::mutex> lk(m);
		bool ok = cv.wait_for(lk, std::chrono::seconds(5), [&] { return msgs.size() > prevCount; });
		if (!ok) {
			std::fprintf(stderr, "[TIMEOUT] TestPosixFileMan waiting for %s (msgs=%zu prev=%zu)\n",
			             step, msgs.size(), prevCount);
			std::abort();
		}
		return msgs[prevCount];
	};

	PosixFileManServer fm(std::move(cb));
	fm.Start();

	const std::string dir = "/tmp/tachyon_fm_test_" + std::to_string(::getpid());
	const std::string file = dir + "/hello.txt";
	const std::string renamed = dir + "/world.txt";

	// MkDir
	{
		size_t c = msgCount();
		auto p = fileman::EncodePathRequest(1, dir);
		fm.OnMessage(fileman::kMkDir, p);
		Msg r = waitReply(c, "kMkDir");
		fileman::ReplyHeader hdr;
		size_t off = 0;
		TEST_CHECK(fileman::DecodeReplyHeader(r.payload.data(), r.payload.size(), hdr, off));
		TEST_CHECK(hdr.status == fileman::kOk);
	}

	// OpenWrite -> Write -> CloseWrite
	uint32_t wh = 0;
	{
		size_t c = msgCount();
		fileman::OpenWriteRequest ow;
		ow.reqId = 2;
		ow.path = file;
		ow.size = 5;
		ow.flags = fileman::kWriteOverwrite;
		auto p = fileman::EncodeOpenWrite(ow);
		fm.OnMessage(fileman::kOpenWrite, p);
		Msg r = waitReply(c, "kOpenWrite");
		fileman::ReplyHeader hdr;
		size_t off = 0;
		TEST_CHECK(fileman::DecodeReplyHeader(r.payload.data(), r.payload.size(), hdr, off));
		TEST_CHECK(hdr.status == fileman::kOk);
		fileman::OpenWriteReply owr;
		TEST_CHECK(fileman::DecodeOpenWriteReply(r.payload.data() + off, r.payload.size() - off, owr));
		wh = owr.handle;
		TEST_CHECK(wh > 0);
	}
	{
		size_t c = msgCount();
		const char* text = "hello";
		auto p = fileman::EncodeWrite({wh, 0}, reinterpret_cast<const uint8_t*>(text), 5);
		fm.OnMessage(fileman::kWrite, p);
		Msg r = waitReply(c, "kWrite");
		TEST_CHECK(r.subtype == fileman::kWriteAck);
		fileman::WriteAck ack;
		TEST_CHECK(fileman::DecodeWriteAck(r.payload.data(), r.payload.size(), ack));
		TEST_CHECK(ack.status == fileman::kOk && ack.written == 5);
	}
	{
		size_t c = msgCount();
		auto p = fileman::EncodeCloseWrite({3, wh, 0, true});
		fm.OnMessage(fileman::kCloseWrite, p);
		Msg r = waitReply(c, "kCloseWrite");
		fileman::ReplyHeader hdr;
		size_t off = 0;
		TEST_CHECK(fileman::DecodeReplyHeader(r.payload.data(), r.payload.size(), hdr, off));
		TEST_CHECK(hdr.status == fileman::kOk);
	}

	// Rename
	{
		size_t c = msgCount();
		auto p = fileman::EncodeRename({4, file, renamed});
		fm.OnMessage(fileman::kRename, p);
		Msg r = waitReply(c, "kRename");
		fileman::ReplyHeader hdr;
		size_t off = 0;
		TEST_CHECK(fileman::DecodeReplyHeader(r.payload.data(), r.payload.size(), hdr, off));
		TEST_CHECK(hdr.status == fileman::kOk);
	}

	// Stat renamed
	{
		size_t c = msgCount();
		auto p = fileman::EncodePathRequest(5, renamed);
		fm.OnMessage(fileman::kStat, p);
		Msg r = waitReply(c, "kStat");
		fileman::ReplyHeader hdr;
		size_t off = 0;
		TEST_CHECK(fileman::DecodeReplyHeader(r.payload.data(), r.payload.size(), hdr, off));
		TEST_CHECK(hdr.status == fileman::kOk);
		fileman::Entry e;
		TEST_CHECK(fileman::DecodeStat(r.payload.data() + off, r.payload.size() - off, e));
		TEST_CHECK(e.size == 5);
	}

	// Delete dir recursively
	{
		size_t c = msgCount();
		auto p = fileman::EncodePathRequest(6, dir);
		fm.OnMessage(fileman::kDelete, p);
		Msg r = waitReply(c, "kDelete");
		fileman::ReplyHeader hdr;
		size_t off = 0;
		TEST_CHECK(fileman::DecodeReplyHeader(r.payload.data(), r.payload.size(), hdr, off));
		TEST_CHECK(hdr.status == fileman::kOk);
	}

	fm.Stop();
	std::printf("[PASS] TestPosixFileMan\n");
}

static void TestPosixAgentAuthAndClipboard()
{
	std::printf("[START] TestPosixAgentAuthAndClipboard\n");
	std::vector<std::pair<uint8_t, std::vector<uint8_t>>> sent;
	HeadlessInput input;
	HeadlessClipboard clip;
	HeadlessUiTree ui;

	PosixAgentServer::Config cfg;
	cfg.allowShell = true;
	cfg.allowClipboard = true;
	cfg.agentToken = "secret-token";

	PosixAgentServer::Callbacks cb;
	cb.send = [&](extmsg::ExtPriority, uint8_t subtype, const std::vector<uint8_t>& payload) {
		sent.emplace_back(subtype, payload);
		return true;
	};

	PosixAgentServer srv(cfg, cb, &input, &clip, &ui);
	srv.OnConnected();
	TEST_CHECK(sent.size() == 1 && sent[0].first == agentproto::kCaps);
	agentproto::Caps caps;
	TEST_CHECK(agentproto::DecodeCaps(sent[0].second.data(), sent[0].second.size(), caps));
	TEST_CHECK(caps.authRequired);
	TEST_CHECK((caps.capMask & agentproto::kCapShell) != 0);

	// Bad HMAC rejected
	{
		agentproto::AuthReq bad;
		bad.hmac.fill(0xAA);
		auto p = agentproto::EncodeAuthReq(bad);
		srv.OnMessage(agentproto::kAuthReq, p);
		agentproto::AuthResp resp;
		TEST_CHECK(agentproto::DecodeAuthResp(sent.back().second.data(), sent.back().second.size(), resp));
		TEST_CHECK(resp.status == agentproto::kErrAuthFailed);
	}

	// Valid HMAC accepted
	{
		agentproto::AuthReq good;
		good.hmac = PosixAgentServer::ComputeAuthHmac("secret-token", caps.nonce);
		auto p = agentproto::EncodeAuthReq(good);
		srv.OnMessage(agentproto::kAuthReq, p);
		agentproto::AuthResp resp;
		TEST_CHECK(agentproto::DecodeAuthResp(sent.back().second.data(), sent.back().second.size(), resp));
		TEST_CHECK(resp.status == agentproto::kOk);
	}

	// Clipboard set + get
	{
		auto p = agentproto::EncodeClipboardSet({10, "tachyon-clip"});
		srv.OnMessage(agentproto::kClipboardSet, p);
		agentproto::ActionReply ar;
		TEST_CHECK(agentproto::DecodeActionReply(sent.back().second.data(), sent.back().second.size(), ar));
		TEST_CHECK(ar.status == agentproto::kOk);
	}
	{
		auto p = agentproto::EncodeClipboardGet({11, 1024});
		srv.OnMessage(agentproto::kClipboardGet, p);
		agentproto::ClipboardData cd;
		TEST_CHECK(agentproto::DecodeClipboardData(sent.back().second.data(), sent.back().second.size(), cd));
		TEST_CHECK(cd.status == agentproto::kOk && cd.text == "tachyon-clip");
	}

	std::printf("[PASS] TestPosixAgentAuthAndClipboard\n");
}

#ifdef TACHYON_HAS_OPENSSL
static void TestOpenSslVeNCrypt()
{
	std::printf("[START] TestOpenSslVeNCrypt\n");
	OpenSslTlsContext tls;
	std::string err;
	TEST_CHECK(tls.Init("", "", err));
	TEST_CHECK(!tls.FingerprintSha256().empty());

	int sv[2];
	TEST_CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
	int pumpPair[2];
	TEST_CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, pumpPair) == 0);

	std::atomic<bool> pumpRunning{true};
	std::thread serverThread([&]() {
		std::string serr;
		SSL* srvSsl = tls.AcceptVeNCrypt(sv[0], false /* X509None */, serr);
		TEST_CHECK(srvSsl != nullptr);
		OpenSslTlsContext::RunTlsPump(sv[0], pumpPair[1], srvSsl, &pumpRunning);
	});

	// Client performs VeNCrypt 0.2 negotiation (matches viewer/ClientConnectionTLS.cpp)
	uint16_t srvVerNet = 0;
	TEST_CHECK(::recv(sv[1], &srvVerNet, 2, MSG_WAITALL) == 2);
	TEST_CHECK(ntohs(srvVerNet) == 0x0002);
	uint16_t cliVerNet = htons(0x0002);
	TEST_CHECK(::send(sv[1], &cliVerNet, 2, 0) == 2);
	uint8_t verStatus = 1;
	TEST_CHECK(::recv(sv[1], &verStatus, 1, MSG_WAITALL) == 1 && verStatus == 0);

	uint8_t count = 0;
	TEST_CHECK(::recv(sv[1], &count, 1, MSG_WAITALL) == 1 && count == 1);
	uint32_t subNet = 0;
	TEST_CHECK(::recv(sv[1], &subNet, 4, MSG_WAITALL) == 4 && ntohl(subNet) == 260);
	TEST_CHECK(::send(sv[1], &subNet, 4, 0) == 4);
	uint8_t ack = 0;
	TEST_CHECK(::recv(sv[1], &ack, 1, MSG_WAITALL) == 1 && ack == 1);

	// Client OpenSSL handshake
	SSL_CTX* cliCtx = SSL_CTX_new(TLS_client_method());
	TEST_CHECK(cliCtx != nullptr);
	SSL_CTX_set_verify(cliCtx, SSL_VERIFY_NONE, nullptr);
	SSL* cliSsl = SSL_new(cliCtx);
	TEST_CHECK(cliSsl != nullptr);
	TEST_CHECK(SSL_set_fd(cliSsl, sv[1]) == 1);
	TEST_CHECK(SSL_connect(cliSsl) == 1);

	// Verify encrypted payload reaches the server plaintext socketpair end
	const char* ping = "vencrypt-ok";
	TEST_CHECK(SSL_write(cliSsl, ping, 11) == 11);
	char got[16] = {};
	TEST_CHECK(::recv(pumpPair[0], got, 11, MSG_WAITALL) == 11);
	TEST_CHECK(std::memcmp(got, ping, 11) == 0);

	// Verify reverse direction (server plaintext -> client encrypted)
	const char* pong = "reply-ok";
	TEST_CHECK(::send(pumpPair[0], pong, 8, 0) == 8);
	char got2[16] = {};
	TEST_CHECK(SSL_read(cliSsl, got2, 8) == 8);
	TEST_CHECK(std::memcmp(got2, pong, 8) == 0);

	pumpRunning.store(false);
	SSL_shutdown(cliSsl);
	SSL_free(cliSsl);
	SSL_CTX_free(cliCtx);
	::close(sv[1]);
	::close(pumpPair[0]);
	serverThread.join();

	std::printf("[PASS] TestOpenSslVeNCrypt\n");
}
#endif

int main()
{
	std::signal(SIGPIPE, SIG_IGN);
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	std::setvbuf(stderr, nullptr, _IONBF, 0);
	TestPosixShell();
	TestPosixFileMan();
	TestPosixAgentAuthAndClipboard();
#ifdef TACHYON_HAS_OPENSSL
	TestOpenSslVeNCrypt();
#endif
	std::printf("All unix core tests passed.\n");
	return 0;
}
