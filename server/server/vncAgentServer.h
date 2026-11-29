// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

// Server-side engine for extension channel kChAgent (channel 6).
// See docs/agent-design.md section 2 and section 6.
//
// Decoupled from vncClient/SettingsManager via Config and Callbacks so it
// can be unit tested directly in tests/agent_shell.

#pragma once

#ifdef _WIN32

#include <winsock2.h>
#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/AgentProto.h"
#include "common/ExtChannel.h"

class vncAgentServer {
public:
	struct Config {
		bool allowShell = false;
		bool allowUnicodeInput = true;
		bool allowWindowAction = true;
		bool allowClipboard = true;
		bool allowUiTree = true;
		bool requireEncryption = true;
		bool connectionEncrypted = false;
		bool remoteInputsAllowed = true;
		std::string agentToken; // empty = no secondary auth required
		int maxConcurrentShells = 4;
		uint32_t maxShellOutputBytes = 4 * 1024 * 1024;
		bool killShellsOnDisconnect = true;
		bool auditLog = true;
		std::string auditLogPath; // optional override; empty = default next to executable / logs
		std::string clientAddress;
	};

	struct Callbacks {
		std::function<bool(extmsg::ExtPriority prio, uint8_t subtype, const std::vector<uint8_t>& payload)> send;
		std::function<void(int level, const std::string& msg)> log;
		// Acquire primary/impersonation token of the logged-on desktop user when
		// running as a service (LocalSystem). Returns true with *token == NULL
		// when already running as the desktop user or when fallback to service
		// identity is permitted; returns false to refuse execution.
		std::function<bool(HANDLE* token)> acquireUserToken;
		std::string userTokenRefusedMessage;
		// Called before injecting Unicode input when single-window mode is active.
		std::function<void()> beforeKeyInput;
		// Called when authentication fails repeatedly and the connection should drop.
		std::function<void()> onAuthTooManyFailures;
	};

	vncAgentServer(Config cfg, Callbacks cb);
	~vncAgentServer();

	vncAgentServer(const vncAgentServer&) = delete;
	vncAgentServer& operator=(const vncAgentServer&) = delete;

	// Called once kChAgent is negotiated with the peer; sends kCaps.
	void OnConnected();

	// Handle one complete message on channel kChAgent (reader thread).
	void OnMessage(uint8_t subtype, std::vector<uint8_t>& payload);

	// Stop all active jobs (if killShellsOnDisconnect) and join worker threads.
	void Shutdown();

	// Helper: compute HMAC-SHA256(key = token, msg = nonce) using libsodium.
	static std::array<uint8_t, agentproto::kHmacBytes> ComputeAuthHmac(
		const std::string& token, const std::array<uint8_t, agentproto::kNonceBytes>& nonce);

private:
	struct ShellJob;

	void HandleAuthReq(const std::vector<uint8_t>& payload);
	void HandleShellStart(const std::vector<uint8_t>& payload);
	void HandleShellInput(const std::vector<uint8_t>& payload);
	void HandleShellKill(const std::vector<uint8_t>& payload);
	void HandleTypeUnicode(const std::vector<uint8_t>& payload);
	void HandleWindowAction(const std::vector<uint8_t>& payload);
	void HandleClipboardGet(const std::vector<uint8_t>& payload);
	void HandleClipboardSet(const std::vector<uint8_t>& payload);
	void HandleUiTreeReq(const std::vector<uint8_t>& payload);

	void SendActionReply(uint32_t reqId, uint32_t status, const std::string& message);
	void WriteAuditEvent(const std::string& event, const std::string& detailsJsonFields);
	uint32_t ComputeEffectiveCaps() const;
	bool CheckAuthenticated(uint32_t reqId, uint8_t replySubtype);
	void ReapFinishedJobsLocked();
	void KillJob(const std::shared_ptr<ShellJob>& job, uint8_t reason);

	Config m_cfg;
	Callbacks m_cb;

	std::atomic<bool> m_shuttingDown{false};
	std::atomic<bool> m_authenticated{false};
	std::array<uint8_t, agentproto::kNonceBytes> m_nonce{};
	int m_authFailures = 0;

	std::mutex m_jobsMutex;
	uint32_t m_nextJobId = 1;
	std::map<uint32_t, std::shared_ptr<ShellJob>> m_jobs;
	std::vector<std::shared_ptr<ShellJob>> m_finishedJobs;

	std::mutex m_auditMutex;
};

#endif // _WIN32
