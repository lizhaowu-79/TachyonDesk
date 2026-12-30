// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

// tachyon-server-unix: LibVNCServer-based remote desktop & AI Agent server for
// Linux (and future macOS backends).

#include <rfb/rfb.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "ExtBridge.h"
#include "HeadlessBackend.h"
#include "Platform.h"
#include "PosixClipboard.h"
#ifdef TACHYON_HAS_X11
#include "LinuxX11Backend.h"
#endif

using namespace tachyon;

namespace {

std::atomic<bool> g_running{true};

void HandleSignal(int)
{
	g_running.store(false);
}

struct ServerContext {
	ClientExtBridge::Options extOpts;
	IInputInjector* input = nullptr;
	IClipboard* clipboard = nullptr;
	IUiTreeProvider* uiTree = nullptr;
};

void ClientGone(rfbClientPtr cl)
{
	auto* bridge = static_cast<ClientExtBridge*>(cl->clientData);
	if (bridge) {
		cl->clientData = nullptr;
		delete bridge;
	}
}

enum rfbNewClientAction NewClient(rfbClientPtr cl)
{
	auto* ctx = static_cast<ServerContext*>(cl->screen->screenData);
	auto* bridge = new ClientExtBridge(cl, ctx->extOpts, ctx->input, ctx->clipboard, ctx->uiTree);
	cl->clientData = bridge;
	cl->clientGoneHook = ClientGone;
	return RFB_CLIENT_ACCEPT;
}

void OnPointerEvent(int buttonMask, int x, int y, rfbClientPtr cl)
{
	auto* ctx = static_cast<ServerContext*>(cl->screen->screenData);
	if (ctx && ctx->input)
		ctx->input->PointerEvent(buttonMask, x, y);
	rfbDefaultPtrAddEvent(buttonMask, x, y, cl);
}

void OnKeyEvent(rfbBool down, rfbKeySym key, rfbClientPtr cl)
{
	auto* ctx = static_cast<ServerContext*>(cl->screen->screenData);
	if (ctx && ctx->input)
		ctx->input->KeyEvent(down != FALSE, static_cast<uint32_t>(key));
}

void PrintUsage(const char* prog)
{
	std::fprintf(stderr,
		"Usage: %s [options]\n"
		"  --port <n>            RFB TCP port (default: 5900)\n"
		"  --display <name>      X11 display (e.g. :0, :99)\n"
		"  --headless            Force headless dummy framebuffer\n"
		"  --fps <n>             Target capture FPS (default: 20)\n"
		"  --enable-shell        Allow AI Agent remote shell execution (kChAgent)\n"
		"  --agent-token <tok>   Require AgentToken HMAC-SHA256 secondary auth\n"
		"  --disable-files       Disable kChFiles file manager channel\n"
		"  --disable-agent       Disable kChAgent channel\n"
		"  --password <pw>       Set VNC password\n"
		"  --help                Show this help\n",
		prog);
}

} // namespace

int main(int argc, char** argv)
{
	int port = 5900;
	int fps = 20;
	bool forceHeadless = false;
	std::string displayName;
	std::string vncPassword;

	ServerContext ctx;
	ctx.extOpts.enableFiles = true;
	ctx.extOpts.enableAgent = true;
	ctx.extOpts.agentConfig.allowShell = false;

	for (int i = 1; i < argc; ++i) {
		std::string arg = argv[i];
		if (arg == "--help" || arg == "-h") {
			PrintUsage(argv[0]);
			return 0;
		} else if (arg == "--port" && i + 1 < argc) {
			port = std::atoi(argv[++i]);
		} else if (arg == "--display" && i + 1 < argc) {
			displayName = argv[++i];
		} else if (arg == "--headless") {
			forceHeadless = true;
		} else if (arg == "--fps" && i + 1 < argc) {
			fps = std::atoi(argv[++i]);
			if (fps < 1) fps = 1;
			if (fps > 60) fps = 60;
		} else if (arg == "--enable-shell") {
			ctx.extOpts.agentConfig.allowShell = true;
		} else if (arg == "--agent-token" && i + 1 < argc) {
			ctx.extOpts.agentConfig.agentToken = argv[++i];
		} else if (arg == "--disable-files") {
			ctx.extOpts.enableFiles = false;
		} else if (arg == "--disable-agent") {
			ctx.extOpts.enableAgent = false;
		} else if (arg == "--password" && i + 1 < argc) {
			vncPassword = argv[++i];
		} else {
			std::fprintf(stderr, "Unknown option: %s\n", arg.c_str());
			PrintUsage(argv[0]);
			return 1;
		}
	}

	std::signal(SIGINT, HandleSignal);
	std::signal(SIGTERM, HandleSignal);

	std::unique_ptr<IScreenCapture> capture;
	std::unique_ptr<IInputInjector> input;
	std::unique_ptr<IClipboard> clipboard;
	auto posixClip = std::make_unique<PosixClipboard>();
	if (posixClip->IsAvailable())
		clipboard = std::move(posixClip);
	else
		clipboard = std::make_unique<HeadlessClipboard>();
	auto uiTree = std::make_unique<HeadlessUiTree>();

#ifdef TACHYON_HAS_X11
	if (!forceHeadless) {
		auto xcap = std::make_unique<LinuxX11Capture>(displayName);
		if (xcap->Open()) {
			auto xin = std::make_unique<LinuxX11Input>(displayName);
			if (!xin->Open()) {
				std::fprintf(stderr, "[tachyon-unix] XTest unavailable; input injection disabled\n");
			}
			std::fprintf(stderr, "[tachyon-unix] X11 capture active (%dx%d)\n",
			             xcap->Width(), xcap->Height());
			capture = std::move(xcap);
			input = std::move(xin);
		} else {
			std::fprintf(stderr, "[tachyon-unix] X11 display unavailable; falling back to headless\n");
		}
	}
#else
	(void)forceHeadless;
	(void)displayName;
#endif

	if (!capture) {
		capture = std::make_unique<HeadlessCapture>(1280, 720);
		capture->Open();
		input = std::make_unique<HeadlessInput>();
		std::fprintf(stderr, "[tachyon-unix] Headless mode active (%dx%d)\n",
		             capture->Width(), capture->Height());
	}

	ctx.input = input.get();
	ctx.clipboard = clipboard.get();
	ctx.uiTree = uiTree.get();

	ClientExtBridge::RegisterProtocolExtensions();

	const int width = capture->Width();
	const int height = capture->Height();
	rfbScreenInfoPtr screen = rfbGetScreen(&argc, argv, width, height, 8, 3, 4);
	if (!screen) {
		std::fprintf(stderr, "[tachyon-unix ERR] rfbGetScreen failed\n");
		return 1;
	}

	std::vector<uint8_t> frameBuffer(static_cast<size_t>(width) * static_cast<size_t>(height) * 4, 0);
	screen->desktopName = "TachyonDesk Unix";
	screen->frameBuffer = reinterpret_cast<char*>(frameBuffer.data());
	screen->port = port;
	screen->alwaysShared = TRUE;
	screen->screenData = &ctx;
	screen->newClientHook = NewClient;
	screen->ptrAddEvent = OnPointerEvent;
	screen->kbdAddEvent = OnKeyEvent;

	static const char* passwords[2] = {nullptr, nullptr};
	if (!vncPassword.empty()) {
		passwords[0] = vncPassword.c_str();
		screen->authPasswdData = static_cast<void*>(passwords);
		screen->passwordCheck = rfbCheckPasswordByList;
	}

	rfbInitServer(screen);
	std::fprintf(stderr, "[tachyon-unix] Listening on port %d (files=%d agent=%d shell=%d)\n",
	             port,
	             ctx.extOpts.enableFiles ? 1 : 0,
	             ctx.extOpts.enableAgent ? 1 : 0,
	             ctx.extOpts.agentConfig.allowShell ? 1 : 0);

	const auto frameInterval = std::chrono::milliseconds(1000 / fps);
	auto nextCapture = std::chrono::steady_clock::now();
	CaptureFrame capFrame;

	while (g_running.load() && rfbIsActive(screen)) {
		const auto now = std::chrono::steady_clock::now();
		if (now >= nextCapture) {
			nextCapture = now + frameInterval;
			if (screen->clientHead != nullptr && capture->Capture(capFrame)) {
				const size_t bytes = frameBuffer.size();
				if (capFrame.pixels.size() == bytes &&
				    std::memcmp(frameBuffer.data(), capFrame.pixels.data(), bytes) != 0) {
					std::memcpy(frameBuffer.data(), capFrame.pixels.data(), bytes);
					rfbMarkRectAsModified(screen, 0, 0, width, height);
				}
			}
		}
		rfbProcessEvents(screen, 20000); // 20 ms
	}

	rfbShutdownServer(screen, TRUE);
	rfbScreenCleanup(screen);
	capture->Close();
	return 0;
}
