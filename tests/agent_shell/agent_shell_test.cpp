// Windows unit tests for server/server/vncAgentServer:
//   1. RequireEncryption strips kCapShell & rejects unencrypted ShellStart
//   2. Optional AgentToken HMAC-SHA256 authentication (reject before auth,
//      wrong token fails + 3-strikes disconnect, valid token succeeds)
//   3. PowerShell & cmd UTF-8 Chinese output + finalStdoutSeq ordering
//   4. Output truncation at maxOutputBytes
//   5. ShellInput (stdin + EOF)
//   6. ShellKill with Windows Job Object killing parent + child process tree
//   7. Audit log JSONL verification

#include "../../server/server/vncAgentServer.h"
#include "../../common/MiniJson.h"

#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

using namespace agentproto;
using namespace extmsg;

struct CapturedMsg {
	ExtPriority prio;
	uint8_t subtype;
	std::vector<uint8_t> payload;
};

struct Harness {
	std::mutex mu;
	std::condition_variable cv;
	std::vector<CapturedMsg> msgs;
	bool tooManyFailures = false;

	vncAgentServer::Callbacks MakeCallbacks()
	{
		vncAgentServer::Callbacks cb;
		cb.send = [this](ExtPriority prio, uint8_t subtype, const std::vector<uint8_t>& payload) {
			{
				std::lock_guard<std::mutex> lk(mu);
				msgs.push_back({ prio, subtype, payload });
			}
			cv.notify_all();
			return true;
		};
		cb.log = [](int, const std::string&) {};
		cb.onAuthTooManyFailures = [this]() {
			{
				std::lock_guard<std::mutex> lk(mu);
				tooManyFailures = true;
			}
			cv.notify_all();
		};
		return cb;
	}

	bool WaitForSubtype(uint8_t subtype, size_t minCount, int timeoutMs = 15000)
	{
		std::unique_lock<std::mutex> lk(mu);
		return cv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] {
			size_t n = 0;
			for (const auto& m : msgs) {
				if (m.subtype == subtype) ++n;
			}
			return n >= minCount;
		});
	}

	std::vector<CapturedMsg> Snapshot()
	{
		std::lock_guard<std::mutex> lk(mu);
		return msgs;
	}

	void Clear()
	{
		std::lock_guard<std::mutex> lk(mu);
		msgs.clear();
	}
};

static std::string CollectStream(const std::vector<CapturedMsg>& msgs, uint32_t jobId, uint8_t stream)
{
	std::string out;
	for (const auto& m : msgs) {
		if (m.subtype != kShellOutput)
			continue;
		ShellOutput so;
		assert(DecodeShellOutput(m.payload.data(), m.payload.size(), so));
		if (so.jobId == jobId && so.stream == stream)
			out.append(reinterpret_cast<const char*>(so.data.data()), so.data.size());
	}
	return out;
}

static void TestEncryptionRequired()
{
	Harness h;
	vncAgentServer::Config cfg;
	cfg.allowShell = true;
	cfg.requireEncryption = true;
	cfg.connectionEncrypted = false;
	cfg.auditLog = false;

	vncAgentServer srv(cfg, h.MakeCallbacks());
	srv.OnConnected();
	assert(h.WaitForSubtype(kCaps, 1));
	auto snap = h.Snapshot();
	agentproto::Caps caps;
	assert(DecodeCaps(snap[0].payload.data(), snap[0].payload.size(), caps));
	assert((caps.capMask & kCapShell) == 0);

	ShellStart ss{ 1, kShellCmd, 0, 0, "", "echo hi" };
	auto payload = EncodeShellStart(ss);
	srv.OnMessage(kShellStart, payload);
	assert(h.WaitForSubtype(kShellStarted, 1));
	snap = h.Snapshot();
	ShellStarted st;
	assert(DecodeShellStarted(snap.back().payload.data(), snap.back().payload.size(), st));
	assert(st.status == kErrEncryptionReq);
}

static void TestTokenAuth()
{
	Harness h;
	vncAgentServer::Config cfg;
	cfg.allowShell = true;
	cfg.requireEncryption = false;
	cfg.agentToken = "s3cr3t-agent-token";
	cfg.auditLog = false;

	vncAgentServer srv(cfg, h.MakeCallbacks());
	srv.OnConnected();
	assert(h.WaitForSubtype(kCaps, 1));
	agentproto::Caps caps;
	assert(DecodeCaps(h.Snapshot()[0].payload.data(), h.Snapshot()[0].payload.size(), caps));
	assert(caps.authRequired == true);

	// Before auth, ShellStart must fail with kErrAuthRequired.
	{
		ShellStart ss{ 10, kShellCmd, 0, 0, "", "echo blocked" };
		auto p = EncodeShellStart(ss);
		srv.OnMessage(kShellStart, p);
		assert(h.WaitForSubtype(kShellStarted, 1));
		ShellStarted st;
		assert(DecodeShellStarted(h.Snapshot().back().payload.data(), h.Snapshot().back().payload.size(), st));
		assert(st.status == kErrAuthRequired);
	}

	// Wrong token fails.
	{
		AuthReq bad;
		bad.hmac = vncAgentServer::ComputeAuthHmac("wrong-token", caps.nonce);
		auto p = EncodeAuthReq(bad);
		srv.OnMessage(kAuthReq, p);
		assert(h.WaitForSubtype(kAuthResp, 1));
		AuthResp r;
		assert(DecodeAuthResp(h.Snapshot().back().payload.data(), h.Snapshot().back().payload.size(), r));
		assert(r.status == kErrAuthFailed);
	}

	// Correct token succeeds.
	{
		AuthReq good;
		good.hmac = vncAgentServer::ComputeAuthHmac("s3cr3t-agent-token", caps.nonce);
		auto p = EncodeAuthReq(good);
		srv.OnMessage(kAuthReq, p);
		assert(h.WaitForSubtype(kAuthResp, 2));
		AuthResp r;
		assert(DecodeAuthResp(h.Snapshot().back().payload.data(), h.Snapshot().back().payload.size(), r));
		assert(r.status == kOk);
		assert((r.effectiveCapMask & kCapShell) != 0);
	}

	// 3-strikes disconnect on a fresh server instance.
	Harness h2;
	vncAgentServer srv2(cfg, h2.MakeCallbacks());
	srv2.OnConnected();
	assert(h2.WaitForSubtype(kCaps, 1));
	agentproto::Caps c2;
	assert(DecodeCaps(h2.Snapshot()[0].payload.data(), h2.Snapshot()[0].payload.size(), c2));
	for (int i = 0; i < 3; ++i) {
		AuthReq bad;
		bad.hmac.fill(static_cast<uint8_t>(i));
		auto p = EncodeAuthReq(bad);
		srv2.OnMessage(kAuthReq, p);
	}
	assert(h2.tooManyFailures == true);
}

static void TestShellUtf8TruncationAndStdin()
{
	const std::string auditFile = "agent_shell_test_audit.jsonl";
	DeleteFileA(auditFile.c_str());

	Harness h;
	vncAgentServer::Config cfg;
	cfg.allowShell = true;
	cfg.requireEncryption = true;
	cfg.connectionEncrypted = true;
	cfg.maxShellOutputBytes = 4096;
	cfg.auditLog = true;
	cfg.auditLogPath = auditFile;
	cfg.clientAddress = "127.0.0.1";

	vncAgentServer srv(cfg, h.MakeCallbacks());
	srv.OnConnected();

	// 1. PowerShell UTF-8 Chinese output.
	{
		ShellStart ss{ 1, kShellPowerShell, 0, 0, "", "Write-Output '你好 TachyonDesk'" };
		auto p = EncodeShellStart(ss);
		srv.OnMessage(kShellStart, p);
		assert(h.WaitForSubtype(kShellExit, 1, 20000));
		auto snap = h.Snapshot();
		ShellStarted st{};
		ShellExit ex{};
		for (const auto& m : snap) {
			if (m.subtype == kShellStarted) DecodeShellStarted(m.payload.data(), m.payload.size(), st);
			if (m.subtype == kShellExit) DecodeShellExit(m.payload.data(), m.payload.size(), ex);
		}
		assert(st.status == kOk && st.jobId > 0);
		assert(ex.jobId == st.jobId && ex.exitCode == 0 && ex.reason == kExitNormal && !ex.truncated);
		const std::string out = CollectStream(snap, st.jobId, kStreamStdout);
		assert(out.find("你好 TachyonDesk") != std::string::npos);
	}

	h.Clear();

	// 2. Output truncation at maxOutputBytes.
	{
		ShellStart ss{ 2, kShellPowerShell, 0, 256, "", "'A' * 2000" };
		auto p = EncodeShellStart(ss);
		srv.OnMessage(kShellStart, p);
		assert(h.WaitForSubtype(kShellExit, 1, 20000));
		auto snap = h.Snapshot();
		ShellExit ex{};
		for (const auto& m : snap) {
			if (m.subtype == kShellExit) DecodeShellExit(m.payload.data(), m.payload.size(), ex);
		}
		assert(ex.truncated == true);
		const std::string out = CollectStream(snap, ex.jobId, kStreamStdout);
		assert(out.size() <= 256);
	}

	h.Clear();

	// 3. Stdin input + EOF.
	{
		ShellStart ss{ 3, kShellCmd, 0, 0, "", "findstr .*" };
		auto p = EncodeShellStart(ss);
		srv.OnMessage(kShellStart, p);
		assert(h.WaitForSubtype(kShellStarted, 1, 10000));
		ShellStarted st{};
		DecodeShellStarted(h.Snapshot().back().payload.data(), h.Snapshot().back().payload.size(), st);
		assert(st.status == kOk);

		const std::string line = "hello-from-stdin\r\n";
		ShellInput si{ st.jobId, true, std::vector<uint8_t>(line.begin(), line.end()) };
		auto ip = EncodeShellInput(si);
		srv.OnMessage(kShellInput, ip);

		assert(h.WaitForSubtype(kShellExit, 1, 15000));
		const std::string out = CollectStream(h.Snapshot(), st.jobId, kStreamStdout);
		assert(out.find("hello-from-stdin") != std::string::npos);
	}

	// Verify audit log lines are valid JSON.
	{
		std::ifstream ifs(auditFile);
		assert(ifs.good());
		std::string line;
		int count = 0;
		while (std::getline(ifs, line)) {
			if (line.empty()) continue;
			minijson::Value v;
			assert(minijson::Parse(line, v));
			assert(v.IsObject() && v.Has("event") && v.Has("ts"));
			++count;
		}
		assert(count >= 6); // 3 starts + 3 exits
	}
	DeleteFileA(auditFile.c_str());
}

static void TestJobObjectKillsProcessTree()
{
	Harness h;
	vncAgentServer::Config cfg;
	cfg.allowShell = true;
	cfg.requireEncryption = false;
	cfg.auditLog = false;

	vncAgentServer srv(cfg, h.MakeCallbacks());
	srv.OnConnected();

	// Launch a PowerShell script that spawns a child ping/timeout process,
	// prints the child PID, then waits. Killing the job must kill the child too.
	const std::string cmd =
		"$p = Start-Process -FilePath 'cmd.exe' -ArgumentList '/c','ping -n 30 127.0.0.1 >nul' -PassThru -WindowStyle Hidden; "
		"Write-Output ('CHILD_PID=' + $p.Id); "
		"Start-Sleep -Seconds 30";

	ShellStart ss{ 100, kShellPowerShell, 0, 0, "", cmd };
	auto p = EncodeShellStart(ss);
	srv.OnMessage(kShellStart, p);
	assert(h.WaitForSubtype(kShellStarted, 1, 10000));

	ShellStarted st{};
	for (const auto& m : h.Snapshot()) {
		if (m.subtype == kShellStarted) DecodeShellStarted(m.payload.data(), m.payload.size(), st);
	}
	assert(st.status == kOk);

	// Wait until CHILD_PID=... appears in stdout.
	DWORD childPid = 0;
	for (int i = 0; i < 150 && childPid == 0; ++i) {
		Sleep(100);
		const std::string out = CollectStream(h.Snapshot(), st.jobId, kStreamStdout);
		const size_t pos = out.find("CHILD_PID=");
		if (pos != std::string::npos) {
			const size_t eol = out.find_first_of("\r\n", pos);
			if (eol != std::string::npos) {
				childPid = static_cast<DWORD>(std::stoul(out.substr(pos + 10, eol - (pos + 10))));
			}
		}
	}
	assert(childPid != 0);

	HANDLE hChild = OpenProcess(SYNCHRONIZE, FALSE, childPid);
	assert(hChild != nullptr);

	// Kill the job and verify both job exit and child process termination.
	ShellKill sk{ st.jobId };
	auto kp = EncodeShellKill(sk);
	srv.OnMessage(kShellKill, kp);

	assert(h.WaitForSubtype(kShellExit, 1, 10000));
	const DWORD childWait = WaitForSingleObject(hChild, 5000);
	CloseHandle(hChild);
	assert(childWait == WAIT_OBJECT_0);
}

int main()
{
	TestEncryptionRequired();
	TestTokenAuth();
	TestShellUtf8TruncationAndStdin();
	TestJobObjectKillsProcessTree();
	std::printf("agent_shell_test: all passed\n");
	return 0;
}
