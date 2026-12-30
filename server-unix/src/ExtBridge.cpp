// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

#include "ExtBridge.h"

#include <cstdio>
#include <vector>

namespace tachyon {

namespace {

rfbBool HandleExtCapsEncoding(rfbClientPtr cl, void** /*data*/, int encoding)
{
	if (encoding == 0)
		return TRUE; // reset encodings
	if (static_cast<uint32_t>(encoding) != extmsg::kCapsEncoding)
		return FALSE;
	auto* bridge = static_cast<ClientExtBridge*>(cl->clientData);
	if (bridge)
		bridge->OpenForClient();
	return TRUE;
}

rfbBool HandleExtMessage(rfbClientPtr cl, void* /*data*/, const rfbClientToServerMsg* msg)
{
	if (msg->type != extmsg::kMsgType)
		return FALSE;
	auto* bridge = static_cast<ClientExtBridge*>(cl->clientData);
	if (!bridge)
		return FALSE;
	return bridge->ReadClientFrame(cl) ? TRUE : FALSE;
}

rfbProtocolExtension* GetExtension()
{
	static int pseudoEncodings[] = {static_cast<int>(extmsg::kCapsEncoding), 0};
	static rfbProtocolExtension ext = {};
	static bool initialized = false;
	if (!initialized) {
		ext.pseudoEncodings = pseudoEncodings;
		ext.enablePseudoEncoding = HandleExtCapsEncoding;
		ext.handleMessage = HandleExtMessage;
		initialized = true;
	}
	return &ext;
}

} // namespace

void ClientExtBridge::RegisterProtocolExtensions()
{
	rfbRegisterProtocolExtension(GetExtension());
}

ClientExtBridge::ClientExtBridge(rfbClientPtr cl, Options opts,
                                 IInputInjector* input,
                                 IClipboard* clipboard,
                                 IUiTreeProvider* uiTree)
	: ExtChannel(0)
	, m_cl(cl)
	, m_opts(std::move(opts))
	, m_input(input)
	, m_clipboard(clipboard)
	, m_uiTree(uiTree)
{
	uint32_t mask = extmsg::ChannelBit(extmsg::kChControl);
	if (m_opts.enableFiles)
		mask |= extmsg::ChannelBit(extmsg::kChFiles);
	if (m_opts.enableAgent)
		mask |= extmsg::ChannelBit(extmsg::kChAgent);
	SetLocalChannelMask(mask);

	SetHandler(extmsg::kChFiles, [this](uint8_t subtype, std::vector<uint8_t>& payload) {
		if (m_fileMan)
			m_fileMan->OnMessage(subtype, payload);
	});
	SetHandler(extmsg::kChAgent, [this](uint8_t subtype, std::vector<uint8_t>& payload) {
		if (m_agent)
			m_agent->OnMessage(subtype, payload);
	});
}

ClientExtBridge::~ClientExtBridge()
{
	Shutdown();
}

void ClientExtBridge::OpenForClient()
{
	Open();
}

void ClientExtBridge::Shutdown()
{
	if (m_agent) {
		m_agent->Shutdown();
		m_agent.reset();
	}
	if (m_fileMan) {
		m_fileMan->Stop();
		m_fileMan.reset();
	}
	Stop();
}

void ClientExtBridge::OnNegotiated(uint32_t mask)
{
	Log(1, "extmsg negotiated, mask=" + std::to_string(mask));

	if (mask & extmsg::ChannelBit(extmsg::kChFiles)) {
		PosixFileManServer::Callbacks fcb;
		fcb.send = [this](extmsg::ExtPriority prio, uint8_t subtype,
		                  const std::vector<uint8_t>& payload) {
			return Send(prio, extmsg::kChFiles, subtype, payload);
		};
		fcb.log = [this](int level, const std::string& msg) { Log(level, msg); };
		m_fileMan = std::make_unique<PosixFileManServer>(std::move(fcb));
		m_fileMan->Start();
	}

	if (mask & extmsg::ChannelBit(extmsg::kChAgent)) {
		PosixAgentServer::Callbacks acb;
		acb.send = [this](extmsg::ExtPriority prio, uint8_t subtype,
		                  const std::vector<uint8_t>& payload) {
			return Send(prio, extmsg::kChAgent, subtype, payload);
		};
		acb.log = [this](int level, const std::string& msg) { Log(level, msg); };
		m_agent = std::make_unique<PosixAgentServer>(
			m_opts.agentConfig, std::move(acb), m_input, m_clipboard, m_uiTree);
		m_agent->OnConnected();
	}
}

bool ClientExtBridge::WriteFrame(const uint8_t header[extmsg::kHeaderSize],
                                 const uint8_t* payload, size_t len)
{
	std::lock_guard<std::mutex> lk(m_writeMutex);
	if (!m_cl || m_cl->sock == RFB_INVALID_SOCKET)
		return false;

	if (rfbWriteExact(m_cl, reinterpret_cast<const char*>(header),
	                  static_cast<int>(extmsg::kHeaderSize)) < 0)
		return false;

	if (len > 0 && payload != nullptr) {
		if (rfbWriteExact(m_cl, reinterpret_cast<const char*>(payload),
		                  static_cast<int>(len)) < 0)
			return false;
	}
	return true;
}

bool ClientExtBridge::ReadClientFrame(rfbClientPtr cl)
{
	// First byte (rfbExtMsg = 101) has already been read by LibVNCServer.
	uint8_t header[extmsg::kHeaderSize];
	header[0] = extmsg::kMsgType;
	if (rfbReadExact(cl, reinterpret_cast<char*>(header + 1),
	                 static_cast<int>(extmsg::kHeaderSize - 1)) <= 0)
		return false;

	extmsg::Header h = extmsg::DecodeHeader(header);
	if (!extmsg::HeaderIsAcceptable(h)) {
		Log(0, "extmsg: unacceptable frame header (channel=" + std::to_string(h.channel) +
		       " length=" + std::to_string(h.length) + ")");
		return false;
	}

	std::vector<uint8_t> payload(h.length);
	if (h.length > 0) {
		if (rfbReadExact(cl, reinterpret_cast<char*>(payload.data()),
		                 static_cast<int>(h.length)) <= 0)
			return false;
	}

	return OnFrame(h, payload) == extmsg::ExtChannel::RxResult::Ok;
}

void ClientExtBridge::OnTransportError()
{
	if (m_cl)
		rfbCloseClient(m_cl);
}

void ClientExtBridge::Log(int level, const std::string& msg)
{
	if (level == 0)
		std::fprintf(stderr, "[tachyon-unix ERR] %s\n", msg.c_str());
	else if (level == 1)
		std::fprintf(stderr, "[tachyon-unix] %s\n", msg.c_str());
}

} // namespace tachyon
