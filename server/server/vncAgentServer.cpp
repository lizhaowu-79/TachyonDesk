// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

#ifdef _WIN32

#include "vncAgentServer.h"
#include "common/MiniJson.h"

#ifndef SODIUM_STATIC
#define SODIUM_STATIC
#endif
#include <sodium.h>

#include <userenv.h>
#include <uiautomation.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <queue>

#pragma comment(lib, "userenv.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")

using namespace agentproto;
using namespace extmsg;

namespace {

std::wstring Utf8ToWide(const std::string& s)
{
	if (s.empty())
		return {};
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
	if (n <= 0)
		return {};
	std::wstring w(static_cast<size_t>(n), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
	return w;
}

std::string WideToUtf8(const std::wstring& w)
{
	if (w.empty())
		return {};
	const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
	if (n <= 0)
		return {};
	std::string s(static_cast<size_t>(n), '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), &s[0], n, nullptr, nullptr);
	return s;
}

std::string Base64Encode(const uint8_t* data, size_t len)
{
	static const char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	out.reserve(((len + 2) / 3) * 4);
	for (size_t i = 0; i < len; i += 3) {
		const uint32_t b0 = data[i];
		const uint32_t b1 = (i + 1 < len) ? data[i + 1] : 0;
		const uint32_t b2 = (i + 2 < len) ? data[i + 2] : 0;
		const uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
		out.push_back(kTable[(triple >> 18) & 0x3Fu]);
		out.push_back(kTable[(triple >> 12) & 0x3Fu]);
		out.push_back((i + 1 < len) ? kTable[(triple >> 6) & 0x3Fu] : '=');
		out.push_back((i + 2 < len) ? kTable[triple & 0x3Fu] : '=');
	}
	return out;
}

std::string WinErrorMessage(DWORD err)
{
	wchar_t* msg = nullptr;
	const DWORD n = FormatMessageW(
		FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
		nullptr, err, 0, reinterpret_cast<LPWSTR>(&msg), 0, nullptr);
	std::string out;
	if (n && msg) {
		std::wstring w(msg, n);
		while (!w.empty() && (w.back() == L'\r' || w.back() == L'\n' || w.back() == L' '))
			w.pop_back();
		out = WideToUtf8(w);
	} else {
		out = "win32 error " + std::to_string(err);
	}
	if (msg)
		LocalFree(msg);
	return out;
}

std::string CurrentIsoTimestamp()
{
	std::time_t now = std::time(nullptr);
	std::tm tmBuf{};
	localtime_s(&tmBuf, &now);
	char buf[32];
	std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d",
		tmBuf.tm_year + 1900, tmBuf.tm_mon + 1, tmBuf.tm_mday,
		tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec);
	return buf;
}

std::string GetHostNameUtf8()
{
	wchar_t buf[256] = {};
	DWORD size = ARRAYSIZE(buf);
	if (GetComputerNameExW(ComputerNameDnsHostname, buf, &size) && size > 0)
		return WideToUtf8(std::wstring(buf, size));
	return "unknown";
}

std::string GetCurrentUserNameUtf8()
{
	wchar_t buf[256] = {};
	DWORD size = ARRAYSIZE(buf);
	if (GetUserNameW(buf, &size) && size > 1)
		return WideToUtf8(std::wstring(buf, size - 1));
	return {};
}

std::string GetOsVersionString()
{
	typedef LONG(WINAPI* PFN_RtlGetVersion)(PRTL_OSVERSIONINFOW);
	HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
	auto fn = ntdll ? reinterpret_cast<PFN_RtlGetVersion>(
		reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion"))) : nullptr;
	if (fn) {
		RTL_OSVERSIONINFOW vi = {};
		vi.dwOSVersionInfoSize = sizeof(vi);
		if (fn(&vi) == 0) {
			return "Windows " + std::to_string(vi.dwMajorVersion) + "." +
				std::to_string(vi.dwMinorVersion) + " (Build " +
				std::to_string(vi.dwBuildNumber) + ")";
		}
	}
	return "Windows";
}

std::wstring BuildShellCommandLine(uint8_t shellType, const std::string& command)
{
	if (shellType == kShellPowerShell || shellType == kShellPwsh) {
		const std::string preamble =
			"[Console]::InputEncoding = [System.Text.UTF8Encoding]::new($false)\n"
			"[Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)\n"
			"$OutputEncoding = [System.Text.UTF8Encoding]::new($false)\n";
		const std::wstring script = Utf8ToWide(preamble + command);
		const std::string b64 = Base64Encode(
			reinterpret_cast<const uint8_t*>(script.data()),
			script.size() * sizeof(wchar_t));
		const std::wstring exe = (shellType == kShellPwsh) ? L"pwsh.exe" : L"powershell.exe";
		return exe + L" -NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -EncodedCommand " +
			Utf8ToWide(b64);
	}
	if (shellType == kShellCmd) {
		return L"cmd.exe /d /s /c \"chcp 65001>nul & " + Utf8ToWide(command) + L"\"";
	}
	return Utf8ToWide(command);
}

std::wstring DefaultAuditLogPath()
{
	wchar_t exe[MAX_PATH] = {};
	DWORD n = GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe));
	if (n > 0 && n < ARRAYSIZE(exe)) {
		std::wstring dir(exe, n);
		const size_t slash = dir.find_last_of(L"\\/");
		if (slash != std::wstring::npos)
			dir.resize(slash + 1);
		return dir + L"tachyon-agent-audit.jsonl";
	}
	return L"tachyon-agent-audit.jsonl";
}

} // namespace

struct vncAgentServer::ShellJob {
	uint32_t jobId = 0;
	uint32_t pid = 0;
	uint32_t maxOutputBytes = 0;
	std::string command;
	std::string cwd;
	uint8_t shellType = kShellPowerShell;

	HANDLE hJob = nullptr;
	HANDLE hProcess = nullptr;
	HANDLE hStopWait = nullptr;
	HANDLE hStdinWrite = nullptr;
	HANDLE hStdoutRead = nullptr;
	HANDLE hStderrRead = nullptr;

	std::mutex stdinMutex;
	std::atomic<uint64_t> totalOutputBytes{0};
	std::atomic<bool> truncated{false};
	std::atomic<uint32_t> stdoutSeq{0};
	std::atomic<uint32_t> stderrSeq{0};
	std::atomic<uint8_t> stopReason{kExitNormal};
	std::atomic<bool> exited{false};

	std::thread stdoutThread;
	std::thread stderrThread;
	std::thread waitThread;

	void CloseStdin()
	{
		std::lock_guard<std::mutex> lk(stdinMutex);
		if (hStdinWrite) {
			CloseHandle(hStdinWrite);
			hStdinWrite = nullptr;
		}
	}

	void JoinThreads()
	{
		if (waitThread.joinable())
			waitThread.join();
		if (stdoutThread.joinable())
			stdoutThread.join();
		if (stderrThread.joinable())
			stderrThread.join();
	}

	~ShellJob()
	{
		if (hStopWait) SetEvent(hStopWait);
		JoinThreads();
		CloseStdin();
		if (hStdoutRead) CloseHandle(hStdoutRead);
		if (hStderrRead) CloseHandle(hStderrRead);
		if (hStopWait) CloseHandle(hStopWait);
		if (hProcess) CloseHandle(hProcess);
		if (hJob) CloseHandle(hJob);
	}
};

std::array<uint8_t, kHmacBytes> vncAgentServer::ComputeAuthHmac(
	const std::string& token, const std::array<uint8_t, kNonceBytes>& nonce)
{
	(void)sodium_init();
	std::array<uint8_t, kHmacBytes> out{};
	crypto_auth_hmacsha256_state st;
	crypto_auth_hmacsha256_init(&st,
		reinterpret_cast<const unsigned char*>(token.data()), token.size());
	crypto_auth_hmacsha256_update(&st, nonce.data(), nonce.size());
	crypto_auth_hmacsha256_final(&st, out.data());
	return out;
}

vncAgentServer::vncAgentServer(Config cfg, Callbacks cb)
	: m_cfg(std::move(cfg)), m_cb(std::move(cb))
{
	(void)sodium_init();
	randombytes_buf(m_nonce.data(), m_nonce.size());
	if (m_cfg.agentToken.empty())
		m_authenticated = true;
}

vncAgentServer::~vncAgentServer()
{
	Shutdown();
}

uint32_t vncAgentServer::ComputeEffectiveCaps() const
{
	uint32_t caps = 0;
	if (m_cfg.allowShell && m_cfg.remoteInputsAllowed &&
		(!m_cfg.requireEncryption || m_cfg.connectionEncrypted)) {
		caps |= kCapShell;
	}
	if (m_cfg.allowUnicodeInput && m_cfg.remoteInputsAllowed)
		caps |= kCapUnicodeInput;
	if (m_cfg.allowWindowAction && m_cfg.remoteInputsAllowed)
		caps |= kCapWindowAction;
	if (m_cfg.allowClipboard)
		caps |= kCapClipboard;
	if (m_cfg.allowUiTree)
		caps |= kCapUiTree;
	return caps;
}

void vncAgentServer::OnConnected()
{
	agentproto::Caps c;
	c.protoVer = kProtoVersion;
	c.capMask = ComputeEffectiveCaps();
	c.authRequired = !m_cfg.agentToken.empty();
	c.nonce = m_nonce;
	c.hostname = GetHostNameUtf8();
	c.osVersion = GetOsVersionString();
	c.arch = "x64";
	c.desktopUser = GetCurrentUserNameUtf8();

	if (m_cb.send)
		m_cb.send(kPrioControl, kCaps, EncodeCaps(c));

	if (m_cfg.allowShell && m_cfg.requireEncryption && !m_cfg.connectionEncrypted && m_cb.log)
		m_cb.log(1, "agent: shell disabled on unencrypted connection (RequireEncryption=1)");
}

void vncAgentServer::Shutdown()
{
	if (m_shuttingDown.exchange(true))
		return;

	std::vector<std::shared_ptr<ShellJob>> active;
	std::vector<std::shared_ptr<ShellJob>> finished;
	{
		std::lock_guard<std::mutex> lk(m_jobsMutex);
		for (auto& kv : m_jobs)
			active.push_back(kv.second);
		m_jobs.clear();
		finished.swap(m_finishedJobs);
	}

	for (auto& job : active) {
		if (m_cfg.killShellsOnDisconnect) {
			KillJob(job, kExitDisconnect);
		} else {
			if (job->hStopWait)
				SetEvent(job->hStopWait);
			if (job->stdoutThread.joinable())
				CancelSynchronousIo(job->stdoutThread.native_handle());
			if (job->stderrThread.joinable())
				CancelSynchronousIo(job->stderrThread.native_handle());
		}
		job->CloseStdin();
		job->JoinThreads();
	}
	for (auto& job : finished) {
		job->JoinThreads();
	}
}

void vncAgentServer::ReapFinishedJobsLocked()
{
	for (auto it = m_finishedJobs.begin(); it != m_finishedJobs.end(); ) {
		if ((*it)->exited.load()) {
			auto job = *it;
			it = m_finishedJobs.erase(it);
			job->JoinThreads();
		} else {
			++it;
		}
	}
}

void vncAgentServer::KillJob(const std::shared_ptr<ShellJob>& job, uint8_t reason)
{
	uint8_t expected = kExitNormal;
	job->stopReason.compare_exchange_strong(expected, reason);
	job->CloseStdin();
	if (job->hJob) {
		TerminateJobObject(job->hJob, 1);
	} else if (job->hProcess) {
		TerminateProcess(job->hProcess, 1);
	}
}

void vncAgentServer::SendActionReply(uint32_t reqId, uint32_t status, const std::string& message)
{
	if (m_cb.send) {
		ActionReply r{ reqId, status, message };
		m_cb.send(kPrioControl, kActionReply, EncodeActionReply(r));
	}
}

void vncAgentServer::WriteAuditEvent(const std::string& event, const std::string& detailsJsonFields)
{
	if (!m_cfg.auditLog)
		return;
	std::lock_guard<std::mutex> lk(m_auditMutex);
	const std::wstring path = m_cfg.auditLogPath.empty()
		? DefaultAuditLogPath()
		: Utf8ToWide(m_cfg.auditLogPath);
	std::ofstream ofs(path, std::ios::app | std::ios::binary);
	if (!ofs)
		return;
	std::string line = "{\"ts\":" + minijson::EscapeString(CurrentIsoTimestamp()) +
		",\"event\":" + minijson::EscapeString(event) +
		",\"client\":" + minijson::EscapeString(m_cfg.clientAddress);
	if (!detailsJsonFields.empty()) {
		line.push_back(',');
		line.append(detailsJsonFields);
	}
	line.append("}\n");
	ofs.write(line.data(), static_cast<std::streamsize>(line.size()));
}

bool vncAgentServer::CheckAuthenticated(uint32_t reqId, uint8_t replySubtype)
{
	if (m_authenticated.load())
		return true;
	if (replySubtype == kShellStarted && m_cb.send) {
		ShellStarted r{ reqId, 0, 0, kErrAuthRequired, "AgentToken authentication required" };
		m_cb.send(kPrioControl, kShellStarted, EncodeShellStarted(r));
	} else if (replySubtype == kClipboardData && m_cb.send) {
		ClipboardData r{ reqId, kErrAuthRequired, false, {} };
		m_cb.send(kPrioControl, kClipboardData, EncodeClipboardData(r));
	} else {
		SendActionReply(reqId, kErrAuthRequired, "AgentToken authentication required");
	}
	return false;
}

void vncAgentServer::OnMessage(uint8_t subtype, std::vector<uint8_t>& payload)
{
	if (m_shuttingDown.load())
		return;

	switch (subtype) {
	case kAuthReq:
		HandleAuthReq(payload);
		break;
	case kShellStart:
		HandleShellStart(payload);
		break;
	case kShellInput:
		HandleShellInput(payload);
		break;
	case kShellKill:
		HandleShellKill(payload);
		break;
	case kTypeUnicode:
		HandleTypeUnicode(payload);
		break;
	case kWindowAction:
		HandleWindowAction(payload);
		break;
	case kClipboardGet:
		HandleClipboardGet(payload);
		break;
	case kClipboardSet:
		HandleClipboardSet(payload);
		break;
	case kUiTreeReq:
		HandleUiTreeReq(payload);
		break;
	default:
		break;
	}
}

void vncAgentServer::HandleAuthReq(const std::vector<uint8_t>& payload)
{
	AuthReq req;
	if (!DecodeAuthReq(payload.data(), payload.size(), req)) {
		if (m_cb.send) {
			AuthResp r{ kErrBadRequest, 0, "malformed auth request" };
			m_cb.send(kPrioControl, kAuthResp, EncodeAuthResp(r));
		}
		return;
	}

	if (m_cfg.agentToken.empty()) {
		m_authenticated = true;
		if (m_cb.send) {
			AuthResp r{ kOk, ComputeEffectiveCaps(), "ok" };
			m_cb.send(kPrioControl, kAuthResp, EncodeAuthResp(r));
		}
		return;
	}

	const auto expected = ComputeAuthHmac(m_cfg.agentToken, m_nonce);
	if (sodium_memcmp(req.hmac.data(), expected.data(), kHmacBytes) == 0) {
		m_authenticated = true;
		m_authFailures = 0;
		WriteAuditEvent("auth_ok", "");
		if (m_cb.send) {
			AuthResp r{ kOk, ComputeEffectiveCaps(), "authenticated" };
			m_cb.send(kPrioControl, kAuthResp, EncodeAuthResp(r));
		}
	} else {
		++m_authFailures;
		WriteAuditEvent("auth_failed", "\"attempts\":" + std::to_string(m_authFailures));
		if (m_cb.send) {
			AuthResp r{ kErrAuthFailed, 0, "invalid AgentToken" };
			m_cb.send(kPrioControl, kAuthResp, EncodeAuthResp(r));
		}
		if (m_authFailures >= 3 && m_cb.onAuthTooManyFailures)
			m_cb.onAuthTooManyFailures();
	}
}

void vncAgentServer::HandleShellStart(const std::vector<uint8_t>& payload)
{
	ShellStart req;
	if (!DecodeShellStart(payload.data(), payload.size(), req)) {
		if (m_cb.send) {
			ShellStarted r{ 0, 0, 0, kErrBadRequest, "malformed ShellStart" };
			m_cb.send(kPrioControl, kShellStarted, EncodeShellStarted(r));
		}
		return;
	}
	if (!CheckAuthenticated(req.reqId, kShellStarted))
		return;

	if (!m_cfg.allowShell || !m_cfg.remoteInputsAllowed) {
		ShellStarted r{ req.reqId, 0, 0, kErrDisabled, "remote shell is disabled in server settings" };
		if (m_cb.send) m_cb.send(kPrioControl, kShellStarted, EncodeShellStarted(r));
		return;
	}
	if (m_cfg.requireEncryption && !m_cfg.connectionEncrypted) {
		ShellStarted r{ req.reqId, 0, 0, kErrEncryptionReq, "encrypted connection required for remote shell" };
		if (m_cb.send) m_cb.send(kPrioControl, kShellStarted, EncodeShellStarted(r));
		return;
	}
	if (req.command.empty()) {
		ShellStarted r{ req.reqId, 0, 0, kErrBadRequest, "empty command" };
		if (m_cb.send) m_cb.send(kPrioControl, kShellStarted, EncodeShellStarted(r));
		return;
	}

	uint32_t jobId = 0;
	{
		std::lock_guard<std::mutex> lk(m_jobsMutex);
		ReapFinishedJobsLocked();
		if (static_cast<int>(m_jobs.size()) >= m_cfg.maxConcurrentShells) {
			ShellStarted r{ req.reqId, 0, 0, kErrBusy, "too many concurrent shell jobs" };
			if (m_cb.send) m_cb.send(kPrioControl, kShellStarted, EncodeShellStarted(r));
			return;
		}
		jobId = m_nextJobId++;
	}

	// Acquire desktop user token if running as a service.
	HANDLE userToken = nullptr;
	if (m_cb.acquireUserToken) {
		if (!m_cb.acquireUserToken(&userToken)) {
			const std::string msg = m_cb.userTokenRefusedMessage.empty()
				? "no logged-on desktop user"
				: m_cb.userTokenRefusedMessage;
			ShellStarted r{ req.reqId, 0, 0, kErrAccessDenied, msg };
			if (m_cb.send) m_cb.send(kPrioControl, kShellStarted, EncodeShellStarted(r));
			return;
		}
	}

	HANDLE primaryToken = nullptr;
	if (userToken) {
		if (!DuplicateTokenEx(userToken, MAXIMUM_ALLOWED, nullptr, SecurityImpersonation, TokenPrimary, &primaryToken)) {
			const DWORD err = GetLastError();
			CloseHandle(userToken);
			ShellStarted r{ req.reqId, 0, 0, kErrInternal, "DuplicateTokenEx failed: " + WinErrorMessage(err) };
			if (m_cb.send) m_cb.send(kPrioControl, kShellStarted, EncodeShellStarted(r));
			return;
		}
		CloseHandle(userToken);
	}

	// Create pipes for stdin, stdout, stderr.
	SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
	HANDLE hStdinRead = nullptr, hStdinWrite = nullptr;
	HANDLE hStdoutRead = nullptr, hStdoutWrite = nullptr;
	HANDLE hStderrRead = nullptr, hStderrWrite = nullptr;
	const bool mergeStderr = (req.flags & kShellMergeStderr) != 0;

	auto cleanupHandles = [&] {
		if (primaryToken) CloseHandle(primaryToken);
		if (hStdinRead) CloseHandle(hStdinRead);
		if (hStdinWrite) CloseHandle(hStdinWrite);
		if (hStdoutRead) CloseHandle(hStdoutRead);
		if (hStdoutWrite) CloseHandle(hStdoutWrite);
		if (hStderrRead) CloseHandle(hStderrRead);
		if (hStderrWrite) CloseHandle(hStderrWrite);
	};

	if (!CreatePipe(&hStdinRead, &hStdinWrite, &sa, 0) ||
		!CreatePipe(&hStdoutRead, &hStdoutWrite, &sa, 0) ||
		(!mergeStderr && !CreatePipe(&hStderrRead, &hStderrWrite, &sa, 0))) {
		const DWORD err = GetLastError();
		cleanupHandles();
		ShellStarted r{ req.reqId, 0, 0, kErrInternal, "CreatePipe failed: " + WinErrorMessage(err) };
		if (m_cb.send) m_cb.send(kPrioControl, kShellStarted, EncodeShellStarted(r));
		return;
	}

	SetHandleInformation(hStdinWrite, HANDLE_FLAG_INHERIT, 0);
	SetHandleInformation(hStdoutRead, HANDLE_FLAG_INHERIT, 0);
	if (hStderrRead)
		SetHandleInformation(hStderrRead, HANDLE_FLAG_INHERIT, 0);

	// Create Job Object with KILL_ON_JOB_CLOSE so the entire process tree is
	// guaranteed to terminate on kill, timeout, or disconnect.
	HANDLE hJob = CreateJobObjectW(nullptr, nullptr);
	if (!hJob) {
		const DWORD err = GetLastError();
		cleanupHandles();
		ShellStarted r{ req.reqId, 0, 0, kErrInternal, "CreateJobObjectW failed: " + WinErrorMessage(err) };
		if (m_cb.send) m_cb.send(kPrioControl, kShellStarted, EncodeShellStarted(r));
		return;
	}
	if (m_cfg.killShellsOnDisconnect) {
		JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli = {};
		jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
	}

	std::wstring cmdLine = BuildShellCommandLine(req.shellType, req.command);
	std::wstring cwdWide = Utf8ToWide(req.cwd);
	const wchar_t* cwdPtr = cwdWide.empty() ? nullptr : cwdWide.c_str();

	STARTUPINFOW si = {};
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_HIDE;
	si.hStdInput = hStdinRead;
	si.hStdOutput = hStdoutWrite;
	si.hStdError = mergeStderr ? hStdoutWrite : hStderrWrite;
	wchar_t desktop[] = L"winsta0\\default";
	if (primaryToken)
		si.lpDesktop = desktop;

	PROCESS_INFORMATION pi = {};
	DWORD createFlags = CREATE_NO_WINDOW | CREATE_SUSPENDED;
	BOOL created = FALSE;
	DWORD launchErr = 0;

	if (primaryToken) {
		LPVOID envBlock = nullptr;
		if (CreateEnvironmentBlock(&envBlock, primaryToken, FALSE))
			createFlags |= CREATE_UNICODE_ENVIRONMENT;
		created = CreateProcessAsUserW(
			primaryToken, nullptr, &cmdLine[0], nullptr, nullptr, TRUE,
			createFlags, envBlock, cwdPtr, &si, &pi);
		launchErr = created ? 0 : GetLastError();
		if (envBlock)
			DestroyEnvironmentBlock(envBlock);
	} else {
		created = CreateProcessW(
			nullptr, &cmdLine[0], nullptr, nullptr, TRUE,
			createFlags, nullptr, cwdPtr, &si, &pi);
		launchErr = created ? 0 : GetLastError();
	}

	// Close child-side pipe ends in parent immediately.
	CloseHandle(hStdinRead); hStdinRead = nullptr;
	CloseHandle(hStdoutWrite); hStdoutWrite = nullptr;
	if (hStderrWrite) { CloseHandle(hStderrWrite); hStderrWrite = nullptr; }
	if (primaryToken) { CloseHandle(primaryToken); primaryToken = nullptr; }

	if (!created) {
		CloseHandle(hJob);
		cleanupHandles();
		ShellStarted r{ req.reqId, 0, 0, kErrInternal, "CreateProcess failed: " + WinErrorMessage(launchErr) };
		if (m_cb.send) m_cb.send(kPrioControl, kShellStarted, EncodeShellStarted(r));
		return;
	}

	if (!AssignProcessToJobObject(hJob, pi.hProcess)) {
		// If already inside a nested job that disallows breakaway on older OS,
		// continue without failing, though Windows 10/11 supports nested jobs.
		if (m_cb.log)
			m_cb.log(1, "agent: AssignProcessToJobObject warning: " + WinErrorMessage(GetLastError()));
	}
	ResumeThread(pi.hThread);
	CloseHandle(pi.hThread);

	auto job = std::make_shared<ShellJob>();
	job->jobId = jobId;
	job->pid = pi.dwProcessId;
	job->shellType = req.shellType;
	job->cwd = req.cwd;
	job->command = req.command;
	uint32_t limit = req.maxOutputBytes ? req.maxOutputBytes : m_cfg.maxShellOutputBytes;
	if (limit > m_cfg.maxShellOutputBytes)
		limit = m_cfg.maxShellOutputBytes;
	job->maxOutputBytes = limit;
	job->hJob = hJob;
	job->hProcess = pi.hProcess;
	job->hStopWait = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	job->hStdinWrite = hStdinWrite;
	job->hStdoutRead = hStdoutRead;
	job->hStderrRead = hStderrRead;

	{
		std::lock_guard<std::mutex> lk(m_jobsMutex);
		m_jobs[jobId] = job;
	}

	WriteAuditEvent("shell_start",
		"\"job_id\":" + std::to_string(jobId) +
		",\"pid\":" + std::to_string(job->pid) +
		",\"shell\":" + std::to_string(req.shellType) +
		",\"cwd\":" + minijson::EscapeString(req.cwd) +
		",\"command\":" + minijson::EscapeString(req.command));

	if (m_cb.send) {
		ShellStarted started{ req.reqId, jobId, job->pid, kOk, "" };
		m_cb.send(kPrioControl, kShellStarted, EncodeShellStarted(started));
	}

	auto startReader = [this, job](HANDLE hPipe, uint8_t streamId) {
		return std::thread([this, job, hPipe, streamId]() {
			std::vector<uint8_t> buf(32 * 1024);
			for (;;) {
				DWORD got = 0;
				if (!ReadFile(hPipe, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr) || got == 0)
					break;
				if (m_shuttingDown.load())
					break;

				const uint64_t prev = job->totalOutputBytes.fetch_add(got);
				if (prev >= job->maxOutputBytes) {
					job->truncated = true;
					continue;
				}
				size_t toSend = got;
				if (prev + toSend > job->maxOutputBytes) {
					toSend = static_cast<size_t>(job->maxOutputBytes - prev);
					job->truncated = true;
				}
				if (toSend > 0 && m_cb.send) {
					const uint32_t seq = (streamId == kStreamStdout)
						? (++job->stdoutSeq)
						: (++job->stderrSeq);
					ShellOutput out;
					out.jobId = job->jobId;
					out.stream = streamId;
					out.seq = seq;
					out.data.assign(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(toSend));
					m_cb.send(kPrioBulk, kShellOutput, EncodeShellOutput(out));
				}
			}
		});
	};

	job->stdoutThread = startReader(job->hStdoutRead, kStreamStdout);
	if (job->hStderrRead)
		job->stderrThread = startReader(job->hStderrRead, kStreamStderr);

	job->waitThread = std::thread([this, job]() {
		HANDLE handles[2] = { job->hProcess, job->hStopWait };
		const DWORD count = job->hStopWait ? 2 : 1;
		const DWORD waitRes = WaitForMultipleObjects(count, handles, FALSE, INFINITE);
		if (waitRes == WAIT_OBJECT_0 + 1) {
			// Detached on disconnect (killShellsOnDisconnect == false).
			if (job->stdoutThread.joinable())
				job->stdoutThread.join();
			if (job->stderrThread.joinable())
				job->stderrThread.join();
			job->exited = true;
			return;
		}
		DWORD exitCode = 0;
		GetExitCodeProcess(job->hProcess, &exitCode);

		// Wait for both output pipes to reach EOF before sending kShellExit
		// so finalStdoutSeq / finalStderrSeq reflect every queued chunk.
		if (job->stdoutThread.joinable())
			job->stdoutThread.join();
		if (job->stderrThread.joinable())
			job->stderrThread.join();

		job->exited = true;

		WriteAuditEvent("shell_exit",
			"\"job_id\":" + std::to_string(job->jobId) +
			",\"exit_code\":" + std::to_string(static_cast<int32_t>(exitCode)) +
			",\"reason\":" + std::to_string(job->stopReason.load()) +
			",\"truncated\":" + std::string(job->truncated.load() ? "true" : "false"));

		if (!m_shuttingDown.load() && m_cb.send) {
			ShellExit ex;
			ex.jobId = job->jobId;
			ex.exitCode = static_cast<int32_t>(exitCode);
			ex.reason = job->stopReason.load();
			ex.truncated = job->truncated.load();
			ex.finalStdoutSeq = job->stdoutSeq.load();
			ex.finalStderrSeq = job->stderrSeq.load();
			m_cb.send(kPrioControl, kShellExit, EncodeShellExit(ex));
		}

		std::lock_guard<std::mutex> lk(m_jobsMutex);
		auto it = m_jobs.find(job->jobId);
		if (it != m_jobs.end()) {
			m_finishedJobs.push_back(it->second);
			m_jobs.erase(it);
		}
	});
}

void vncAgentServer::HandleShellInput(const std::vector<uint8_t>& payload)
{
	if (!m_authenticated.load())
		return;
	ShellInput req;
	if (!DecodeShellInput(payload.data(), payload.size(), req))
		return;

	std::shared_ptr<ShellJob> job;
	{
		std::lock_guard<std::mutex> lk(m_jobsMutex);
		auto it = m_jobs.find(req.jobId);
		if (it != m_jobs.end())
			job = it->second;
	}
	if (!job)
		return;

	std::lock_guard<std::mutex> lk(job->stdinMutex);
	if (job->hStdinWrite && !req.data.empty()) {
		size_t off = 0;
		while (off < req.data.size()) {
			DWORD written = 0;
			if (!WriteFile(job->hStdinWrite, req.data.data() + off,
				static_cast<DWORD>(req.data.size() - off), &written, nullptr) || written == 0) {
				break;
			}
			off += written;
		}
	}
	if (req.eof && job->hStdinWrite) {
		CloseHandle(job->hStdinWrite);
		job->hStdinWrite = nullptr;
	}
}

void vncAgentServer::HandleShellKill(const std::vector<uint8_t>& payload)
{
	if (!m_authenticated.load())
		return;
	ShellKill req;
	if (!DecodeShellKill(payload.data(), payload.size(), req))
		return;

	std::shared_ptr<ShellJob> job;
	{
		std::lock_guard<std::mutex> lk(m_jobsMutex);
		auto it = m_jobs.find(req.jobId);
		if (it != m_jobs.end())
			job = it->second;
	}
	if (job)
		KillJob(job, kExitKilled);
}

void vncAgentServer::HandleTypeUnicode(const std::vector<uint8_t>& payload)
{
	TypeUnicode req;
	if (!DecodeTypeUnicode(payload.data(), payload.size(), req)) {
		SendActionReply(0, kErrBadRequest, "malformed TypeUnicode");
		return;
	}
	if (!CheckAuthenticated(req.reqId, kActionReply))
		return;
	if (!m_cfg.allowUnicodeInput || !m_cfg.remoteInputsAllowed) {
		SendActionReply(req.reqId, kErrDisabled, "unicode input is disabled");
		return;
	}

	if (m_cb.beforeKeyInput)
		m_cb.beforeKeyInput();

	const std::wstring wide = Utf8ToWide(req.text);
	std::vector<INPUT> inputs;
	inputs.reserve(wide.size() * 2 + 2);

	auto pushVk = [&](WORD vk) {
		INPUT down = {};
		down.type = INPUT_KEYBOARD;
		down.ki.wVk = vk;
		INPUT up = down;
		up.ki.dwFlags = KEYEVENTF_KEYUP;
		inputs.push_back(down);
		inputs.push_back(up);
	};

	for (size_t i = 0; i < wide.size(); ++i) {
		const wchar_t ch = wide[i];
		if (ch == L'\r') {
			if (i + 1 < wide.size() && wide[i + 1] == L'\n')
				++i;
			pushVk(VK_RETURN);
			continue;
		}
		if (ch == L'\n') {
			pushVk(VK_RETURN);
			continue;
		}
		if (ch == L'\t') {
			pushVk(VK_TAB);
			continue;
		}
		INPUT down = {};
		down.type = INPUT_KEYBOARD;
		down.ki.wScan = static_cast<WORD>(ch);
		down.ki.dwFlags = KEYEVENTF_UNICODE;
		INPUT up = down;
		up.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
		inputs.push_back(down);
		inputs.push_back(up);
	}
	if (req.flags & kTypePressEnter)
		pushVk(VK_RETURN);

	if (!inputs.empty()) {
		const UINT sent = SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
		if (sent != inputs.size()) {
			SendActionReply(req.reqId, kErrInternal, "SendInput partial failure: " + WinErrorMessage(GetLastError()));
			return;
		}
	}
	SendActionReply(req.reqId, kOk, "");
}

void vncAgentServer::HandleWindowAction(const std::vector<uint8_t>& payload)
{
	WindowAction req;
	if (!DecodeWindowAction(payload.data(), payload.size(), req)) {
		SendActionReply(0, kErrBadRequest, "malformed WindowAction");
		return;
	}
	if (!CheckAuthenticated(req.reqId, kActionReply))
		return;
	if (!m_cfg.allowWindowAction || !m_cfg.remoteInputsAllowed) {
		SendActionReply(req.reqId, kErrDisabled, "window action is disabled");
		return;
	}

	HWND hwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(req.hwnd));
	if (!hwnd || !IsWindow(hwnd)) {
		SendActionReply(req.reqId, kErrNotFound, "window not found");
		return;
	}

	bool ok = true;
	switch (req.action) {
	case kWinFocus: {
		if (IsIconic(hwnd))
			ShowWindow(hwnd, SW_RESTORE);
		HWND fg = GetForegroundWindow();
		DWORD fgTid = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
		DWORD curTid = GetCurrentThreadId();
		if (fgTid && fgTid != curTid)
			AttachThreadInput(curTid, fgTid, TRUE);
		BringWindowToTop(hwnd);
		SetForegroundWindow(hwnd);
		if (fgTid && fgTid != curTid)
			AttachThreadInput(curTid, fgTid, FALSE);
		break;
	}
	case kWinRestore:
		ShowWindowAsync(hwnd, SW_RESTORE);
		break;
	case kWinMinimize:
		ShowWindowAsync(hwnd, SW_MINIMIZE);
		break;
	case kWinMaximize:
		ShowWindowAsync(hwnd, SW_MAXIMIZE);
		break;
	case kWinClose:
		ok = PostMessageW(hwnd, WM_CLOSE, 0, 0) != 0;
		WriteAuditEvent("window_close", "\"hwnd\":" + std::to_string(req.hwnd));
		break;
	default:
		SendActionReply(req.reqId, kErrBadRequest, "unknown window action");
		return;
	}

	SendActionReply(req.reqId, ok ? kOk : kErrInternal, ok ? "" : WinErrorMessage(GetLastError()));
}

void vncAgentServer::HandleClipboardGet(const std::vector<uint8_t>& payload)
{
	ClipboardGet req;
	if (!DecodeClipboardGet(payload.data(), payload.size(), req)) {
		if (m_cb.send) {
			ClipboardData r{ 0, kErrBadRequest, false, {} };
			m_cb.send(kPrioControl, kClipboardData, EncodeClipboardData(r));
		}
		return;
	}
	if (!CheckAuthenticated(req.reqId, kClipboardData))
		return;
	if (!m_cfg.allowClipboard) {
		if (m_cb.send) {
			ClipboardData r{ req.reqId, kErrDisabled, false, {} };
			m_cb.send(kPrioControl, kClipboardData, EncodeClipboardData(r));
		}
		return;
	}

	ClipboardData resp;
	resp.reqId = req.reqId;
	if (!OpenClipboard(nullptr)) {
		resp.status = kErrInternal;
		if (m_cb.send) m_cb.send(kPrioControl, kClipboardData, EncodeClipboardData(resp));
		return;
	}
	HANDLE hData = GetClipboardData(CF_UNICODETEXT);
	if (hData) {
		const wchar_t* ptr = static_cast<const wchar_t*>(GlobalLock(hData));
		if (ptr) {
			resp.text = WideToUtf8(ptr);
			GlobalUnlock(hData);
		}
	}
	CloseClipboard();

	const size_t limit = req.maxBytes > 0
		? std::min<size_t>(req.maxBytes, kMaxClipboardBytes)
		: kMaxClipboardBytes;
	if (resp.text.size() > limit) {
		size_t cut = limit;
		while (cut > 0 && (static_cast<unsigned char>(resp.text[cut]) & 0xC0u) == 0x80u)
			--cut;
		resp.text.resize(cut);
		resp.truncated = true;
	}
	resp.status = kOk;
	if (m_cb.send)
		m_cb.send(kPrioControl, kClipboardData, EncodeClipboardData(resp));
}

void vncAgentServer::HandleClipboardSet(const std::vector<uint8_t>& payload)
{
	ClipboardSet req;
	if (!DecodeClipboardSet(payload.data(), payload.size(), req)) {
		SendActionReply(0, kErrBadRequest, "malformed ClipboardSet");
		return;
	}
	if (!CheckAuthenticated(req.reqId, kActionReply))
		return;
	if (!m_cfg.allowClipboard || !m_cfg.remoteInputsAllowed) {
		SendActionReply(req.reqId, kErrDisabled, "clipboard set is disabled");
		return;
	}

	const std::wstring wide = Utf8ToWide(req.text);
	const size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
	HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
	if (!hMem) {
		SendActionReply(req.reqId, kErrInternal, "GlobalAlloc failed");
		return;
	}
	void* dst = GlobalLock(hMem);
	if (!dst) {
		GlobalFree(hMem);
		SendActionReply(req.reqId, kErrInternal, "GlobalLock failed");
		return;
	}
	memcpy(dst, wide.c_str(), bytes);
	GlobalUnlock(hMem);

	if (!OpenClipboard(nullptr)) {
		GlobalFree(hMem);
		SendActionReply(req.reqId, kErrInternal, "OpenClipboard failed: " + WinErrorMessage(GetLastError()));
		return;
	}
	EmptyClipboard();
	if (!SetClipboardData(CF_UNICODETEXT, hMem)) {
		const DWORD err = GetLastError();
		CloseClipboard();
		GlobalFree(hMem);
		SendActionReply(req.reqId, kErrInternal, "SetClipboardData failed: " + WinErrorMessage(err));
		return;
	}
	CloseClipboard();
	SendActionReply(req.reqId, kOk, "");
}

namespace {

const char* ControlTypeName(CONTROLTYPEID id)
{
	switch (id) {
	case UIA_ButtonControlTypeId:      return "Button";
	case UIA_CalendarControlTypeId:    return "Calendar";
	case UIA_CheckBoxControlTypeId:    return "CheckBox";
	case UIA_ComboBoxControlTypeId:    return "ComboBox";
	case UIA_EditControlTypeId:        return "Edit";
	case UIA_HyperlinkControlTypeId:   return "Hyperlink";
	case UIA_ImageControlTypeId:       return "Image";
	case UIA_ListItemControlTypeId:    return "ListItem";
	case UIA_ListControlTypeId:        return "List";
	case UIA_MenuControlTypeId:        return "Menu";
	case UIA_MenuBarControlTypeId:     return "MenuBar";
	case UIA_MenuItemControlTypeId:    return "MenuItem";
	case UIA_ProgressBarControlTypeId: return "ProgressBar";
	case UIA_RadioButtonControlTypeId: return "RadioButton";
	case UIA_ScrollBarControlTypeId:   return "ScrollBar";
	case UIA_SliderControlTypeId:      return "Slider";
	case UIA_SpinnerControlTypeId:     return "Spinner";
	case UIA_StatusBarControlTypeId:   return "StatusBar";
	case UIA_TabControlTypeId:         return "Tab";
	case UIA_TabItemControlTypeId:     return "TabItem";
	case UIA_TextControlTypeId:        return "Text";
	case UIA_ToolBarControlTypeId:     return "ToolBar";
	case UIA_ToolTipControlTypeId:     return "ToolTip";
	case UIA_TreeControlTypeId:        return "Tree";
	case UIA_TreeItemControlTypeId:    return "TreeItem";
	case UIA_CustomControlTypeId:      return "Custom";
	case UIA_GroupControlTypeId:       return "Group";
	case UIA_ThumbControlTypeId:       return "Thumb";
	case UIA_DataGridControlTypeId:    return "DataGrid";
	case UIA_DataItemControlTypeId:    return "DataItem";
	case UIA_DocumentControlTypeId:    return "Document";
	case UIA_SplitButtonControlTypeId: return "SplitButton";
	case UIA_WindowControlTypeId:      return "Window";
	case UIA_PaneControlTypeId:        return "Pane";
	case UIA_HeaderControlTypeId:      return "Header";
	case UIA_HeaderItemControlTypeId:  return "HeaderItem";
	case UIA_TableControlTypeId:       return "Table";
	case UIA_TitleBarControlTypeId:    return "TitleBar";
	case UIA_SeparatorControlTypeId:   return "Separator";
	default:                           return "Control";
	}
}

std::string BstrToUtf8(BSTR b)
{
	if (!b) return {};
	const UINT len = SysStringLen(b);
	if (len == 0) return {};
	return WideToUtf8(std::wstring(b, len));
}

} // namespace

void vncAgentServer::HandleUiTreeReq(const std::vector<uint8_t>& payload)
{
	UiTreeReq req;
	if (!DecodeUiTreeReq(payload.data(), payload.size(), req)) {
		if (m_cb.send) {
			UiTreeResp r{ 0, kErrBadRequest, 0, {} };
			m_cb.send(kPrioBulk, kUiTreeResp, EncodeUiTreeResp(r));
		}
		return;
	}
	if (!m_authenticated.load()) {
		if (m_cb.send) {
			UiTreeResp r{ req.reqId, kErrAuthRequired, 0, {} };
			m_cb.send(kPrioBulk, kUiTreeResp, EncodeUiTreeResp(r));
		}
		return;
	}
	if (!m_cfg.allowUiTree) {
		if (m_cb.send) {
			UiTreeResp r{ req.reqId, kErrDisabled, 0, {} };
			m_cb.send(kPrioBulk, kUiTreeResp, EncodeUiTreeResp(r));
		}
		return;
	}

	// Run UIA traversal on a detached worker thread so slow apps never stall the RFB reader thread.
	std::thread([this, req]() {
		UiTreeResp resp;
		resp.reqId = req.reqId;

		const HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		const bool coInit = SUCCEEDED(coHr);

		IUIAutomation* uia = nullptr;
		HRESULT hr = CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
			IID_IUIAutomation, reinterpret_cast<void**>(&uia));
		if (FAILED(hr) || !uia) {
			resp.status = kErrInternal;
			if (coInit) CoUninitialize();
			if (!m_shuttingDown.load() && m_cb.send)
				m_cb.send(kPrioBulk, kUiTreeResp, EncodeUiTreeResp(resp));
			return;
		}

		HWND targetHwnd = req.hwnd
			? reinterpret_cast<HWND>(static_cast<uintptr_t>(req.hwnd))
			: GetForegroundWindow();
		resp.windowHwnd = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(targetHwnd));

		IUIAutomationElement* root = nullptr;
		if (targetHwnd && IsWindow(targetHwnd))
			hr = uia->ElementFromHandle(targetHwnd, &root);
		else
			hr = uia->GetRootElement(&root);

		if (FAILED(hr) || !root) {
			uia->Release();
			if (coInit) CoUninitialize();
			resp.status = kErrNotFound;
			if (!m_shuttingDown.load() && m_cb.send)
				m_cb.send(kPrioBulk, kUiTreeResp, EncodeUiTreeResp(resp));
			return;
		}

		IUIAutomationTreeWalker* walker = nullptr;
		uia->get_ControlViewWalker(&walker);

		const int maxDepth = std::clamp<int>(req.maxDepth ? req.maxDepth : 8, 1, 16);
		const int maxNodes = std::clamp<int>(req.maxNodes ? req.maxNodes : 400, 1, 1000);
		const bool includeOffscreen = (req.flags & 0x01) != 0;

		minijson::Value elems = minijson::Value::MakeArray();
		struct QueueItem {
			IUIAutomationElement* el;
			int depth;
		};
		std::queue<QueueItem> q;
		q.push({ root, 0 });
		int nextId = 1;

		while (!q.empty() && nextId <= maxNodes && !m_shuttingDown.load()) {
			QueueItem cur = q.front();
			q.pop();

			BOOL offscreen = FALSE;
			cur.el->get_CurrentIsOffscreen(&offscreen);
			RECT rc = {};
			cur.el->get_CurrentBoundingRectangle(&rc);
			const int w = rc.right - rc.left;
			const int h = rc.bottom - rc.top;

			if (includeOffscreen || (!offscreen && w > 0 && h > 0)) {
				CONTROLTYPEID ct = 0;
				cur.el->get_CurrentControlType(&ct);
				BSTR bName = nullptr, bAid = nullptr, bCls = nullptr;
				cur.el->get_CurrentName(&bName);
				cur.el->get_CurrentAutomationId(&bAid);
				cur.el->get_CurrentClassName(&bCls);
				BOOL enabled = TRUE, focused = FALSE;
				cur.el->get_CurrentIsEnabled(&enabled);
				cur.el->get_CurrentHasKeyboardFocus(&focused);

				std::string valStr;
				IUIAutomationValuePattern* vp = nullptr;
				if (SUCCEEDED(cur.el->GetCurrentPatternAs(UIA_ValuePatternId,
					IID_IUIAutomationValuePattern, reinterpret_cast<void**>(&vp))) && vp) {
					BSTR bVal = nullptr;
					if (SUCCEEDED(vp->get_CurrentValue(&bVal)) && bVal) {
						valStr = BstrToUtf8(bVal);
						if (valStr.size() > 256) valStr.resize(256);
						SysFreeString(bVal);
					}
					vp->Release();
				}

				minijson::Value node = minijson::Value::MakeObject();
				node.Set("id", nextId++);
				node.Set("role", ControlTypeName(ct));
				std::string name = BstrToUtf8(bName);
				if (name.size() > 256) name.resize(256);
				if (!name.empty()) node.Set("name", name);
				std::string aid = BstrToUtf8(bAid);
				if (!aid.empty()) node.Set("automation_id", aid);
				std::string cls = BstrToUtf8(bCls);
				if (!cls.empty()) node.Set("class_name", cls);
				node.Set("enabled", enabled != FALSE);
				if (focused) node.Set("focused", true);
				if (!valStr.empty()) node.Set("value", valStr);
				minijson::Value rObj = minijson::Value::MakeObject();
				rObj.Set("x", static_cast<int64_t>(rc.left));
				rObj.Set("y", static_cast<int64_t>(rc.top));
				rObj.Set("w", static_cast<int64_t>(w));
				rObj.Set("h", static_cast<int64_t>(h));
				node.Set("rect", std::move(rObj));
				elems.Push(std::move(node));

				if (bName) SysFreeString(bName);
				if (bAid) SysFreeString(bAid);
				if (bCls) SysFreeString(bCls);
			}

			if (walker && cur.depth < maxDepth && nextId <= maxNodes) {
				IUIAutomationElement* child = nullptr;
				if (SUCCEEDED(walker->GetFirstChildElement(cur.el, &child)) && child) {
					int siblings = 0;
					while (child && siblings < 200 && nextId + static_cast<int>(q.size()) <= maxNodes * 2) {
						q.push({ child, cur.depth + 1 });
						IUIAutomationElement* next = nullptr;
						if (FAILED(walker->GetNextSiblingElement(child, &next)))
							next = nullptr;
						child = next;
						++siblings;
					}
					if (child) child->Release();
				}
			}

			cur.el->Release();
		}

		while (!q.empty()) {
			q.front().el->Release();
			q.pop();
		}
		if (walker) walker->Release();
		uia->Release();
		if (coInit) CoUninitialize();

		minijson::Value doc = minijson::Value::MakeObject();
		doc.Set("window_hwnd", static_cast<int64_t>(resp.windowHwnd));
		doc.Set("elements", std::move(elems));
		const std::string json = doc.Dump();
		resp.status = kOk;
		resp.payload.assign(json.begin(), json.end());
		if (!m_shuttingDown.load() && m_cb.send)
			m_cb.send(kPrioBulk, kUiTreeResp, EncodeUiTreeResp(resp));
	}).detach();
}

#endif // _WIN32
