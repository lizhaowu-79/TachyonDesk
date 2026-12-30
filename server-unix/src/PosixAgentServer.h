// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

// POSIX server-side implementation of extension channel 6 (common/AgentProto.h).
// Supports Caps, optional AgentToken HMAC-SHA256 auth, streaming POSIX shell,
// Unicode typing, window actions, clipboard get/set, and UI tree dispatch.

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Platform.h"
#include "PosixShell.h"
#include "common/AgentProto.h"
#include "common/ExtChannel.h"

namespace tachyon {

class PosixAgentServer {
public:
	struct Config {
		bool allowShell = false;
		bool allowUnicodeInput = true;
		bool allowWindowAction = true;
		bool allowClipboard = true;
		bool allowUiTree = false;
		bool requireEncryption = false;
		bool connectionEncrypted = false;
		bool killShellsOnDisconnect = true;
		std::string agentToken;
	};

	struct Callbacks {
		std::function<bool(extmsg::ExtPriority prio, uint8_t subtype,
		                   const std::vector<uint8_t>& payload)> send;
		std::function<void(int level, const std::string& msg)> log;
	};

	PosixAgentServer(Config cfg, Callbacks cb,
	                 IInputInjector* input,
	                 IClipboard* clipboard,
	                 IUiTreeProvider* uiTree);
	~PosixAgentServer();

	PosixAgentServer(const PosixAgentServer&) = delete;
	PosixAgentServer& operator=(const PosixAgentServer&) = delete;

	void OnConnected();
	void OnMessage(uint8_t subtype, std::vector<uint8_t>& payload);
	void Shutdown();

	static std::array<uint8_t, agentproto::kHmacBytes> ComputeAuthHmac(
		const std::string& token,
		const std::array<uint8_t, agentproto::kNonceBytes>& nonce);

private:
	uint32_t ComputeEffectiveCaps() const;
	bool EnsureAuthorized(uint32_t reqId, uint8_t replySubtype, uint32_t requiredCap);
	void SendActionReply(uint32_t reqId, uint32_t status, const std::string& message = {});

	void HandleAuthReq(const uint8_t* p, size_t n);
	void HandleShellStart(const uint8_t* p, size_t n);
	void HandleShellInput(const uint8_t* p, size_t n);
	void HandleShellKill(const uint8_t* p, size_t n);
	void HandleTypeUnicode(const uint8_t* p, size_t n);
	void HandleWindowAction(const uint8_t* p, size_t n);
	void HandleClipboardGet(const uint8_t* p, size_t n);
	void HandleClipboardSet(const uint8_t* p, size_t n);
	void HandleUiTreeReq(const uint8_t* p, size_t n);

	Config m_cfg;
	Callbacks m_cb;
	IInputInjector* m_input;
	IClipboard* m_clipboard;
	IUiTreeProvider* m_uiTree;

	std::array<uint8_t, agentproto::kNonceBytes> m_nonce{};
	std::atomic<bool> m_authenticated{false};
	std::atomic<bool> m_shuttingDown{false};
	std::unique_ptr<PosixShellManager> m_shells;
};

} // namespace tachyon
