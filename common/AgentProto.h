// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

// Wire format of the AI Agent extension channel (extension channel 6).
// See docs/agent-design.md section 2. Platform independent; unit tested in
// tests/agent_proto.
//
// Priorities:
//   - kShellOutput and kUiTreeResp use kPrioBulk so large outputs never stall
//     control commands, audio, or screen updates.
//   - All other messages use kPrioControl.
//   - kShellExit carries finalStdoutSeq and finalStderrSeq (total chunks sent
//     per stream) so the client can wait for any in-flight kPrioBulk chunks
//     before completing a synchronous exec call.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace agentproto {

constexpr uint16_t kProtoVersion = 1;
constexpr size_t   kNonceBytes   = 32;
constexpr size_t   kHmacBytes    = 32;

// Limits.
constexpr size_t   kMaxShortText      = 1024;
constexpr size_t   kMaxCommandBytes   = 256 * 1024;
constexpr size_t   kMaxClipboardBytes = 4 * 1024 * 1024;
constexpr size_t   kMaxUnicodeBytes   = 64 * 1024;
constexpr size_t   kMaxShellChunk     = 256 * 1024;
constexpr size_t   kMaxUiTreeBytes    = 8 * 1024 * 1024;

enum Subtype : uint8_t {
	// Capabilities and optional secondary authentication (AgentToken).
	kCaps         = 1,  // S -> C (Control)
	kAuthReq      = 2,  // C -> S (Control)
	kAuthResp     = 3,  // S -> C (Control)

	// Streaming remote shell (unified for sync exec and async jobs).
	kShellStart   = 10, // C -> S (Control)
	kShellStarted = 11, // S -> C (Control)
	kShellOutput  = 12, // S -> C (Bulk)
	kShellInput   = 13, // C -> S (Control)
	kShellKill    = 14, // C -> S (Control)
	kShellExit    = 15, // S -> C (Control)

	// Native input, window actions, and remote text clipboard.
	kTypeUnicode  = 20, // C -> S (Control)
	kWindowAction = 21, // C -> S (Control)
	kClipboardGet = 22, // C -> S (Control)
	kClipboardData= 23, // S -> C (Control)
	kClipboardSet = 24, // C -> S (Control)

	// Generic action reply (for kTypeUnicode / kWindowAction / kClipboardSet).
	kActionReply  = 30, // S -> C (Control)

	// Reserved for Phase 8c (Windows UI Automation tree).
	kUiTreeReq    = 40, // C -> S (Control)
	kUiTreeResp   = 41, // S -> C (Bulk)
};

enum CapBits : uint32_t {
	kCapShell        = 1u << 0,
	kCapUnicodeInput = 1u << 1,
	kCapWindowAction = 1u << 2,
	kCapClipboard    = 1u << 3,
	kCapUiTree       = 1u << 4,
};

enum Status : uint32_t {
	kOk                 = 0,
	kErrDisabled        = 1,
	kErrEncryptionReq   = 2,
	kErrAuthRequired    = 3,
	kErrAuthFailed      = 4,
	kErrBusy            = 5,
	kErrNotFound        = 6,
	kErrBadRequest      = 7,
	kErrAccessDenied    = 8,
	kErrInternal        = 9,
	kErrUnsupported     = 10,
};

const char* StatusName(uint32_t status);

enum ShellType : uint8_t {
	kShellPowerShell = 0, // Windows PowerShell (powershell.exe)
	kShellPwsh       = 1, // PowerShell 7+ (pwsh.exe)
	kShellCmd        = 2, // cmd.exe
	kShellRaw        = 3, // raw command line
};

enum ShellFlags : uint8_t {
	kShellMergeStderr = 0x01,
};

enum ShellStream : uint8_t {
	kStreamStdout = 1,
	kStreamStderr = 2,
};

enum ShellExitReason : uint8_t {
	kExitNormal     = 0,
	kExitKilled     = 1,
	kExitTimeout    = 2,
	kExitError      = 3,
	kExitDisconnect = 4,
};

enum TypeUnicodeFlags : uint8_t {
	kTypePressEnter = 0x01,
};

enum WindowActionOp : uint8_t {
	kWinFocus    = 1,
	kWinRestore  = 2,
	kWinMinimize = 3,
	kWinMaximize = 4,
	kWinClose    = 5,
};

struct Caps {
	uint16_t protoVer = kProtoVersion;
	uint32_t capMask = 0;
	bool authRequired = false;
	std::array<uint8_t, kNonceBytes> nonce{};
	std::string hostname;
	std::string osVersion;
	std::string arch;
	std::string desktopUser;
};

struct AuthReq {
	std::array<uint8_t, kHmacBytes> hmac{};
};

struct AuthResp {
	uint32_t status = kOk;
	uint32_t effectiveCapMask = 0;
	std::string message;
};

struct ShellStart {
	uint32_t reqId = 0;
	uint8_t shellType = kShellPowerShell;
	uint8_t flags = 0;
	uint32_t maxOutputBytes = 0;
	std::string cwd;
	std::string command;
};

struct ShellStarted {
	uint32_t reqId = 0;
	uint32_t jobId = 0;
	uint32_t pid = 0;
	uint32_t status = kOk;
	std::string message;
};

struct ShellOutput {
	uint32_t jobId = 0;
	uint8_t stream = kStreamStdout;
	uint32_t seq = 0;
	std::vector<uint8_t> data;
};

struct ShellInput {
	uint32_t jobId = 0;
	bool eof = false;
	std::vector<uint8_t> data;
};

struct ShellKill {
	uint32_t jobId = 0;
};

struct ShellExit {
	uint32_t jobId = 0;
	int32_t exitCode = 0;
	uint8_t reason = kExitNormal;
	bool truncated = false;
	uint32_t finalStdoutSeq = 0; // total stdout chunks sent
	uint32_t finalStderrSeq = 0; // total stderr chunks sent
};

struct TypeUnicode {
	uint32_t reqId = 0;
	uint8_t flags = 0;
	std::string text;
};

struct WindowAction {
	uint32_t reqId = 0;
	uint64_t hwnd = 0;
	uint8_t action = kWinFocus;
};

struct ClipboardGet {
	uint32_t reqId = 0;
	uint32_t maxBytes = 0;
};

struct ClipboardData {
	uint32_t reqId = 0;
	uint32_t status = kOk;
	bool truncated = false;
	std::string text;
};

struct ClipboardSet {
	uint32_t reqId = 0;
	std::string text;
};

struct ActionReply {
	uint32_t reqId = 0;
	uint32_t status = kOk;
	std::string message;
};

struct UiTreeReq {
	uint32_t reqId = 0;
	uint64_t hwnd = 0;
	uint16_t maxDepth = 8;
	uint16_t maxNodes = 500;
	uint8_t flags = 0;
};

struct UiTreeResp {
	uint32_t reqId = 0;
	uint32_t status = kOk;
	uint64_t windowHwnd = 0;
	std::vector<uint8_t> payload;
};

// Encoding / decoding helpers (all return false on malformed/truncated input).
std::vector<uint8_t> EncodeCaps(const Caps& m);
bool DecodeCaps(const uint8_t* p, size_t len, Caps& out);

std::vector<uint8_t> EncodeAuthReq(const AuthReq& m);
bool DecodeAuthReq(const uint8_t* p, size_t len, AuthReq& out);

std::vector<uint8_t> EncodeAuthResp(const AuthResp& m);
bool DecodeAuthResp(const uint8_t* p, size_t len, AuthResp& out);

std::vector<uint8_t> EncodeShellStart(const ShellStart& m);
bool DecodeShellStart(const uint8_t* p, size_t len, ShellStart& out);

std::vector<uint8_t> EncodeShellStarted(const ShellStarted& m);
bool DecodeShellStarted(const uint8_t* p, size_t len, ShellStarted& out);

std::vector<uint8_t> EncodeShellOutput(const ShellOutput& m);
bool DecodeShellOutput(const uint8_t* p, size_t len, ShellOutput& out);

std::vector<uint8_t> EncodeShellInput(const ShellInput& m);
bool DecodeShellInput(const uint8_t* p, size_t len, ShellInput& out);

std::vector<uint8_t> EncodeShellKill(const ShellKill& m);
bool DecodeShellKill(const uint8_t* p, size_t len, ShellKill& out);

std::vector<uint8_t> EncodeShellExit(const ShellExit& m);
bool DecodeShellExit(const uint8_t* p, size_t len, ShellExit& out);

std::vector<uint8_t> EncodeTypeUnicode(const TypeUnicode& m);
bool DecodeTypeUnicode(const uint8_t* p, size_t len, TypeUnicode& out);

std::vector<uint8_t> EncodeWindowAction(const WindowAction& m);
bool DecodeWindowAction(const uint8_t* p, size_t len, WindowAction& out);

std::vector<uint8_t> EncodeClipboardGet(const ClipboardGet& m);
bool DecodeClipboardGet(const uint8_t* p, size_t len, ClipboardGet& out);

std::vector<uint8_t> EncodeClipboardData(const ClipboardData& m);
bool DecodeClipboardData(const uint8_t* p, size_t len, ClipboardData& out);

std::vector<uint8_t> EncodeClipboardSet(const ClipboardSet& m);
bool DecodeClipboardSet(const uint8_t* p, size_t len, ClipboardSet& out);

std::vector<uint8_t> EncodeActionReply(const ActionReply& m);
bool DecodeActionReply(const uint8_t* p, size_t len, ActionReply& out);

std::vector<uint8_t> EncodeUiTreeReq(const UiTreeReq& m);
bool DecodeUiTreeReq(const uint8_t* p, size_t len, UiTreeReq& out);

std::vector<uint8_t> EncodeUiTreeResp(const UiTreeResp& m);
bool DecodeUiTreeResp(const uint8_t* p, size_t len, UiTreeResp& out);

} // namespace agentproto
