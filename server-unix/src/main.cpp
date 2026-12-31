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
#ifdef TACHYON_HAS_OPENSSL
#include "OpenSslTls.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#ifdef TACHYON_HAS_X11
#include "LinuxX11Backend.h"
#endif
#ifdef TACHYON_HAS_ATSPI
#include "LinuxAtSpiUiTree.h"
#endif
#ifdef TACHYON_HAS_WAYLAND
#include "WaylandPortalBackend.h"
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
		"  --wayland             Prefer Wayland PipeWire/Portal backend\n"
		"  --headless            Force headless dummy framebuffer\n"
		"  --fps <n>             Target capture FPS (default: 20)\n"
		"  --enable-shell        Allow AI Agent remote shell execution (kChAgent)\n"
		"  --agent-token <tok>   Require AgentToken HMAC-SHA256 secondary auth\n"
		"  --tls                 Enable VeNCrypt 0.2 TLS wrapper (OpenSSL)\n"
		"  --tls-cert <path>     PEM certificate path (auto-generated if omitted)\n"
		"  --tls-key <path>      PEM private key path (auto-generated if omitted)\n"
		"  --require-tls         Require TLS for kChAgent shell execution\n"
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
	bool preferWayland = false;
	bool enableTls = false;
	std::string tlsCertPath;
	std::string tlsKeyPath;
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
		} else if (arg == "--wayland") {
			preferWayland = true;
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
		} else if (arg == "--tls") {
			enableTls = true;
		} else if (arg == "--tls-cert" && i + 1 < argc) {
			tlsCertPath = argv[++i];
		} else if (arg == "--tls-key" && i + 1 < argc) {
			tlsKeyPath = argv[++i];
		} else if (arg == "--require-tls") {
			ctx.extOpts.agentConfig.requireEncryption = true;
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
	std::signal(SIGPIPE, SIG_IGN);

	std::unique_ptr<IScreenCapture> capture;
	std::unique_ptr<IInputInjector> input;
	std::unique_ptr<IClipboard> clipboard;
	auto posixClip = std::make_unique<PosixClipboard>();
	if (posixClip->IsAvailable())
		clipboard = std::move(posixClip);
	else
		clipboard = std::make_unique<HeadlessClipboard>();
	std::unique_ptr<IUiTreeProvider> uiTree;
#ifdef TACHYON_HAS_ATSPI
	auto atspi = std::make_unique<LinuxAtSpiUiTree>();
	if (atspi->IsAvailable()) {
		ctx.extOpts.agentConfig.allowUiTree = true;
		std::fprintf(stderr, "[tachyon-unix] AT-SPI2 UI tree provider enabled\n");
		uiTree = std::move(atspi);
	} else {
		std::fprintf(stderr, "[tachyon-unix] AT-SPI2 bus unavailable; UI tree disabled\n");
		uiTree = std::make_unique<HeadlessUiTree>();
	}
#else
	uiTree = std::make_unique<HeadlessUiTree>();
#endif

#ifdef TACHYON_HAS_WAYLAND
	if (!forceHeadless && !capture) {
		const char* wlDisp = std::getenv("WAYLAND_DISPLAY");
		const char* xDisp = std::getenv("DISPLAY");
		const bool autoWayland = (wlDisp && wlDisp[0] != '\0') &&
		                         displayName.empty() && (!xDisp || xDisp[0] == '\0');
		if (preferWayland || autoWayland) {
			auto wlSession = std::make_shared<WaylandPortalSession>();
			std::string werr;
			if (wlSession->Open(werr)) {
				capture = std::make_unique<WaylandPortalCapture>(wlSession);
				input = std::make_unique<WaylandPortalInput>(wlSession);
			} else {
				std::fprintf(stderr, "[tachyon-unix] Wayland portal unavailable (%s); trying X11\n",
				             werr.c_str());
			}
		}
	}
#else
	(void)preferWayland;
#endif

#ifdef TACHYON_HAS_X11
	if (!forceHeadless && !capture) {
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

	if (enableTls) {
#ifdef TACHYON_HAS_OPENSSL
		ctx.extOpts.agentConfig.connectionEncrypted = true;
		screen->port = 0;
		screen->ipv6port = 0;
		screen->autoPort = FALSE;
		screen->listenInterface = htonl(INADDR_LOOPBACK);
#else
		std::fprintf(stderr, "[tachyon-unix ERR] --tls requested but built without OpenSSL\n");
		rfbScreenCleanup(screen);
		return 1;
#endif
	}

	rfbInitServer(screen);

#ifdef TACHYON_HAS_OPENSSL
	std::unique_ptr<OpenSslTlsContext> tlsCtx;
	std::thread tlsAcceptThread;
	int tlsListenFd = -1;
	if (enableTls) {
		tlsCtx = std::make_unique<OpenSslTlsContext>();
		std::string err;
		if (!tlsCtx->Init(tlsCertPath, tlsKeyPath, err)) {
			std::fprintf(stderr, "[tachyon-unix ERR] TLS init failed: %s\n", err.c_str());
			rfbShutdownServer(screen, TRUE);
			rfbScreenCleanup(screen);
			return 1;
		}
		std::fprintf(stderr, "[tachyon-unix] VeNCrypt TLS enabled (SHA-256: %s)\n",
		             tlsCtx->FingerprintSha256().c_str());

		tlsListenFd = ::socket(AF_INET, SOCK_STREAM, 0);
		int opt = 1;
		::setsockopt(tlsListenFd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
		sockaddr_in addr{};
		addr.sin_family = AF_INET;
		addr.sin_addr.s_addr = INADDR_ANY;
		addr.sin_port = htons(static_cast<uint16_t>(port));
		if (tlsListenFd < 0 ||
		    ::bind(tlsListenFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
		    ::listen(tlsListenFd, 16) != 0) {
			std::fprintf(stderr, "[tachyon-unix ERR] TLS listen on port %d failed\n", port);
			if (tlsListenFd >= 0) ::close(tlsListenFd);
			rfbShutdownServer(screen, TRUE);
			rfbScreenCleanup(screen);
			return 1;
		}

		const bool needVncAuth = !vncPassword.empty();
		tlsAcceptThread = std::thread([&, needVncAuth]() {
			while (g_running.load()) {
				int cliFd = ::accept(tlsListenFd, nullptr, nullptr);
				if (cliFd < 0) {
					if (!g_running.load()) break;
					continue;
				}
				std::thread([&, cliFd, needVncAuth]() {
					// RFB 003.008 greeting offering VeNCrypt (19) only.
					const char ver[] = "RFB 003.008\n";
					if (::send(cliFd, ver, 12, MSG_NOSIGNAL) != 12) {
						::close(cliFd);
						return;
					}
					char cliVer[12];
					if (::recv(cliFd, cliVer, 12, MSG_WAITALL) != 12) {
						::close(cliFd);
						return;
					}
					const uint8_t secOffer[2] = {1, 19}; // 1 type: rfbSecTypeVeNCrypt (19)
					if (::send(cliFd, secOffer, 2, MSG_NOSIGNAL) != 2) {
						::close(cliFd);
						return;
					}
					uint8_t chosenSec = 0;
					if (::recv(cliFd, &chosenSec, 1, MSG_WAITALL) != 1 || chosenSec != 19) {
						::close(cliFd);
						return;
					}
					std::string terr;
					SSL* ssl = tlsCtx->AcceptVeNCrypt(cliFd, needVncAuth, terr);
					if (!ssl) {
						std::fprintf(stderr, "[tachyon-unix ERR] VeNCrypt failed: %s\n", terr.c_str());
						::close(cliFd);
						return;
					}
					int sv[2];
					if (::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
						SSL_shutdown(ssl);
						SSL_free(ssl);
						::close(cliFd);
						return;
					}
					// Hand sv[0] to LibVNCServer; complete its inner RFB 3.8 greeting/security
					// selection on sv[1] so the TLS client only sees SecurityResult (or
					// VncAuth challenge/response) after the VeNCrypt 0.2 TLS handshake.
					rfbClientPtr cl = rfbNewClient(screen, sv[0]);
					if (!cl) {
						::close(sv[0]);
						::close(sv[1]);
						SSL_shutdown(ssl);
						SSL_free(ssl);
						::close(cliFd);
						return;
					}
					char innerVer[12];
					if (::recv(sv[1], innerVer, 12, MSG_WAITALL) != 12 ||
					    ::send(sv[1], ver, 12, MSG_NOSIGNAL) != 12) {
						::close(sv[1]);
						SSL_shutdown(ssl);
						SSL_free(ssl);
						::close(cliFd);
						return;
					}
					uint8_t innerNsec = 0;
					if (::recv(sv[1], &innerNsec, 1, MSG_WAITALL) != 1 || innerNsec == 0) {
						::close(sv[1]);
						SSL_shutdown(ssl);
						SSL_free(ssl);
						::close(cliFd);
						return;
					}
					std::vector<uint8_t> innerSecs(innerNsec);
					if (::recv(sv[1], innerSecs.data(), innerNsec, MSG_WAITALL) != innerNsec) {
						::close(sv[1]);
						SSL_shutdown(ssl);
						SSL_free(ssl);
						::close(cliFd);
						return;
					}
					const uint8_t innerChoice = needVncAuth ? 2 : 1; // VncAuth or None
					if (::send(sv[1], &innerChoice, 1, MSG_NOSIGNAL) != 1) {
						::close(sv[1]);
						SSL_shutdown(ssl);
						SSL_free(ssl);
						::close(cliFd);
						return;
					}
					OpenSslTlsContext::RunTlsPump(cliFd, sv[1], ssl, &g_running);
				}).detach();
			}
		});
	}
#endif

	std::fprintf(stderr, "[tachyon-unix] Listening on port %d (tls=%d files=%d agent=%d shell=%d)\n",
	             port,
	             enableTls ? 1 : 0,
	             ctx.extOpts.enableFiles ? 1 : 0,
	             ctx.extOpts.enableAgent ? 1 : 0,
	             ctx.extOpts.agentConfig.allowShell ? 1 : 0);

	const auto frameInterval = std::chrono::milliseconds(1000 / fps);
	auto nextCapture = std::chrono::steady_clock::now();
	CaptureFrame capFrame;
	constexpr int kTile = 64;
	const int stride = width * 4;

	while (g_running.load() && rfbIsActive(screen)) {
		const auto now = std::chrono::steady_clock::now();
		if (now >= nextCapture) {
			nextCapture = now + frameInterval;
			if (screen->clientHead != nullptr && capture->Capture(capFrame)) {
				const size_t bytes = frameBuffer.size();
				if (capFrame.pixels.size() == bytes) {
					for (int ty = 0; ty < height; ty += kTile) {
						const int th = (ty + kTile <= height) ? kTile : (height - ty);
						for (int tx = 0; tx < width; tx += kTile) {
							const int tw = (tx + kTile <= width) ? kTile : (width - tx);
							const size_t rowBytes = static_cast<size_t>(tw) * 4;
							bool dirty = false;
							for (int y = ty; y < ty + th; ++y) {
								const size_t off = static_cast<size_t>(y) * stride + static_cast<size_t>(tx) * 4;
								if (std::memcmp(frameBuffer.data() + off, capFrame.pixels.data() + off, rowBytes) != 0) {
									dirty = true;
									break;
								}
							}
							if (dirty) {
								for (int y = ty; y < ty + th; ++y) {
									const size_t off = static_cast<size_t>(y) * stride + static_cast<size_t>(tx) * 4;
									std::memcpy(frameBuffer.data() + off, capFrame.pixels.data() + off, rowBytes);
								}
								rfbMarkRectAsModified(screen, tx, ty, tx + tw, ty + th);
							}
						}
					}
				}
			}
		}
		rfbProcessEvents(screen, 20000); // 20 ms
	}

#ifdef TACHYON_HAS_OPENSSL
	if (tlsListenFd >= 0) {
		::shutdown(tlsListenFd, SHUT_RDWR);
		::close(tlsListenFd);
		tlsListenFd = -1;
	}
	if (tlsAcceptThread.joinable())
		tlsAcceptThread.join();
#endif

	rfbShutdownServer(screen, TRUE);
	rfbScreenCleanup(screen);
	capture->Close();
	return 0;
}
