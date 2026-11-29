// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

// Client-side engine for extension channel kChAgent (channel 6).
// See docs/agent-design.md sections 2 and 4.
//
// Threads: OnMessage() runs on the transport's reader thread and never blocks
// on the network. All *Sync / ExecShell / StartShell calls block on condition
// variables and are intended for worker threads (e.g. AgentHub RPC workers).

#pragma once

#include "AgentProto.h"
#include "ExtChannel.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace agentclient {

struct Callbacks {
	std::function<bool(extmsg::ExtPriority prio, uint8_t subtype, const std::vector<uint8_t>& payload)> send;
	std::function<void(int level, const std::string& msg)> log;
	// Compute HMAC-SHA256(key = token, msg = nonce) for optional AgentToken auth.
	std::function<std::array<uint8_t, agentproto::kHmacBytes>(
		const std::string& token, const std::array<uint8_t, agentproto::kNonceBytes>& nonce)> computeHmac;
};

struct ActionResult {
	uint32_t status = agentproto::kOk;
	std::string message;
	bool Ok() const { return status == agentproto::kOk; }
};

struct ShellExecResult {
	uint32_t status = agentproto::kOk;
	std::string message;
	uint32_t jobId = 0;
	uint32_t pid = 0;
	int32_t exitCode = 0;
	uint8_t reason = agentproto::kExitNormal;
	bool timedOut = false;
	bool truncated = false;
	uint64_t durationMs = 0;
	std::string stdoutText;
	std::string stderrText;
	bool Ok() const { return status == agentproto::kOk; }
};

struct ShellStartResult {
	uint32_t status = agentproto::kOk;
	std::string message;
	uint32_t jobId = 0;
	uint32_t pid = 0;
	bool Ok() const { return status == agentproto::kOk; }
};

struct ShellPollResult {
	uint32_t status = agentproto::kOk;
	std::string message;
	bool running = false;
	int32_t exitCode = 0;
	uint8_t reason = agentproto::kExitNormal;
	bool truncated = false;
	std::string stdoutDelta;
	std::string stderrDelta;
	bool Ok() const { return status == agentproto::kOk; }
};

struct ShellJobSummary {
	uint32_t jobId = 0;
	uint32_t pid = 0;
	bool running = false;
	int32_t exitCode = 0;
	std::string command;
};

struct ClipboardResult {
	uint32_t status = agentproto::kOk;
	std::string message;
	bool truncated = false;
	std::string text;
	bool Ok() const { return status == agentproto::kOk; }
};

struct UiTreeResult {
	uint32_t status = agentproto::kOk;
	std::string message;
	uint64_t windowHwnd = 0;
	std::string json;
	bool Ok() const { return status == agentproto::kOk; }
};

struct RemoteInfo {
	bool capsReceived = false;
	bool authRequired = false;
	bool authenticated = false;
	uint32_t effectiveCaps = 0;
	std::string authError;
	std::string hostname;
	std::string osVersion;
	std::string arch;
	std::string desktopUser;
};

class AgentClient {
public:
	explicit AgentClient(Callbacks cb);
	~AgentClient();

	AgentClient(const AgentClient&) = delete;
	AgentClient& operator=(const AgentClient&) = delete;

	// Set optional AgentToken before connecting (used when server sets authRequired).
	void SetAgentToken(const std::string& token);

	void OnConnected();
	void OnDisconnected();
	bool Connected() const { return m_connected.load(); }

	// Wait until server kCaps (and optional kAuthResp) has completed.
	bool WaitReady(int timeoutMs, std::string* errorOut = nullptr);
	RemoteInfo GetRemoteInfo() const;

	// Reader-thread entry point for channel kChAgent.
	void OnMessage(uint8_t subtype, std::vector<uint8_t>& payload);

	// Synchronous shell execution: starts a job, collects all output until exit
	// (waiting for finalStdoutSeq / finalStderrSeq), or kills on timeoutMs.
	ShellExecResult ExecShell(const std::string& command, uint8_t shellType,
	                          const std::string& cwd, int timeoutMs,
	                          uint32_t maxOutputBytes = 0, bool mergeStderr = false);

	// Asynchronous shell job control.
	ShellStartResult StartShell(const std::string& command, uint8_t shellType,
	                            const std::string& cwd, uint32_t maxOutputBytes = 0,
	                            bool mergeStderr = false, int startTimeoutMs = 15000);
	ShellPollResult PollShell(uint32_t jobId, int waitMs = 0);
	ActionResult WriteShell(uint32_t jobId, const std::string& data, bool eof);
	ActionResult KillShell(uint32_t jobId);
	std::vector<ShellJobSummary> ListShells() const;

	// Native Unicode text injection, window actions, remote text clipboard, and UIA tree.
	ActionResult TypeUnicode(const std::string& text, bool pressEnter = false, int timeoutMs = 15000);
	ActionResult WindowAction(uint64_t hwnd, uint8_t action, int timeoutMs = 10000);
	ClipboardResult ClipboardGet(uint32_t maxBytes = 0, int timeoutMs = 10000);
	ActionResult ClipboardSet(const std::string& text, int timeoutMs = 10000);
	UiTreeResult GetUiTree(uint64_t hwnd = 0, uint16_t maxDepth = 8, uint16_t maxNodes = 400,
	                       uint8_t flags = 0, int timeoutMs = 15000);

private:
	struct PendingReq {
		bool done = false;
		uint32_t status = agentproto::kOk;
		std::string message;
		uint32_t jobId = 0;
		uint32_t pid = 0;
		uint64_t hwnd = 0;
		bool truncated = false;
		std::string text;
	};

	struct JobState {
		uint32_t jobId = 0;
		uint32_t pid = 0;
		std::string command;
		bool exited = false;
		int32_t exitCode = 0;
		uint8_t reason = agentproto::kExitNormal;
		bool truncated = false;
		uint32_t finalStdoutSeq = 0;
		uint32_t finalStderrSeq = 0;
		uint32_t gotStdoutChunks = 0;
		uint32_t gotStderrChunks = 0;
		std::string stdoutBuf;
		std::string stderrBuf;
		bool AllOutputReceived() const
		{
			return exited && gotStdoutChunks >= finalStdoutSeq && gotStderrChunks >= finalStderrSeq;
		}
	};

	Callbacks m_cb;
	std::atomic<bool> m_connected{false};

	mutable std::mutex m_mu;
	std::condition_variable m_cv;

	std::string m_agentToken;
	RemoteInfo m_info;
	uint32_t m_nextReqId = 1;
	std::map<uint32_t, std::shared_ptr<PendingReq>> m_pending;
	std::map<uint32_t, std::shared_ptr<JobState>> m_jobs;
};

} // namespace agentclient
