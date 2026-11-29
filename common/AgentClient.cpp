// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

#include "AgentClient.h"

#include <utility>

namespace agentclient {

using namespace agentproto;
using namespace extmsg;

AgentClient::AgentClient(Callbacks cb) : m_cb(std::move(cb)) {}

AgentClient::~AgentClient()
{
	OnDisconnected();
}

void AgentClient::SetAgentToken(const std::string& token)
{
	std::lock_guard<std::mutex> lk(m_mu);
	m_agentToken = token;
}

void AgentClient::OnConnected()
{
	{
		std::lock_guard<std::mutex> lk(m_mu);
		m_info = RemoteInfo{};
		m_connected = true;
	}
	m_cv.notify_all();
}

void AgentClient::OnDisconnected()
{
	{
		std::lock_guard<std::mutex> lk(m_mu);
		m_connected = false;
		for (auto& kv : m_pending) {
			kv.second->done = true;
			kv.second->status = kErrInternal;
			kv.second->message = "disconnected";
		}
		m_pending.clear();
		for (auto& kv : m_jobs) {
			if (!kv.second->exited) {
				kv.second->exited = true;
				kv.second->reason = kExitDisconnect;
				kv.second->finalStdoutSeq = kv.second->gotStdoutChunks;
				kv.second->finalStderrSeq = kv.second->gotStderrChunks;
			}
		}
	}
	m_cv.notify_all();
}

bool AgentClient::WaitReady(int timeoutMs, std::string* errorOut)
{
	std::unique_lock<std::mutex> lk(m_mu);
	const bool ok = m_cv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] {
		if (!m_connected.load())
			return true;
		if (!m_info.capsReceived)
			return false;
		if (!m_info.authRequired)
			return true;
		return m_info.authenticated || !m_info.authError.empty();
	});
	if (!ok) {
		if (errorOut) *errorOut = "timed out waiting for agent channel capabilities";
		return false;
	}
	if (!m_connected.load()) {
		if (errorOut) *errorOut = "disconnected";
		return false;
	}
	if (!m_info.authError.empty()) {
		if (errorOut) *errorOut = m_info.authError;
		return false;
	}
	return m_info.authenticated;
}

RemoteInfo AgentClient::GetRemoteInfo() const
{
	std::lock_guard<std::mutex> lk(m_mu);
	return m_info;
}

void AgentClient::OnMessage(uint8_t subtype, std::vector<uint8_t>& payload)
{
	switch (subtype) {
	case kCaps: {
		agentproto::Caps c;
		if (!DecodeCaps(payload.data(), payload.size(), c))
			return;
		bool sendAuth = false;
		std::string token;
		std::array<uint8_t, kNonceBytes> nonce = c.nonce;
		{
			std::lock_guard<std::mutex> lk(m_mu);
			m_info.capsReceived = true;
			m_info.authRequired = c.authRequired;
			m_info.effectiveCaps = c.authRequired ? 0 : c.capMask;
			m_info.authenticated = !c.authRequired;
			m_info.authError.clear();
			m_info.hostname = c.hostname;
			m_info.osVersion = c.osVersion;
			m_info.arch = c.arch;
			m_info.desktopUser = c.desktopUser;
			if (c.authRequired) {
				if (m_agentToken.empty()) {
					m_info.authError = "server requires AgentToken, but none is configured locally";
				} else if (!m_cb.computeHmac) {
					m_info.authError = "HMAC callback not configured";
				} else {
					token = m_agentToken;
					sendAuth = true;
				}
			}
		}
		if (sendAuth && m_cb.send) {
			AuthReq req;
			req.hmac = m_cb.computeHmac(token, nonce);
			m_cb.send(kPrioControl, kAuthReq, EncodeAuthReq(req));
		}
		m_cv.notify_all();
		break;
	}
	case kAuthResp: {
		AuthResp r;
		if (!DecodeAuthResp(payload.data(), payload.size(), r))
			return;
		{
			std::lock_guard<std::mutex> lk(m_mu);
			if (r.status == kOk) {
				m_info.authenticated = true;
				m_info.effectiveCaps = r.effectiveCapMask;
				m_info.authError.clear();
			} else {
				m_info.authenticated = false;
				m_info.effectiveCaps = 0;
				m_info.authError = r.message.empty() ? StatusName(r.status) : r.message;
			}
		}
		m_cv.notify_all();
		break;
	}
	case kShellStarted: {
		ShellStarted r;
		if (!DecodeShellStarted(payload.data(), payload.size(), r))
			return;
		{
			std::lock_guard<std::mutex> lk(m_mu);
			auto it = m_pending.find(r.reqId);
			if (it != m_pending.end()) {
				it->second->status = r.status;
				it->second->message = r.message;
				it->second->jobId = r.jobId;
				it->second->pid = r.pid;
				it->second->done = true;
				if (r.status == kOk && r.jobId != 0) {
					auto job = std::make_shared<JobState>();
					job->jobId = r.jobId;
					job->pid = r.pid;
					job->command = it->second->text;
					m_jobs[r.jobId] = std::move(job);
				}
				m_pending.erase(it);
			}
		}
		m_cv.notify_all();
		break;
	}
	case kShellOutput: {
		ShellOutput o;
		if (!DecodeShellOutput(payload.data(), payload.size(), o))
			return;
		{
			std::lock_guard<std::mutex> lk(m_mu);
			auto it = m_jobs.find(o.jobId);
			if (it != m_jobs.end()) {
				auto& j = it->second;
				if (o.stream == kStreamStderr) {
					j->stderrBuf.append(reinterpret_cast<const char*>(o.data.data()), o.data.size());
					++j->gotStderrChunks;
				} else {
					j->stdoutBuf.append(reinterpret_cast<const char*>(o.data.data()), o.data.size());
					++j->gotStdoutChunks;
				}
			}
		}
		m_cv.notify_all();
		break;
	}
	case kShellExit: {
		ShellExit ex;
		if (!DecodeShellExit(payload.data(), payload.size(), ex))
			return;
		{
			std::lock_guard<std::mutex> lk(m_mu);
			auto it = m_jobs.find(ex.jobId);
			if (it != m_jobs.end()) {
				auto& j = it->second;
				j->exited = true;
				j->exitCode = ex.exitCode;
				j->reason = ex.reason;
				j->truncated = ex.truncated;
				j->finalStdoutSeq = ex.finalStdoutSeq;
				j->finalStderrSeq = ex.finalStderrSeq;
			}
		}
		m_cv.notify_all();
		break;
	}
	case kClipboardData: {
		ClipboardData cd;
		if (!DecodeClipboardData(payload.data(), payload.size(), cd))
			return;
		{
			std::lock_guard<std::mutex> lk(m_mu);
			auto it = m_pending.find(cd.reqId);
			if (it != m_pending.end()) {
				it->second->status = cd.status;
				it->second->truncated = cd.truncated;
				it->second->text = std::move(cd.text);
				it->second->done = true;
				m_pending.erase(it);
			}
		}
		m_cv.notify_all();
		break;
	}
	case kActionReply: {
		ActionReply ar;
		if (!DecodeActionReply(payload.data(), payload.size(), ar))
			return;
		{
			std::lock_guard<std::mutex> lk(m_mu);
			auto it = m_pending.find(ar.reqId);
			if (it != m_pending.end()) {
				it->second->status = ar.status;
				it->second->message = std::move(ar.message);
				it->second->done = true;
				m_pending.erase(it);
			}
		}
		m_cv.notify_all();
		break;
	}
	case kUiTreeResp: {
		UiTreeResp ur;
		if (!DecodeUiTreeResp(payload.data(), payload.size(), ur))
			return;
		{
			std::lock_guard<std::mutex> lk(m_mu);
			auto it = m_pending.find(ur.reqId);
			if (it != m_pending.end()) {
				it->second->status = ur.status;
				it->second->hwnd = ur.windowHwnd;
				it->second->text.assign(reinterpret_cast<const char*>(ur.payload.data()), ur.payload.size());
				it->second->done = true;
				m_pending.erase(it);
			}
		}
		m_cv.notify_all();
		break;
	}
	default:
		break;
	}
}

ShellStartResult AgentClient::StartShell(const std::string& command, uint8_t shellType,
                                         const std::string& cwd, uint32_t maxOutputBytes,
                                         bool mergeStderr, int startTimeoutMs)
{
	ShellStartResult out;
	if (!m_connected.load() || !m_cb.send) {
		out.status = kErrInternal;
		out.message = "not connected";
		return out;
	}

	uint32_t reqId = 0;
	auto pending = std::make_shared<PendingReq>();
	pending->text = command;
	{
		std::lock_guard<std::mutex> lk(m_mu);
		reqId = m_nextReqId++;
		m_pending[reqId] = pending;
	}

	ShellStart req;
	req.reqId = reqId;
	req.shellType = shellType;
	req.flags = mergeStderr ? kShellMergeStderr : 0;
	req.maxOutputBytes = maxOutputBytes;
	req.cwd = cwd;
	req.command = command;

	if (!m_cb.send(kPrioControl, kShellStart, EncodeShellStart(req))) {
		std::lock_guard<std::mutex> lk(m_mu);
		m_pending.erase(reqId);
		out.status = kErrInternal;
		out.message = "failed to send ShellStart";
		return out;
	}

	std::unique_lock<std::mutex> lk(m_mu);
	if (!m_cv.wait_for(lk, std::chrono::milliseconds(startTimeoutMs), [&] { return pending->done; })) {
		m_pending.erase(reqId);
		out.status = kErrInternal;
		out.message = "timed out waiting for ShellStarted";
		return out;
	}
	out.status = pending->status;
	out.message = pending->message;
	out.jobId = pending->jobId;
	out.pid = pending->pid;
	return out;
}

ShellExecResult AgentClient::ExecShell(const std::string& command, uint8_t shellType,
                                       const std::string& cwd, int timeoutMs,
                                       uint32_t maxOutputBytes, bool mergeStderr)
{
	ShellExecResult out;
	const auto t0 = std::chrono::steady_clock::now();
	const auto started = StartShell(command, shellType, cwd, maxOutputBytes, mergeStderr);
	if (!started.Ok()) {
		out.status = started.status;
		out.message = started.message;
		return out;
	}

	out.jobId = started.jobId;
	out.pid = started.pid;

	std::shared_ptr<JobState> job;
	{
		std::lock_guard<std::mutex> lk(m_mu);
		auto it = m_jobs.find(started.jobId);
		if (it != m_jobs.end())
			job = it->second;
	}
	if (!job) {
		out.status = kErrInternal;
		out.message = "job state missing";
		return out;
	}

	const int effectiveTimeout = timeoutMs > 0 ? timeoutMs : 30000;
	const auto deadline = t0 + std::chrono::milliseconds(effectiveTimeout);

	{
		std::unique_lock<std::mutex> lk(m_mu);
		const bool finished = m_cv.wait_until(lk, deadline, [&] {
			return !m_connected.load() || job->AllOutputReceived();
		});
		if (!finished && !job->exited) {
			out.timedOut = true;
			lk.unlock();
			KillShell(started.jobId);
			lk.lock();
			m_cv.wait_for(lk, std::chrono::seconds(5), [&] {
				return !m_connected.load() || job->AllOutputReceived();
			});
		}
		out.exitCode = job->exitCode;
		out.reason = out.timedOut ? kExitTimeout : job->reason;
		out.truncated = job->truncated;
		out.stdoutText = std::move(job->stdoutBuf);
		out.stderrText = std::move(job->stderrBuf);
		m_jobs.erase(started.jobId);
	}

	const auto t1 = std::chrono::steady_clock::now();
	out.durationMs = static_cast<uint64_t>(
		std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count());
	return out;
}

ShellPollResult AgentClient::PollShell(uint32_t jobId, int waitMs)
{
	ShellPollResult out;
	std::unique_lock<std::mutex> lk(m_mu);
	auto it = m_jobs.find(jobId);
	if (it == m_jobs.end()) {
		out.status = kErrNotFound;
		out.message = "job not found";
		return out;
	}
	auto job = it->second;
	if (waitMs > 0 && job->stdoutBuf.empty() && job->stderrBuf.empty() && !job->AllOutputReceived()) {
		m_cv.wait_for(lk, std::chrono::milliseconds(waitMs), [&] {
			return !m_connected.load() || !job->stdoutBuf.empty() || !job->stderrBuf.empty() || job->AllOutputReceived();
		});
	}
	out.running = !job->AllOutputReceived();
	out.exitCode = job->exitCode;
	out.reason = job->reason;
	out.truncated = job->truncated;
	out.stdoutDelta.swap(job->stdoutBuf);
	out.stderrDelta.swap(job->stderrBuf);
	if (!out.running)
		m_jobs.erase(jobId);
	return out;
}

ActionResult AgentClient::WriteShell(uint32_t jobId, const std::string& data, bool eof)
{
	ActionResult out;
	if (!m_connected.load() || !m_cb.send) {
		out.status = kErrInternal;
		out.message = "not connected";
		return out;
	}
	{
		std::lock_guard<std::mutex> lk(m_mu);
		if (m_jobs.find(jobId) == m_jobs.end()) {
			out.status = kErrNotFound;
			out.message = "job not found";
			return out;
		}
	}
	ShellInput in;
	in.jobId = jobId;
	in.eof = eof;
	in.data.assign(data.begin(), data.end());
	if (!m_cb.send(kPrioControl, kShellInput, EncodeShellInput(in))) {
		out.status = kErrInternal;
		out.message = "failed to send ShellInput";
	}
	return out;
}

ActionResult AgentClient::KillShell(uint32_t jobId)
{
	ActionResult out;
	if (!m_connected.load() || !m_cb.send) {
		out.status = kErrInternal;
		out.message = "not connected";
		return out;
	}
	ShellKill k{ jobId };
	if (!m_cb.send(kPrioControl, kShellKill, EncodeShellKill(k))) {
		out.status = kErrInternal;
		out.message = "failed to send ShellKill";
	}
	return out;
}

std::vector<ShellJobSummary> AgentClient::ListShells() const
{
	std::lock_guard<std::mutex> lk(m_mu);
	std::vector<ShellJobSummary> list;
	list.reserve(m_jobs.size());
	for (const auto& kv : m_jobs) {
		const auto& j = kv.second;
		list.push_back({ j->jobId, j->pid, !j->AllOutputReceived(), j->exitCode, j->command });
	}
	return list;
}

ActionResult AgentClient::TypeUnicode(const std::string& text, bool pressEnter, int timeoutMs)
{
	ActionResult out;
	if (!m_connected.load() || !m_cb.send) {
		out.status = kErrInternal;
		out.message = "not connected";
		return out;
	}
	uint32_t reqId = 0;
	auto pending = std::make_shared<PendingReq>();
	{
		std::lock_guard<std::mutex> lk(m_mu);
		reqId = m_nextReqId++;
		m_pending[reqId] = pending;
	}
	agentproto::TypeUnicode req{ reqId, static_cast<uint8_t>(pressEnter ? kTypePressEnter : 0), text };
	if (!m_cb.send(kPrioControl, kTypeUnicode, EncodeTypeUnicode(req))) {
		std::lock_guard<std::mutex> lk(m_mu);
		m_pending.erase(reqId);
		out.status = kErrInternal;
		out.message = "failed to send TypeUnicode";
		return out;
	}
	std::unique_lock<std::mutex> lk(m_mu);
	if (!m_cv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] { return pending->done; })) {
		m_pending.erase(reqId);
		out.status = kErrInternal;
		out.message = "timed out waiting for TypeUnicode reply";
		return out;
	}
	out.status = pending->status;
	out.message = pending->message;
	return out;
}

ActionResult AgentClient::WindowAction(uint64_t hwnd, uint8_t action, int timeoutMs)
{
	ActionResult out;
	if (!m_connected.load() || !m_cb.send) {
		out.status = kErrInternal;
		out.message = "not connected";
		return out;
	}
	uint32_t reqId = 0;
	auto pending = std::make_shared<PendingReq>();
	{
		std::lock_guard<std::mutex> lk(m_mu);
		reqId = m_nextReqId++;
		m_pending[reqId] = pending;
	}
	agentproto::WindowAction req{ reqId, hwnd, action };
	if (!m_cb.send(kPrioControl, kWindowAction, EncodeWindowAction(req))) {
		std::lock_guard<std::mutex> lk(m_mu);
		m_pending.erase(reqId);
		out.status = kErrInternal;
		out.message = "failed to send WindowAction";
		return out;
	}
	std::unique_lock<std::mutex> lk(m_mu);
	if (!m_cv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] { return pending->done; })) {
		m_pending.erase(reqId);
		out.status = kErrInternal;
		out.message = "timed out waiting for WindowAction reply";
		return out;
	}
	out.status = pending->status;
	out.message = pending->message;
	return out;
}

ClipboardResult AgentClient::ClipboardGet(uint32_t maxBytes, int timeoutMs)
{
	ClipboardResult out;
	if (!m_connected.load() || !m_cb.send) {
		out.status = kErrInternal;
		out.message = "not connected";
		return out;
	}
	uint32_t reqId = 0;
	auto pending = std::make_shared<PendingReq>();
	{
		std::lock_guard<std::mutex> lk(m_mu);
		reqId = m_nextReqId++;
		m_pending[reqId] = pending;
	}
	agentproto::ClipboardGet req{ reqId, maxBytes };
	if (!m_cb.send(kPrioControl, kClipboardGet, EncodeClipboardGet(req))) {
		std::lock_guard<std::mutex> lk(m_mu);
		m_pending.erase(reqId);
		out.status = kErrInternal;
		out.message = "failed to send ClipboardGet";
		return out;
	}
	std::unique_lock<std::mutex> lk(m_mu);
	if (!m_cv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] { return pending->done; })) {
		m_pending.erase(reqId);
		out.status = kErrInternal;
		out.message = "timed out waiting for ClipboardData";
		return out;
	}
	out.status = pending->status;
	out.message = pending->message;
	out.truncated = pending->truncated;
	out.text = std::move(pending->text);
	return out;
}

ActionResult AgentClient::ClipboardSet(const std::string& text, int timeoutMs)
{
	ActionResult out;
	if (!m_connected.load() || !m_cb.send) {
		out.status = kErrInternal;
		out.message = "not connected";
		return out;
	}
	uint32_t reqId = 0;
	auto pending = std::make_shared<PendingReq>();
	{
		std::lock_guard<std::mutex> lk(m_mu);
		reqId = m_nextReqId++;
		m_pending[reqId] = pending;
	}
	agentproto::ClipboardSet req{ reqId, text };
	if (!m_cb.send(kPrioControl, kClipboardSet, EncodeClipboardSet(req))) {
		std::lock_guard<std::mutex> lk(m_mu);
		m_pending.erase(reqId);
		out.status = kErrInternal;
		out.message = "failed to send ClipboardSet";
		return out;
	}
	std::unique_lock<std::mutex> lk(m_mu);
	if (!m_cv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] { return pending->done; })) {
		m_pending.erase(reqId);
		out.status = kErrInternal;
		out.message = "timed out waiting for ClipboardSet reply";
		return out;
	}
	out.status = pending->status;
	out.message = pending->message;
	return out;
}

UiTreeResult AgentClient::GetUiTree(uint64_t hwnd, uint16_t maxDepth, uint16_t maxNodes,
                                    uint8_t flags, int timeoutMs)
{
	UiTreeResult out;
	if (!m_connected.load() || !m_cb.send) {
		out.status = kErrInternal;
		out.message = "not connected";
		return out;
	}
	uint32_t reqId = 0;
	auto pending = std::make_shared<PendingReq>();
	{
		std::lock_guard<std::mutex> lk(m_mu);
		reqId = m_nextReqId++;
		m_pending[reqId] = pending;
	}
	UiTreeReq req{ reqId, hwnd, maxDepth, maxNodes, flags };
	if (!m_cb.send(kPrioControl, kUiTreeReq, EncodeUiTreeReq(req))) {
		std::lock_guard<std::mutex> lk(m_mu);
		m_pending.erase(reqId);
		out.status = kErrInternal;
		out.message = "failed to send UiTreeReq";
		return out;
	}
	std::unique_lock<std::mutex> lk(m_mu);
	if (!m_cv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] { return pending->done; })) {
		m_pending.erase(reqId);
		out.status = kErrInternal;
		out.message = "timed out waiting for UiTreeResp";
		return out;
	}
	out.status = pending->status;
	out.message = pending->message;
	out.windowHwnd = pending->hwnd;
	out.json = std::move(pending->text);
	return out;
}

} // namespace agentclient
