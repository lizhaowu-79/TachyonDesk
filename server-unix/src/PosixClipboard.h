// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

// POSIX clipboard backend using system clipboard utilities when available:
//   - Wayland: wl-paste / wl-copy
//   - X11: xclip or xsel
// Uses direct fork/exec (no shell) so clipboard text is never interpreted.

#pragma once

#include "Platform.h"

#include <string>

namespace tachyon {

class PosixClipboard final : public IClipboard {
public:
	PosixClipboard();
	bool IsAvailable() const override { return m_tool != Tool::None; }
	bool GetText(std::string& out, uint32_t maxBytes, bool& truncated, std::string& errOut) override;
	bool SetText(const std::string& utf8, std::string& errOut) override;

private:
	enum class Tool {
		None,
		Wayland,
		Xclip,
		Xsel,
	};

	Tool m_tool = Tool::None;
};

} // namespace tachyon
