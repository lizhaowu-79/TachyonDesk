// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

// Linux X11 backend implementing IScreenCapture and IInputInjector via
// X11 / XShm / XTest.

#pragma once

#ifdef TACHYON_HAS_X11

#include "Platform.h"

#include <mutex>
#include <string>

struct _XDisplay;
typedef struct _XDisplay Display;

namespace tachyon {

class LinuxX11Capture final : public IScreenCapture {
public:
	explicit LinuxX11Capture(std::string displayName = {});
	~LinuxX11Capture() override;

	bool Open() override;
	void Close() override;
	int Width() const override { return m_width; }
	int Height() const override { return m_height; }
	bool Capture(CaptureFrame& out) override;

	Display* GetDisplay() const { return m_dpy; }

private:
	std::string m_displayName;
	Display* m_dpy = nullptr;
	unsigned long m_root = 0;
	int m_screen = 0;
	int m_width = 0;
	int m_height = 0;
	bool m_useShm = false;
	void* m_shmInfo = nullptr;   // XShmSegmentInfo*
	void* m_shmImage = nullptr;  // XImage*
	std::mutex m_mutex;
};

class LinuxX11Input final : public IInputInjector {
public:
	explicit LinuxX11Input(std::string displayName = {});
	~LinuxX11Input() override;

	bool Open();
	void Close();
	bool IsAvailable() const override { return m_dpy != nullptr && m_hasXTest; }
	void PointerEvent(int buttonMask, int x, int y) override;
	void KeyEvent(bool down, uint32_t keysym) override;
	bool TypeUnicode(const std::string& utf8, bool pressEnter, std::string& errOut) override;
	bool WindowAction(uint64_t windowId, uint8_t action, std::string& errOut) override;

private:
	std::string m_displayName;
	Display* m_dpy = nullptr;
	bool m_hasXTest = false;
	int m_lastButtonMask = 0;
	std::mutex m_mutex;
};

} // namespace tachyon

#endif // TACHYON_HAS_X11
