// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

// Platform-neutral backend interfaces for tachyon-server-unix.
// Linux X11/Wayland and future macOS (ScreenCaptureKit / CGEvent / AXUIElement)
// backends implement these interfaces without changing the RFB/ExtChannel core.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace tachyon {

struct CaptureFrame {
	int width = 0;
	int height = 0;
	int stride = 0; // bytes per row (BGRA / XRGB 32bpp)
	std::vector<uint8_t> pixels;
};

class IScreenCapture {
public:
	virtual ~IScreenCapture() = default;
	virtual bool Open() = 0;
	virtual void Close() = 0;
	virtual int Width() const = 0;
	virtual int Height() const = 0;
	// Captures the full display into out (32bpp little-endian B,G,R,X).
	virtual bool Capture(CaptureFrame& out) = 0;
};

class IInputInjector {
public:
	virtual ~IInputInjector() = default;
	virtual bool IsAvailable() const = 0;
	virtual void PointerEvent(int buttonMask, int x, int y) = 0;
	virtual void KeyEvent(bool down, uint32_t keysym) = 0;
	// Types a UTF-8 string directly (pressEnter appends Return).
	virtual bool TypeUnicode(const std::string& utf8, bool pressEnter, std::string& errOut) = 0;
	// Performs a window action (values match agentproto::WindowActionOp).
	virtual bool WindowAction(uint64_t windowId, uint8_t action, std::string& errOut) {
		(void)windowId;
		(void)action;
		errOut = "window action not implemented on this backend";
		return false;
	}
};

class IClipboard {
public:
	virtual ~IClipboard() = default;
	virtual bool IsAvailable() const = 0;
	virtual bool GetText(std::string& out, uint32_t maxBytes, bool& truncated, std::string& errOut) = 0;
	virtual bool SetText(const std::string& utf8, std::string& errOut) = 0;
};

class IUiTreeProvider {
public:
	virtual ~IUiTreeProvider() = default;
	virtual bool IsAvailable() const = 0;
	// Returns JSON-encoded UI tree matching the Windows UIA format.
	virtual bool GetUiTree(uint64_t windowId, uint16_t maxDepth, uint16_t maxNodes,
	                       uint8_t flags, uint64_t& resolvedWindowId,
	                       std::vector<uint8_t>& jsonOut, std::string& errOut) = 0;
};

} // namespace tachyon
