// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

// Bridges extmsg::ExtChannel onto LibVNCServer:
//   - Registers rfbEncodingExtCaps (0xFFFF8100) pseudo-encoding handler
//   - Registers rfbExtMsg (101) custom client->server message handler
//   - Hosts per-client PosixFileManServer (ch 5) and PosixAgentServer (ch 6)

#pragma once

#include <rfb/rfb.h>

#include <memory>
#include <mutex>

#include "Platform.h"
#include "PosixAgentServer.h"
#include "PosixFileMan.h"
#include "common/ExtChannel.h"

namespace tachyon {

class ClientExtBridge final : public extmsg::ExtChannel {
public:
	struct Options {
		bool enableFiles = true;
		bool enableAgent = true;
		PosixAgentServer::Config agentConfig;
	};

	ClientExtBridge(rfbClientPtr cl, Options opts,
	                IInputInjector* input,
	                IClipboard* clipboard,
	                IUiTreeProvider* uiTree);
	~ClientExtBridge() override;

	void OpenForClient();
	void Shutdown();
	bool ReadClientFrame(rfbClientPtr cl);

	static void RegisterProtocolExtensions();

protected:
	bool WriteFrame(const uint8_t header[extmsg::kHeaderSize],
	                const uint8_t* payload, size_t len) override;
	void OnNegotiated(uint32_t mask) override;
	void OnTransportError() override;
	void Log(int level, const std::string& msg) override;

private:
	rfbClientPtr m_cl;
	Options m_opts;
	IInputInjector* m_input;
	IClipboard* m_clipboard;
	IUiTreeProvider* m_uiTree;

	std::mutex m_writeMutex;
	std::unique_ptr<PosixFileManServer> m_fileMan;
	std::unique_ptr<PosixAgentServer> m_agent;
};

} // namespace tachyon
