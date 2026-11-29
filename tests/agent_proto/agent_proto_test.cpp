// Unit tests for common/AgentProto.

#include "../../common/AgentProto.h"
#include "../../common/ExtChannel.h"

#include <cassert>
#include <cstdio>

using namespace agentproto;

template <typename T, typename DecodeFn>
static void AssertTruncationsFail(const std::vector<uint8_t>& buf, DecodeFn decode)
{
	for (size_t n = 0; n < buf.size(); ++n) {
		T tmp{};
		assert(!decode(buf.data(), n, tmp));
	}
}

static void TestCapsAndAuth()
{
	Caps c;
	c.capMask = kCapShell | kCapUnicodeInput | kCapClipboard;
	c.authRequired = true;
	for (size_t i = 0; i < c.nonce.size(); ++i)
		c.nonce[i] = static_cast<uint8_t>(i * 7 + 3);
	c.hostname = "WORKSTATION-01";
	c.osVersion = "Windows 11 24H2";
	c.arch = "x64";
	c.desktopUser = "alice";

	auto buf = EncodeCaps(c);
	Caps out;
	assert(DecodeCaps(buf.data(), buf.size(), out));
	assert(out.protoVer == kProtoVersion);
	assert(out.capMask == c.capMask);
	assert(out.authRequired == true);
	assert(out.nonce == c.nonce);
	assert(out.hostname == c.hostname);
	assert(out.osVersion == c.osVersion);
	assert(out.arch == c.arch);
	assert(out.desktopUser == c.desktopUser);
	AssertTruncationsFail<Caps>(buf, DecodeCaps);

	AuthReq ar;
	ar.hmac.fill(0xAB);
	auto abuf = EncodeAuthReq(ar);
	AuthReq aout;
	assert(DecodeAuthReq(abuf.data(), abuf.size(), aout));
	assert(aout.hmac == ar.hmac);
	AssertTruncationsFail<AuthReq>(abuf, DecodeAuthReq);

	AuthResp resp{ kOk, kCapShell | kCapClipboard, "authenticated" };
	auto rbuf = EncodeAuthResp(resp);
	AuthResp rout;
	assert(DecodeAuthResp(rbuf.data(), rbuf.size(), rout));
	assert(rout.status == kOk);
	assert(rout.effectiveCapMask == resp.effectiveCapMask);
	assert(rout.message == "authenticated");
	AssertTruncationsFail<AuthResp>(rbuf, DecodeAuthResp);
}

static void TestShellMessages()
{
	ShellStart ss;
	ss.reqId = 42;
	ss.shellType = kShellPwsh;
	ss.flags = kShellMergeStderr;
	ss.maxOutputBytes = 1024 * 1024;
	ss.cwd = "D:\\Work\\项目";
	ss.command = "Get-ChildItem | Select-Object Name";
	auto b1 = EncodeShellStart(ss);
	ShellStart ssOut;
	assert(DecodeShellStart(b1.data(), b1.size(), ssOut));
	assert(ssOut.reqId == 42 && ssOut.shellType == kShellPwsh && ssOut.flags == kShellMergeStderr);
	assert(ssOut.maxOutputBytes == 1024 * 1024);
	assert(ssOut.cwd == ss.cwd && ssOut.command == ss.command);
	AssertTruncationsFail<ShellStart>(b1, DecodeShellStart);

	ShellStarted st{ 42, 7, 9876, kOk, "" };
	auto b2 = EncodeShellStarted(st);
	ShellStarted stOut;
	assert(DecodeShellStarted(b2.data(), b2.size(), stOut));
	assert(stOut.reqId == 42 && stOut.jobId == 7 && stOut.pid == 9876 && stOut.status == kOk);
	AssertTruncationsFail<ShellStarted>(b2, DecodeShellStarted);

	ShellOutput so;
	so.jobId = 7;
	so.stream = kStreamStderr;
	so.seq = 3;
	so.data = { 'e', 'r', 'r', '\n' };
	auto b3 = EncodeShellOutput(so);
	ShellOutput soOut;
	assert(DecodeShellOutput(b3.data(), b3.size(), soOut));
	assert(soOut.jobId == 7 && soOut.stream == kStreamStderr && soOut.seq == 3 && soOut.data == so.data);
	AssertTruncationsFail<ShellOutput>(b3, DecodeShellOutput);

	ShellInput si{ 7, true, { 'y', '\n' } };
	auto b4 = EncodeShellInput(si);
	ShellInput siOut;
	assert(DecodeShellInput(b4.data(), b4.size(), siOut));
	assert(siOut.jobId == 7 && siOut.eof == true && siOut.data == si.data);
	AssertTruncationsFail<ShellInput>(b4, DecodeShellInput);

	ShellKill sk{ 7 };
	auto b5 = EncodeShellKill(sk);
	ShellKill skOut;
	assert(DecodeShellKill(b5.data(), b5.size(), skOut));
	assert(skOut.jobId == 7);
	AssertTruncationsFail<ShellKill>(b5, DecodeShellKill);

	ShellExit se{ 7, -1073741510, kExitKilled, true, 12, 3 };
	auto b6 = EncodeShellExit(se);
	ShellExit seOut;
	assert(DecodeShellExit(b6.data(), b6.size(), seOut));
	assert(seOut.jobId == 7 && seOut.exitCode == -1073741510 && seOut.reason == kExitKilled);
	assert(seOut.truncated == true && seOut.finalStdoutSeq == 12 && seOut.finalStderrSeq == 3);
	AssertTruncationsFail<ShellExit>(b6, DecodeShellExit);
}

static void TestGuiAndClipboardMessages()
{
	TypeUnicode tu{ 100, kTypePressEnter, "你好 TachyonDesk \xF0\x9F\x9A\x80" };
	auto b1 = EncodeTypeUnicode(tu);
	TypeUnicode tuOut;
	assert(DecodeTypeUnicode(b1.data(), b1.size(), tuOut));
	assert(tuOut.reqId == 100 && tuOut.flags == kTypePressEnter && tuOut.text == tu.text);
	AssertTruncationsFail<TypeUnicode>(b1, DecodeTypeUnicode);

	WindowAction wa{ 101, 0x0000000012345678ULL, kWinMaximize };
	auto b2 = EncodeWindowAction(wa);
	WindowAction waOut;
	assert(DecodeWindowAction(b2.data(), b2.size(), waOut));
	assert(waOut.reqId == 101 && waOut.hwnd == wa.hwnd && waOut.action == kWinMaximize);
	AssertTruncationsFail<WindowAction>(b2, DecodeWindowAction);

	ClipboardGet cg{ 102, 65536 };
	auto b3 = EncodeClipboardGet(cg);
	ClipboardGet cgOut;
	assert(DecodeClipboardGet(b3.data(), b3.size(), cgOut));
	assert(cgOut.reqId == 102 && cgOut.maxBytes == 65536);
	AssertTruncationsFail<ClipboardGet>(b3, DecodeClipboardGet);

	ClipboardData cd{ 102, kOk, true, "copied text" };
	auto b4 = EncodeClipboardData(cd);
	ClipboardData cdOut;
	assert(DecodeClipboardData(b4.data(), b4.size(), cdOut));
	assert(cdOut.reqId == 102 && cdOut.status == kOk && cdOut.truncated && cdOut.text == "copied text");
	AssertTruncationsFail<ClipboardData>(b4, DecodeClipboardData);

	ClipboardSet cs{ 103, "new text" };
	auto b5 = EncodeClipboardSet(cs);
	ClipboardSet csOut;
	assert(DecodeClipboardSet(b5.data(), b5.size(), csOut));
	assert(csOut.reqId == 103 && csOut.text == "new text");
	AssertTruncationsFail<ClipboardSet>(b5, DecodeClipboardSet);

	ActionReply ar{ 103, kErrAccessDenied, "read-only" };
	auto b6 = EncodeActionReply(ar);
	ActionReply arOut;
	assert(DecodeActionReply(b6.data(), b6.size(), arOut));
	assert(arOut.reqId == 103 && arOut.status == kErrAccessDenied && arOut.message == "read-only");
	AssertTruncationsFail<ActionReply>(b6, DecodeActionReply);

	UiTreeReq ur{ 104, 0x9999ULL, 6, 300, 1 };
	auto b7 = EncodeUiTreeReq(ur);
	UiTreeReq urOut;
	assert(DecodeUiTreeReq(b7.data(), b7.size(), urOut));
	assert(urOut.reqId == 104 && urOut.hwnd == 0x9999ULL && urOut.maxDepth == 6 && urOut.maxNodes == 300 && urOut.flags == 1);
	AssertTruncationsFail<UiTreeReq>(b7, DecodeUiTreeReq);

	UiTreeResp up{ 104, kOk, 0x9999ULL, { '{', '}' } };
	auto b8 = EncodeUiTreeResp(up);
	UiTreeResp upOut;
	assert(DecodeUiTreeResp(b8.data(), b8.size(), upOut));
	assert(upOut.reqId == 104 && upOut.status == kOk && upOut.windowHwnd == 0x9999ULL && upOut.payload == up.payload);
	AssertTruncationsFail<UiTreeResp>(b8, DecodeUiTreeResp);
}

int main()
{
	assert(extmsg::kChAgent == 6);
	TestCapsAndAuth();
	TestShellMessages();
	TestGuiAndClipboardMessages();
	std::printf("agent_proto_test: all passed\n");
	return 0;
}
