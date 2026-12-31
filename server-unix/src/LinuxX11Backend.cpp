// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

#ifdef TACHYON_HAS_X11

#include "LinuxX11Backend.h"
// Include AgentProto.h before X11/Xlib.h because Xlib defines "#define Status int".
#include "AgentProto.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>
#include <X11/extensions/XShm.h>

#include <sys/ipc.h>
#include <sys/shm.h>

#include <cstdio>
#include <cstring>
#include <vector>

namespace tachyon {

namespace {

// Decodes one UTF-8 code point starting at s[pos]. Returns false on invalid bytes.
bool NextUtf8CodePoint(const std::string& s, size_t& pos, uint32_t& cpOut)
{
	if (pos >= s.size())
		return false;
	const uint8_t b0 = static_cast<uint8_t>(s[pos]);
	if (b0 < 0x80) {
		cpOut = b0;
		pos += 1;
		return true;
	}
	if ((b0 & 0xE0) == 0xC0 && pos + 1 < s.size()) {
		cpOut = ((b0 & 0x1F) << 6) | (static_cast<uint8_t>(s[pos + 1]) & 0x3F);
		pos += 2;
		return true;
	}
	if ((b0 & 0xF0) == 0xE0 && pos + 2 < s.size()) {
		cpOut = ((b0 & 0x0F) << 12) |
		        ((static_cast<uint8_t>(s[pos + 1]) & 0x3F) << 6) |
		        (static_cast<uint8_t>(s[pos + 2]) & 0x3F);
		pos += 3;
		return true;
	}
	if ((b0 & 0xF8) == 0xF0 && pos + 3 < s.size()) {
		cpOut = ((b0 & 0x07) << 18) |
		        ((static_cast<uint8_t>(s[pos + 1]) & 0x3F) << 12) |
		        ((static_cast<uint8_t>(s[pos + 2]) & 0x3F) << 6) |
		        (static_cast<uint8_t>(s[pos + 3]) & 0x3F);
		pos += 4;
		return true;
	}
	pos += 1;
	cpOut = 0;
	return false;
}

KeySym CodePointToKeySym(uint32_t cp)
{
	if (cp == '\n' || cp == '\r') return XK_Return;
	if (cp == '\t') return XK_Tab;
	if (cp >= 0x20 && cp <= 0x7E) return static_cast<KeySym>(cp);
	if (cp >= 0xA0 && cp <= 0xFF) return static_cast<KeySym>(cp);
	// Standard X11 Unicode keysym encoding: U+XXXX -> 0x01000000 | cp
	return static_cast<KeySym>(0x01000000u | cp);
}

} // namespace

LinuxX11Capture::LinuxX11Capture(std::string displayName)
	: m_displayName(std::move(displayName))
{
}

LinuxX11Capture::~LinuxX11Capture()
{
	Close();
}

bool LinuxX11Capture::Open()
{
	std::lock_guard<std::mutex> lk(m_mutex);
	if (m_dpy)
		return true;
	const char* disp = m_displayName.empty() ? nullptr : m_displayName.c_str();
	m_dpy = XOpenDisplay(disp);
	if (!m_dpy)
		return false;

	m_screen = DefaultScreen(m_dpy);
	m_root = RootWindow(m_dpy, m_screen);
	m_width = DisplayWidth(m_dpy, m_screen);
	m_height = DisplayHeight(m_dpy, m_screen);
	if (m_width <= 0 || m_height <= 0)
		return false;

	// Attempt MIT-SHM zero-copy capture; fall back silently to XGetImage if unavailable.
	if (XShmQueryExtension(m_dpy)) {
		auto* shminfo = new XShmSegmentInfo{};
		XImage* shmimg = XShmCreateImage(
			m_dpy, DefaultVisual(m_dpy, m_screen),
			static_cast<unsigned int>(DefaultDepth(m_dpy, m_screen)),
			ZPixmap, nullptr, shminfo,
			static_cast<unsigned int>(m_width),
			static_cast<unsigned int>(m_height));
		if (shmimg) {
			const size_t size = static_cast<size_t>(shmimg->bytes_per_line) *
			                    static_cast<size_t>(shmimg->height);
			shminfo->shmid = ::shmget(IPC_PRIVATE, size, IPC_CREAT | 0600);
			if (shminfo->shmid >= 0) {
				shminfo->shmaddr = shmimg->data =
					static_cast<char*>(::shmat(shminfo->shmid, nullptr, 0));
				if (shminfo->shmaddr != reinterpret_cast<char*>(-1)) {
					shminfo->readOnly = False;
					if (XShmAttach(m_dpy, shminfo)) {
						XSync(m_dpy, False);
						// Mark for auto-removal on process exit (even SIGKILL).
						::shmctl(shminfo->shmid, IPC_RMID, nullptr);
						m_shmInfo = shminfo;
						m_shmImage = shmimg;
						m_useShm = true;
						std::fprintf(stderr, "[tachyon-unix] X11 MIT-SHM capture enabled\n");
						return true;
					}
					::shmdt(shminfo->shmaddr);
				}
				::shmctl(shminfo->shmid, IPC_RMID, nullptr);
			}
			shmimg->data = nullptr;
			XDestroyImage(shmimg);
		}
		delete shminfo;
	}
	return true;
}

void LinuxX11Capture::Close()
{
	std::lock_guard<std::mutex> lk(m_mutex);
	if (m_dpy && m_useShm) {
		auto* shminfo = static_cast<XShmSegmentInfo*>(m_shmInfo);
		auto* shmimg = static_cast<XImage*>(m_shmImage);
		if (shminfo) {
			XShmDetach(m_dpy, shminfo);
			XSync(m_dpy, False);
			if (shminfo->shmaddr)
				::shmdt(shminfo->shmaddr);
			delete shminfo;
		}
		if (shmimg) {
			shmimg->data = nullptr;
			XDestroyImage(shmimg);
		}
		m_shmInfo = nullptr;
		m_shmImage = nullptr;
		m_useShm = false;
	}
	if (m_dpy) {
		XCloseDisplay(m_dpy);
		m_dpy = nullptr;
	}
}

bool LinuxX11Capture::Capture(CaptureFrame& out)
{
	std::lock_guard<std::mutex> lk(m_mutex);
	if (!m_dpy)
		return false;

	XImage* img = nullptr;
	bool ownImage = false;
	if (m_useShm && m_shmImage && m_shmInfo) {
		img = static_cast<XImage*>(m_shmImage);
		if (!XShmGetImage(m_dpy, m_root, img, 0, 0, AllPlanes))
			return false;
	} else {
		img = XGetImage(m_dpy, m_root, 0, 0,
		                static_cast<unsigned int>(m_width),
		                static_cast<unsigned int>(m_height),
		                AllPlanes, ZPixmap);
		if (!img)
			return false;
		ownImage = true;
	}

	out.width = m_width;
	out.height = m_height;
	out.stride = m_width * 4;
	const size_t bytes = static_cast<size_t>(out.stride) * static_cast<size_t>(out.height);
	out.pixels.resize(bytes);

	if (img->bits_per_pixel == 32 && img->bytes_per_line == out.stride) {
		std::memcpy(out.pixels.data(), img->data, bytes);
	} else {
		for (int y = 0; y < m_height; ++y) {
			uint8_t* dst = out.pixels.data() + static_cast<size_t>(y) * out.stride;
			for (int x = 0; x < m_width; ++x) {
				unsigned long px = XGetPixel(img, x, y);
				dst[x * 4 + 0] = static_cast<uint8_t>(px & 0xFF);         // B
				dst[x * 4 + 1] = static_cast<uint8_t>((px >> 8) & 0xFF);  // G
				dst[x * 4 + 2] = static_cast<uint8_t>((px >> 16) & 0xFF); // R
				dst[x * 4 + 3] = 0;
			}
		}
	}

	if (ownImage)
		XDestroyImage(img);
	return true;
}

LinuxX11Input::LinuxX11Input(std::string displayName)
	: m_displayName(std::move(displayName))
{
}

LinuxX11Input::~LinuxX11Input()
{
	Close();
}

bool LinuxX11Input::Open()
{
	std::lock_guard<std::mutex> lk(m_mutex);
	if (m_dpy)
		return m_hasXTest;
	const char* disp = m_displayName.empty() ? nullptr : m_displayName.c_str();
	m_dpy = XOpenDisplay(disp);
	if (!m_dpy)
		return false;

	int eventBase = 0, errorBase = 0, major = 0, minor = 0;
	m_hasXTest = XTestQueryExtension(m_dpy, &eventBase, &errorBase, &major, &minor) != False;
	return m_hasXTest;
}

void LinuxX11Input::Close()
{
	std::lock_guard<std::mutex> lk(m_mutex);
	if (m_dpy) {
		XCloseDisplay(m_dpy);
		m_dpy = nullptr;
		m_hasXTest = false;
	}
}

void LinuxX11Input::PointerEvent(int buttonMask, int x, int y)
{
	std::lock_guard<std::mutex> lk(m_mutex);
	if (!m_dpy || !m_hasXTest)
		return;

	XTestFakeMotionEvent(m_dpy, -1, x, y, CurrentTime);
	// Map RFB button bits (1=left, 2=middle, 4=right, 8=wheel up, 16=wheel down) to X11 buttons 1..5.
	for (int i = 0; i < 5; ++i) {
		const int bit = (1 << i);
		const bool wasDown = (m_lastButtonMask & bit) != 0;
		const bool isDown = (buttonMask & bit) != 0;
		if (wasDown != isDown) {
			XTestFakeButtonEvent(m_dpy, static_cast<unsigned int>(i + 1), isDown ? True : False, CurrentTime);
		}
	}
	m_lastButtonMask = buttonMask;
	XFlush(m_dpy);
}

void LinuxX11Input::KeyEvent(bool down, uint32_t keysym)
{
	std::lock_guard<std::mutex> lk(m_mutex);
	if (!m_dpy || !m_hasXTest)
		return;
	KeyCode kc = XKeysymToKeycode(m_dpy, static_cast<KeySym>(keysym));
	if (kc != 0) {
		XTestFakeKeyEvent(m_dpy, kc, down ? True : False, CurrentTime);
		XFlush(m_dpy);
	}
}

bool LinuxX11Input::TypeUnicode(const std::string& utf8, bool pressEnter, std::string& errOut)
{
	std::lock_guard<std::mutex> lk(m_mutex);
	if (!m_dpy || !m_hasXTest) {
		errOut = "XTest not available";
		return false;
	}

	size_t pos = 0;
	while (pos < utf8.size()) {
		uint32_t cp = 0;
		if (!NextUtf8CodePoint(utf8, pos, cp) || cp == 0)
			continue;
		KeySym ks = CodePointToKeySym(cp);
		KeyCode kc = XKeysymToKeycode(m_dpy, ks);
		if (kc != 0) {
			XTestFakeKeyEvent(m_dpy, kc, True, CurrentTime);
			XTestFakeKeyEvent(m_dpy, kc, False, CurrentTime);
		}
	}

	if (pressEnter) {
		KeyCode kc = XKeysymToKeycode(m_dpy, XK_Return);
		if (kc != 0) {
			XTestFakeKeyEvent(m_dpy, kc, True, CurrentTime);
			XTestFakeKeyEvent(m_dpy, kc, False, CurrentTime);
		}
	}

	XFlush(m_dpy);
	return true;
}

bool LinuxX11Input::WindowAction(uint64_t windowId, uint8_t action, std::string& errOut)
{
	std::lock_guard<std::mutex> lk(m_mutex);
	if (!m_dpy) {
		errOut = "X11 display not open";
		return false;
	}
	if (windowId == 0) {
		errOut = "invalid window id";
		return false;
	}

	const Window root = DefaultRootWindow(m_dpy);
	const Window win = static_cast<Window>(windowId);

	auto sendClientMessage = [&](const char* atomName, long d0, long d1, long d2) {
		Atom atom = XInternAtom(m_dpy, atomName, False);
		XEvent ev = {};
		ev.xclient.type = ClientMessage;
		ev.xclient.window = win;
		ev.xclient.message_type = atom;
		ev.xclient.format = 32;
		ev.xclient.data.l[0] = d0;
		ev.xclient.data.l[1] = d1;
		ev.xclient.data.l[2] = d2;
		ev.xclient.data.l[3] = 0;
		ev.xclient.data.l[4] = 0;
		XSendEvent(m_dpy, root, False,
		           SubstructureRedirectMask | SubstructureNotifyMask, &ev);
	};

	switch (action) {
	case agentproto::kWinFocus:
		sendClientMessage("_NET_ACTIVE_WINDOW", 2, CurrentTime, 0);
		XRaiseWindow(m_dpy, win);
		break;
	case agentproto::kWinMinimize:
		XIconifyWindow(m_dpy, win, DefaultScreen(m_dpy));
		break;
	case agentproto::kWinMaximize: {
		Atom maxV = XInternAtom(m_dpy, "_NET_WM_STATE_MAXIMIZED_VERT", False);
		Atom maxH = XInternAtom(m_dpy, "_NET_WM_STATE_MAXIMIZED_HORZ", False);
		sendClientMessage("_NET_WM_STATE", 1 /* _NET_WM_STATE_ADD */,
		                  static_cast<long>(maxV), static_cast<long>(maxH));
		break;
	}
	case agentproto::kWinRestore: {
		Atom maxV = XInternAtom(m_dpy, "_NET_WM_STATE_MAXIMIZED_VERT", False);
		Atom maxH = XInternAtom(m_dpy, "_NET_WM_STATE_MAXIMIZED_HORZ", False);
		sendClientMessage("_NET_WM_STATE", 0 /* _NET_WM_STATE_REMOVE */,
		                  static_cast<long>(maxV), static_cast<long>(maxH));
		XMapRaised(m_dpy, win);
		break;
	}
	case agentproto::kWinClose:
		sendClientMessage("_NET_CLOSE_WINDOW", CurrentTime, 2, 0);
		break;
	default:
		errOut = "unsupported window action";
		return false;
	}

	XFlush(m_dpy);
	return true;
}

} // namespace tachyon

#endif // TACHYON_HAS_X11
