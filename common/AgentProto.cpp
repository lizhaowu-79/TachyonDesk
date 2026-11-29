// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

#include "AgentProto.h"
#include "ExtChannel.h"

#include <cstring>

namespace agentproto {

using extmsg::GetU16;
using extmsg::GetU32;
using extmsg::GetU64;
using extmsg::PutU16;
using extmsg::PutU32;
using extmsg::PutU64;

const char* StatusName(uint32_t status)
{
	switch (status) {
	case kOk:               return "ok";
	case kErrDisabled:      return "capability_disabled";
	case kErrEncryptionReq: return "encryption_required";
	case kErrAuthRequired:  return "auth_required";
	case kErrAuthFailed:    return "auth_failed";
	case kErrBusy:          return "busy";
	case kErrNotFound:      return "not_found";
	case kErrBadRequest:    return "invalid_argument";
	case kErrAccessDenied:  return "access_denied";
	case kErrInternal:      return "internal_error";
	case kErrUnsupported:   return "unsupported";
	default:                return "unknown_error";
	}
}

namespace {

struct Reader {
	const uint8_t* p;
	size_t len;
	size_t pos = 0;
	bool ok = true;

	Reader(const uint8_t* data, size_t n) : p(data), len(n) {}

	bool Need(size_t n)
	{
		if (!ok || len - pos < n)
			ok = false;
		return ok;
	}

	uint8_t U8() { return Need(1) ? p[pos++] : 0; }

	uint16_t U16()
	{
		if (!Need(2))
			return 0;
		const uint16_t v = GetU16(p + pos);
		pos += 2;
		return v;
	}

	uint32_t U32()
	{
		if (!Need(4))
			return 0;
		const uint32_t v = GetU32(p + pos);
		pos += 4;
		return v;
	}

	uint64_t U64()
	{
		if (!Need(8))
			return 0;
		const uint64_t v = GetU64(p + pos);
		pos += 8;
		return v;
	}

	bool Fixed(uint8_t* dst, size_t n)
	{
		if (!Need(n))
			return false;
		std::memcpy(dst, p + pos, n);
		pos += n;
		return true;
	}

	std::string Str16(size_t maxLen)
	{
		const size_t n = U16();
		if (!ok || n > maxLen || !Need(n)) {
			ok = false;
			return {};
		}
		std::string s(reinterpret_cast<const char*>(p + pos), n);
		pos += n;
		return s;
	}

	std::string Str32(size_t maxLen)
	{
		const size_t n = U32();
		if (!ok || n > maxLen || !Need(n)) {
			ok = false;
			return {};
		}
		std::string s(reinterpret_cast<const char*>(p + pos), n);
		pos += n;
		return s;
	}

	std::vector<uint8_t> Bytes32(size_t maxLen)
	{
		const size_t n = U32();
		if (!ok || n > maxLen || !Need(n)) {
			ok = false;
			return {};
		}
		std::vector<uint8_t> out(p + pos, p + pos + n);
		pos += n;
		return out;
	}

	bool Ok() const { return ok; }
};

void PutStr16(std::vector<uint8_t>& v, const std::string& s, size_t maxLen)
{
	const size_t n = s.size() < maxLen ? s.size() : maxLen;
	PutU16(v, static_cast<uint16_t>(n));
	v.insert(v.end(), s.begin(), s.begin() + static_cast<std::ptrdiff_t>(n));
}

void PutStr32(std::vector<uint8_t>& v, const std::string& s, size_t maxLen)
{
	const size_t n = s.size() < maxLen ? s.size() : maxLen;
	PutU32(v, static_cast<uint32_t>(n));
	v.insert(v.end(), s.begin(), s.begin() + static_cast<std::ptrdiff_t>(n));
}

void PutBytes32(std::vector<uint8_t>& v, const std::vector<uint8_t>& b, size_t maxLen)
{
	const size_t n = b.size() < maxLen ? b.size() : maxLen;
	PutU32(v, static_cast<uint32_t>(n));
	v.insert(v.end(), b.begin(), b.begin() + static_cast<std::ptrdiff_t>(n));
}

} // namespace

std::vector<uint8_t> EncodeCaps(const Caps& m)
{
	std::vector<uint8_t> v;
	PutU16(v, m.protoVer);
	PutU32(v, m.capMask);
	v.push_back(m.authRequired ? 1 : 0);
	v.insert(v.end(), m.nonce.begin(), m.nonce.end());
	PutStr16(v, m.hostname, kMaxShortText);
	PutStr16(v, m.osVersion, kMaxShortText);
	PutStr16(v, m.arch, kMaxShortText);
	PutStr16(v, m.desktopUser, kMaxShortText);
	return v;
}

bool DecodeCaps(const uint8_t* p, size_t len, Caps& out)
{
	Reader r(p, len);
	out.protoVer = r.U16();
	out.capMask = r.U32();
	out.authRequired = r.U8() != 0;
	r.Fixed(out.nonce.data(), out.nonce.size());
	out.hostname = r.Str16(kMaxShortText);
	out.osVersion = r.Str16(kMaxShortText);
	out.arch = r.Str16(kMaxShortText);
	out.desktopUser = r.Str16(kMaxShortText);
	return r.Ok();
}

std::vector<uint8_t> EncodeAuthReq(const AuthReq& m)
{
	return std::vector<uint8_t>(m.hmac.begin(), m.hmac.end());
}

bool DecodeAuthReq(const uint8_t* p, size_t len, AuthReq& out)
{
	Reader r(p, len);
	r.Fixed(out.hmac.data(), out.hmac.size());
	return r.Ok();
}

std::vector<uint8_t> EncodeAuthResp(const AuthResp& m)
{
	std::vector<uint8_t> v;
	PutU32(v, m.status);
	PutU32(v, m.effectiveCapMask);
	PutStr16(v, m.message, kMaxShortText);
	return v;
}

bool DecodeAuthResp(const uint8_t* p, size_t len, AuthResp& out)
{
	Reader r(p, len);
	out.status = r.U32();
	out.effectiveCapMask = r.U32();
	out.message = r.Str16(kMaxShortText);
	return r.Ok();
}

std::vector<uint8_t> EncodeShellStart(const ShellStart& m)
{
	std::vector<uint8_t> v;
	PutU32(v, m.reqId);
	v.push_back(m.shellType);
	v.push_back(m.flags);
	PutU32(v, m.maxOutputBytes);
	PutStr16(v, m.cwd, 4096);
	PutStr32(v, m.command, kMaxCommandBytes);
	return v;
}

bool DecodeShellStart(const uint8_t* p, size_t len, ShellStart& out)
{
	Reader r(p, len);
	out.reqId = r.U32();
	out.shellType = r.U8();
	out.flags = r.U8();
	out.maxOutputBytes = r.U32();
	out.cwd = r.Str16(4096);
	out.command = r.Str32(kMaxCommandBytes);
	return r.Ok();
}

std::vector<uint8_t> EncodeShellStarted(const ShellStarted& m)
{
	std::vector<uint8_t> v;
	PutU32(v, m.reqId);
	PutU32(v, m.jobId);
	PutU32(v, m.pid);
	PutU32(v, m.status);
	PutStr16(v, m.message, kMaxShortText);
	return v;
}

bool DecodeShellStarted(const uint8_t* p, size_t len, ShellStarted& out)
{
	Reader r(p, len);
	out.reqId = r.U32();
	out.jobId = r.U32();
	out.pid = r.U32();
	out.status = r.U32();
	out.message = r.Str16(kMaxShortText);
	return r.Ok();
}

std::vector<uint8_t> EncodeShellOutput(const ShellOutput& m)
{
	std::vector<uint8_t> v;
	PutU32(v, m.jobId);
	v.push_back(m.stream);
	PutU32(v, m.seq);
	PutBytes32(v, m.data, kMaxShellChunk);
	return v;
}

bool DecodeShellOutput(const uint8_t* p, size_t len, ShellOutput& out)
{
	Reader r(p, len);
	out.jobId = r.U32();
	out.stream = r.U8();
	out.seq = r.U32();
	out.data = r.Bytes32(kMaxShellChunk);
	return r.Ok();
}

std::vector<uint8_t> EncodeShellInput(const ShellInput& m)
{
	std::vector<uint8_t> v;
	PutU32(v, m.jobId);
	v.push_back(m.eof ? 1 : 0);
	PutBytes32(v, m.data, kMaxShellChunk);
	return v;
}

bool DecodeShellInput(const uint8_t* p, size_t len, ShellInput& out)
{
	Reader r(p, len);
	out.jobId = r.U32();
	out.eof = r.U8() != 0;
	out.data = r.Bytes32(kMaxShellChunk);
	return r.Ok();
}

std::vector<uint8_t> EncodeShellKill(const ShellKill& m)
{
	std::vector<uint8_t> v;
	PutU32(v, m.jobId);
	return v;
}

bool DecodeShellKill(const uint8_t* p, size_t len, ShellKill& out)
{
	Reader r(p, len);
	out.jobId = r.U32();
	return r.Ok();
}

std::vector<uint8_t> EncodeShellExit(const ShellExit& m)
{
	std::vector<uint8_t> v;
	PutU32(v, m.jobId);
	PutU32(v, static_cast<uint32_t>(m.exitCode));
	v.push_back(m.reason);
	v.push_back(m.truncated ? 1 : 0);
	PutU32(v, m.finalStdoutSeq);
	PutU32(v, m.finalStderrSeq);
	return v;
}

bool DecodeShellExit(const uint8_t* p, size_t len, ShellExit& out)
{
	Reader r(p, len);
	out.jobId = r.U32();
	out.exitCode = static_cast<int32_t>(r.U32());
	out.reason = r.U8();
	out.truncated = r.U8() != 0;
	out.finalStdoutSeq = r.U32();
	out.finalStderrSeq = r.U32();
	return r.Ok();
}

std::vector<uint8_t> EncodeTypeUnicode(const TypeUnicode& m)
{
	std::vector<uint8_t> v;
	PutU32(v, m.reqId);
	v.push_back(m.flags);
	PutStr32(v, m.text, kMaxUnicodeBytes);
	return v;
}

bool DecodeTypeUnicode(const uint8_t* p, size_t len, TypeUnicode& out)
{
	Reader r(p, len);
	out.reqId = r.U32();
	out.flags = r.U8();
	out.text = r.Str32(kMaxUnicodeBytes);
	return r.Ok();
}

std::vector<uint8_t> EncodeWindowAction(const WindowAction& m)
{
	std::vector<uint8_t> v;
	PutU32(v, m.reqId);
	PutU64(v, m.hwnd);
	v.push_back(m.action);
	return v;
}

bool DecodeWindowAction(const uint8_t* p, size_t len, WindowAction& out)
{
	Reader r(p, len);
	out.reqId = r.U32();
	out.hwnd = r.U64();
	out.action = r.U8();
	return r.Ok();
}

std::vector<uint8_t> EncodeClipboardGet(const ClipboardGet& m)
{
	std::vector<uint8_t> v;
	PutU32(v, m.reqId);
	PutU32(v, m.maxBytes);
	return v;
}

bool DecodeClipboardGet(const uint8_t* p, size_t len, ClipboardGet& out)
{
	Reader r(p, len);
	out.reqId = r.U32();
	out.maxBytes = r.U32();
	return r.Ok();
}

std::vector<uint8_t> EncodeClipboardData(const ClipboardData& m)
{
	std::vector<uint8_t> v;
	PutU32(v, m.reqId);
	PutU32(v, m.status);
	v.push_back(m.truncated ? 1 : 0);
	PutStr32(v, m.text, kMaxClipboardBytes);
	return v;
}

bool DecodeClipboardData(const uint8_t* p, size_t len, ClipboardData& out)
{
	Reader r(p, len);
	out.reqId = r.U32();
	out.status = r.U32();
	out.truncated = r.U8() != 0;
	out.text = r.Str32(kMaxClipboardBytes);
	return r.Ok();
}

std::vector<uint8_t> EncodeClipboardSet(const ClipboardSet& m)
{
	std::vector<uint8_t> v;
	PutU32(v, m.reqId);
	PutStr32(v, m.text, kMaxClipboardBytes);
	return v;
}

bool DecodeClipboardSet(const uint8_t* p, size_t len, ClipboardSet& out)
{
	Reader r(p, len);
	out.reqId = r.U32();
	out.text = r.Str32(kMaxClipboardBytes);
	return r.Ok();
}

std::vector<uint8_t> EncodeActionReply(const ActionReply& m)
{
	std::vector<uint8_t> v;
	PutU32(v, m.reqId);
	PutU32(v, m.status);
	PutStr16(v, m.message, kMaxShortText);
	return v;
}

bool DecodeActionReply(const uint8_t* p, size_t len, ActionReply& out)
{
	Reader r(p, len);
	out.reqId = r.U32();
	out.status = r.U32();
	out.message = r.Str16(kMaxShortText);
	return r.Ok();
}

std::vector<uint8_t> EncodeUiTreeReq(const UiTreeReq& m)
{
	std::vector<uint8_t> v;
	PutU32(v, m.reqId);
	PutU64(v, m.hwnd);
	PutU16(v, m.maxDepth);
	PutU16(v, m.maxNodes);
	v.push_back(m.flags);
	return v;
}

bool DecodeUiTreeReq(const uint8_t* p, size_t len, UiTreeReq& out)
{
	Reader r(p, len);
	out.reqId = r.U32();
	out.hwnd = r.U64();
	out.maxDepth = r.U16();
	out.maxNodes = r.U16();
	out.flags = r.U8();
	return r.Ok();
}

std::vector<uint8_t> EncodeUiTreeResp(const UiTreeResp& m)
{
	std::vector<uint8_t> v;
	PutU32(v, m.reqId);
	PutU32(v, m.status);
	PutU64(v, m.windowHwnd);
	PutBytes32(v, m.payload, kMaxUiTreeBytes);
	return v;
}

bool DecodeUiTreeResp(const uint8_t* p, size_t len, UiTreeResp& out)
{
	Reader r(p, len);
	out.reqId = r.U32();
	out.status = r.U32();
	out.windowHwnd = r.U64();
	out.payload = r.Bytes32(kMaxUiTreeBytes);
	return r.Ok();
}

} // namespace agentproto
