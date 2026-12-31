// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

#include "PosixAgentServer.h"

#include <sodium.h>

#include <cstdlib>
#include <pwd.h>
#include <sys/utsname.h>
#include <unistd.h>

namespace tachyon {

namespace {

std::string GetHostNameString()
{
	char buf[256] = {};
	if (::gethostname(buf, sizeof(buf) - 1) == 0 && buf[0] != '\0')
		return buf;
	return "unknown";
}

std::string GetOsVersionString()
{
	struct utsname u{};
	if (::uname(&u) == 0)
		return std::string(u.sysname) + " " + u.release;
#if defined(__APPLE__)
	return "macOS";
#else
	return "Linux";
#endif
}

std::string GetArchString()
{
	struct utsname u{};
	if (::uname(&u) == 0)
		return u.machine;
	return "unknown";
}

std::string GetCurrentUserString()
{
	if (struct passwd* pw = ::getpwuid(::geteuid()))
		return pw->pw_name ? pw->pw_name : "";
	const char* u = std::getenv("USER");
	return u ? u : "";
}

} // namespace

std::array<uint8_t, agentproto::kHmacBytes> PosixAgentServer::ComputeAuthHmac(
	const std::string& token,
	const std::array<uint8_t, agentproto::kNonceBytes>& nonce)
{
	if (sodium_init() < 0)
		return {};
	std::array<uint8_t, agentproto::kHmacBytes> out{};
	crypto_auth_hmacsha256_state st;
	crypto_auth_hmacsha256_init(
		&st,
		reinterpret_cast<const unsigned char*>(token.data()),
		token.size());
	crypto_auth_hmacsha256_update(&st, nonce.data(), nonce.size());
	crypto_auth_hmacsha256_final(&st, out.data());
	return out;
}

PosixAgentServer::PosixAgentServer(Config cfg, Callbacks cb,
                                   IInputInjector* input,
                                   IClipboard* clipboard,
                                   IUiTreeProvider* uiTree)
	: m_cfg(std::move(cfg))
	, m_cb(std::move(cb))
	, m_input(input)
	, m_clipboard(clipboard)
	, m_uiTree(uiTree)
{
	if (sodium_init() < 0 && m_cb.log)
		m_cb.log(0, "agent: sodium_init failed");
	randombytes_buf(m_nonce.data(), m_nonce.size());
	if (m_cfg.agentToken.empty())
		m_authenticated.store(true);

	PosixShellManager::Callbacks scb;
	scb.onOutput = [this](const agentproto::ShellOutput& out) {
		if (m_cb.send)
			m_cb.send(extmsg::kPrioBulk, agentproto::kShellOutput,
			          agentproto::EncodeShellOutput(out));
	};
	scb.onExit = [this](const agentproto::ShellExit& ex) {
		if (m_cb.send)
			m_cb.send(extmsg::kPrioControl, agentproto::kShellExit,
			          agentproto::EncodeShellExit(ex));
	};
	scb.log = m_cb.log;
	m_shells = std::make_unique<PosixShellManager>(std::move(scb));
}

PosixAgentServer::~PosixAgentServer()
{
	Shutdown();
}

uint32_t PosixAgentServer::ComputeEffectiveCaps() const
{
	uint32_t caps = 0;
	if (m_cfg.allowShell && (!m_cfg.requireEncryption || m_cfg.connectionEncrypted))
		caps |= agentproto::kCapShell;
	if (m_cfg.allowUnicodeInput && m_input && m_input->IsAvailable())
		caps |= agentproto::kCapUnicodeInput;
	if (m_cfg.allowWindowAction && m_input && m_input->IsAvailable())
		caps |= agentproto::kCapWindowAction;
	if (m_cfg.allowClipboard && m_clipboard && m_clipboard->IsAvailable())
		caps |= agentproto::kCapClipboard;
	if (m_cfg.allowUiTree && m_uiTree && m_uiTree->IsAvailable())
		caps |= agentproto::kCapUiTree;
	return caps;
}

void PosixAgentServer::OnConnected()
{
	agentproto::Caps c;
	c.protoVer = agentproto::kProtoVersion;
	c.capMask = ComputeEffectiveCaps();
	c.authRequired = !m_cfg.agentToken.empty();
	c.nonce = m_nonce;
	c.hostname = GetHostNameString();
	c.osVersion = GetOsVersionString();
	c.arch = GetArchString();
	c.desktopUser = GetCurrentUserString();

	if (m_cb.send)
		m_cb.send(extmsg::kPrioControl, agentproto::kCaps, agentproto::EncodeCaps(c));
}

void PosixAgentServer::Shutdown()
{
	if (m_shuttingDown.exchange(true))
		return;
	if (m_shells && m_cfg.killShellsOnDisconnect)
		m_shells->KillAll(agentproto::kExitDisconnect);
}

void PosixAgentServer::SendActionReply(uint32_t reqId, uint32_t status, const std::string& message)
{
	agentproto::ActionReply rep;
	rep.reqId = reqId;
	rep.status = status;
	rep.message = message;
	if (m_cb.send)
		m_cb.send(extmsg::kPrioControl, agentproto::kActionReply, agentproto::EncodeActionReply(rep));
}

bool PosixAgentServer::EnsureAuthorized(uint32_t reqId, uint8_t replySubtype, uint32_t requiredCap)
{
	uint32_t status = agentproto::kOk;
	std::string msg;

	if (!m_authenticated.load()) {
		status = agentproto::kErrAuthRequired;
		msg = "AgentToken authentication required";
	} else if ((ComputeEffectiveCaps() & requiredCap) == 0) {
		status = (requiredCap == agentproto::kCapShell && m_cfg.requireEncryption && !m_cfg.connectionEncrypted)
			? agentproto::kErrEncryptionReq
			: agentproto::kErrDisabled;
		msg = agentproto::StatusName(status);
	}

	if (status == agentproto::kOk)
		return true;

	if (replySubtype == agentproto::kShellStarted) {
		agentproto::ShellStarted r;
		r.reqId = reqId;
		r.status = status;
		r.message = msg;
		if (m_cb.send)
			m_cb.send(extmsg::kPrioControl, agentproto::kShellStarted, agentproto::EncodeShellStarted(r));
	} else if (replySubtype == agentproto::kClipboardData) {
		agentproto::ClipboardData r;
		r.reqId = reqId;
		r.status = status;
		if (m_cb.send)
			m_cb.send(extmsg::kPrioControl, agentproto::kClipboardData, agentproto::EncodeClipboardData(r));
	} else if (replySubtype == agentproto::kUiTreeResp) {
		agentproto::UiTreeResp r;
		r.reqId = reqId;
		r.status = status;
		if (m_cb.send)
			m_cb.send(extmsg::kPrioBulk, agentproto::kUiTreeResp, agentproto::EncodeUiTreeResp(r));
	} else {
		SendActionReply(reqId, status, msg);
	}
	return false;
}

void PosixAgentServer::OnMessage(uint8_t subtype, std::vector<uint8_t>& payload)
{
	const uint8_t* p = payload.data();
	const size_t n = payload.size();

	switch (subtype) {
	case agentproto::kAuthReq:      HandleAuthReq(p, n); break;
	case agentproto::kShellStart:   HandleShellStart(p, n); break;
	case agentproto::kShellInput:   HandleShellInput(p, n); break;
	case agentproto::kShellKill:    HandleShellKill(p, n); break;
	case agentproto::kTypeUnicode:  HandleTypeUnicode(p, n); break;
	case agentproto::kWindowAction: HandleWindowAction(p, n); break;
	case agentproto::kClipboardGet: HandleClipboardGet(p, n); break;
	case agentproto::kClipboardSet: HandleClipboardSet(p, n); break;
	case agentproto::kUiTreeReq:    HandleUiTreeReq(p, n); break;
	default:
		break;
	}
}

void PosixAgentServer::HandleAuthReq(const uint8_t* p, size_t n)
{
	agentproto::AuthReq req;
	if (!agentproto::DecodeAuthReq(p, n, req))
		return;

	agentproto::AuthResp resp;
	if (m_cfg.agentToken.empty()) {
		m_authenticated.store(true);
		resp.status = agentproto::kOk;
		resp.effectiveCapMask = ComputeEffectiveCaps();
	} else {
		const auto expected = ComputeAuthHmac(m_cfg.agentToken, m_nonce);
		if (sodium_memcmp(expected.data(), req.hmac.data(), agentproto::kHmacBytes) == 0) {
			m_authenticated.store(true);
			resp.status = agentproto::kOk;
			resp.effectiveCapMask = ComputeEffectiveCaps();
		} else {
			resp.status = agentproto::kErrAuthFailed;
			resp.message = "invalid AgentToken HMAC";
		}
	}

	if (m_cb.send)
		m_cb.send(extmsg::kPrioControl, agentproto::kAuthResp, agentproto::EncodeAuthResp(resp));
}

void PosixAgentServer::HandleShellStart(const uint8_t* p, size_t n)
{
	agentproto::ShellStart req;
	if (!agentproto::DecodeShellStart(p, n, req))
		return;
	if (!EnsureAuthorized(req.reqId, agentproto::kShellStarted, agentproto::kCapShell))
		return;
	agentproto::ShellStarted rep = m_shells->Start(req);
	if (m_cb.send)
		m_cb.send(extmsg::kPrioControl, agentproto::kShellStarted, agentproto::EncodeShellStarted(rep));
}

void PosixAgentServer::HandleShellInput(const uint8_t* p, size_t n)
{
	if (!m_authenticated.load())
		return;
	agentproto::ShellInput req;
	if (!agentproto::DecodeShellInput(p, n, req))
		return;
	(void)m_shells->SendInput(req);
}

void PosixAgentServer::HandleShellKill(const uint8_t* p, size_t n)
{
	if (!m_authenticated.load())
		return;
	agentproto::ShellKill req;
	if (!agentproto::DecodeShellKill(p, n, req))
		return;
	(void)m_shells->Kill(req.jobId);
}

void PosixAgentServer::HandleTypeUnicode(const uint8_t* p, size_t n)
{
	agentproto::TypeUnicode req;
	if (!agentproto::DecodeTypeUnicode(p, n, req))
		return;
	if (!EnsureAuthorized(req.reqId, agentproto::kActionReply, agentproto::kCapUnicodeInput))
		return;
	std::string err;
	const bool ok = m_input && m_input->TypeUnicode(
		req.text, (req.flags & agentproto::kTypePressEnter) != 0, err);
	SendActionReply(req.reqId, ok ? agentproto::kOk : agentproto::kErrInternal, err);
}

void PosixAgentServer::HandleWindowAction(const uint8_t* p, size_t n)
{
	agentproto::WindowAction req;
	if (!agentproto::DecodeWindowAction(p, n, req))
		return;
	if (!EnsureAuthorized(req.reqId, agentproto::kActionReply, agentproto::kCapWindowAction))
		return;
	std::string err;
	const bool ok = m_input && m_input->WindowAction(req.hwnd, req.action, err);
	SendActionReply(req.reqId, ok ? agentproto::kOk : agentproto::kErrUnsupported, err);
}

void PosixAgentServer::HandleClipboardGet(const uint8_t* p, size_t n)
{
	agentproto::ClipboardGet req;
	if (!agentproto::DecodeClipboardGet(p, n, req))
		return;
	if (!EnsureAuthorized(req.reqId, agentproto::kClipboardData, agentproto::kCapClipboard))
		return;
	agentproto::ClipboardData rep;
	rep.reqId = req.reqId;
	std::string err;
	if (m_clipboard && m_clipboard->GetText(rep.text, req.maxBytes, rep.truncated, err)) {
		rep.status = agentproto::kOk;
	} else {
		rep.status = agentproto::kErrInternal;
	}
	if (m_cb.send)
		m_cb.send(extmsg::kPrioControl, agentproto::kClipboardData, agentproto::EncodeClipboardData(rep));
}

void PosixAgentServer::HandleClipboardSet(const uint8_t* p, size_t n)
{
	agentproto::ClipboardSet req;
	if (!agentproto::DecodeClipboardSet(p, n, req))
		return;
	if (!EnsureAuthorized(req.reqId, agentproto::kActionReply, agentproto::kCapClipboard))
		return;
	std::string err;
	const bool ok = m_clipboard && m_clipboard->SetText(req.text, err);
	SendActionReply(req.reqId, ok ? agentproto::kOk : agentproto::kErrInternal, err);
}

void PosixAgentServer::HandleUiTreeReq(const uint8_t* p, size_t n)
{
	agentproto::UiTreeReq req;
	if (!agentproto::DecodeUiTreeReq(p, n, req))
		return;
	if (!EnsureAuthorized(req.reqId, agentproto::kUiTreeResp, agentproto::kCapUiTree))
		return;
	agentproto::UiTreeResp rep;
	rep.reqId = req.reqId;
	std::string err;
	if (m_uiTree && m_uiTree->GetUiTree(req.hwnd, req.maxDepth, req.maxNodes, req.flags,
	                                    rep.windowHwnd, rep.payload, err)) {
		rep.status = agentproto::kOk;
	} else {
		rep.status = agentproto::kErrUnsupported;
	}
	if (m_cb.send)
		m_cb.send(extmsg::kPrioBulk, agentproto::kUiTreeResp, agentproto::EncodeUiTreeResp(rep));
}

} // namespace tachyon
