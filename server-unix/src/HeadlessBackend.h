// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

// Null/headless backend for CI testing and shell/file-only Linux servers.

#pragma once

#include "Platform.h"

#include <cstring>
#include <mutex>

namespace tachyon {

class HeadlessCapture final : public IScreenCapture {
public:
	HeadlessCapture(int width = 1280, int height = 720)
		: m_width(width), m_height(height) {}

	bool Open() override { return true; }
	void Close() override {}
	int Width() const override { return m_width; }
	int Height() const override { return m_height; }

	bool Capture(CaptureFrame& out) override
	{
		out.width = m_width;
		out.height = m_height;
		out.stride = m_width * 4;
		const size_t bytes = static_cast<size_t>(out.stride) * static_cast<size_t>(out.height);
		if (out.pixels.size() != bytes) {
			out.pixels.assign(bytes, 0x20);
			for (size_t i = 0; i < bytes; i += 4) {
				out.pixels[i + 0] = 0x2E; // B
				out.pixels[i + 1] = 0x24; // G
				out.pixels[i + 2] = 0x1E; // R
				out.pixels[i + 3] = 0x00;
			}
		}
		return true;
	}

private:
	int m_width;
	int m_height;
};

class HeadlessInput final : public IInputInjector {
public:
	bool IsAvailable() const override { return false; }
	void PointerEvent(int, int, int) override {}
	void KeyEvent(bool, uint32_t) override {}
	bool TypeUnicode(const std::string&, bool, std::string& errOut) override
	{
		errOut = "input injection unavailable in headless mode";
		return false;
	}
};

class HeadlessClipboard final : public IClipboard {
public:
	bool IsAvailable() const override { return true; }

	bool GetText(std::string& out, uint32_t maxBytes, bool& truncated, std::string&) override
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		truncated = false;
		if (maxBytes > 0 && m_text.size() > maxBytes) {
			out = m_text.substr(0, maxBytes);
			truncated = true;
		} else {
			out = m_text;
		}
		return true;
	}

	bool SetText(const std::string& utf8, std::string&) override
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		m_text = utf8;
		return true;
	}

private:
	std::mutex m_mutex;
	std::string m_text;
};

class HeadlessUiTree final : public IUiTreeProvider {
public:
	bool IsAvailable() const override { return false; }
	bool GetUiTree(uint64_t, uint16_t, uint16_t, uint8_t, uint64_t&,
	               std::vector<uint8_t>&, std::string& errOut) override
	{
		errOut = "UI tree provider not available on this backend";
		return false;
	}
};

} // namespace tachyon
