// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

// Linux Wayland backend using xdg-desktop-portal (RemoteDesktop + ScreenCast)
// over GIO D-Bus and PipeWire (libpipewire-0.3) for zero-copy frame capture
// and compositor-agnostic input injection (GNOME, KDE, Hyprland, Sway, etc.).

#pragma once

#ifdef TACHYON_HAS_WAYLAND

#include "Platform.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

namespace tachyon {

class WaylandPortalSession {
public:
	WaylandPortalSession();
	~WaylandPortalSession();

	WaylandPortalSession(const WaylandPortalSession&) = delete;
	WaylandPortalSession& operator=(const WaylandPortalSession&) = delete;

	bool Open(std::string& errOut);
	void Close();
	bool IsOpen() const { return m_open.load(); }

	int Width() const { return m_width.load(); }
	int Height() const { return m_height.load(); }
	uint32_t NodeId() const { return m_nodeId; }
	bool Capture(CaptureFrame& out);

	// Input injection via org.freedesktop.portal.RemoteDesktop
	void PointerMotionAbsolute(double x, double y);
	void PointerButton(int buttonMask);
	void KeyboardKeysym(bool down, uint32_t keysym);
	bool TypeUnicode(const std::string& utf8, bool pressEnter, std::string& errOut);

	struct Impl;

private:
	std::unique_ptr<Impl> m_impl;
	std::atomic<bool> m_open{false};
	std::atomic<int> m_width{0};
	std::atomic<int> m_height{0};
	uint32_t m_nodeId = 0;
	int m_lastButtonMask = 0;
	std::mutex m_frameMutex;
	CaptureFrame m_latestFrame;
};

class WaylandPortalCapture final : public IScreenCapture {
public:
	explicit WaylandPortalCapture(std::shared_ptr<WaylandPortalSession> session)
		: m_session(std::move(session)) {}

	bool Open() override
	{
		if (m_session->IsOpen())
			return true;
		std::string err;
		return m_session->Open(err);
	}
	void Close() override { m_session->Close(); }
	int Width() const override { return m_session->Width(); }
	int Height() const override { return m_session->Height(); }
	bool Capture(CaptureFrame& out) override { return m_session->Capture(out); }

private:
	std::shared_ptr<WaylandPortalSession> m_session;
};

class WaylandPortalInput final : public IInputInjector {
public:
	explicit WaylandPortalInput(std::shared_ptr<WaylandPortalSession> session)
		: m_session(std::move(session)) {}

	bool IsAvailable() const override { return m_session && m_session->IsOpen(); }
	void PointerEvent(int buttonMask, int x, int y) override
	{
		if (!m_session || !m_session->IsOpen())
			return;
		m_session->PointerMotionAbsolute(static_cast<double>(x), static_cast<double>(y));
		m_session->PointerButton(buttonMask);
	}
	void KeyEvent(bool down, uint32_t keysym) override
	{
		if (!m_session || !m_session->IsOpen())
			return;
		m_session->KeyboardKeysym(down, keysym);
	}
	bool TypeUnicode(const std::string& utf8, bool pressEnter, std::string& errOut) override
	{
		if (!m_session || !m_session->IsOpen()) {
			errOut = "Wayland portal session not open";
			return false;
		}
		return m_session->TypeUnicode(utf8, pressEnter, errOut);
	}

private:
	std::shared_ptr<WaylandPortalSession> m_session;
};

} // namespace tachyon

#endif // TACHYON_HAS_WAYLAND
