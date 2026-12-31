// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

// Linux AT-SPI2 implementation of IUiTreeProvider.
// Emits JSON matching server/server/vncAgentServer.cpp so Viewer Set-of-Mark
// (tachyon_gui_screenshot som=true) and tachyon_gui_ui_tree work identically.

#pragma once

#ifdef TACHYON_HAS_ATSPI

#include "Platform.h"

#include <mutex>

namespace tachyon {

class LinuxAtSpiUiTree final : public IUiTreeProvider {
public:
	LinuxAtSpiUiTree();
	~LinuxAtSpiUiTree() override = default;

	bool IsAvailable() const override { return m_available; }
	bool GetUiTree(uint64_t windowId, uint16_t maxDepth, uint16_t maxNodes,
	               uint8_t flags, uint64_t& resolvedWindowId,
	               std::vector<uint8_t>& jsonOut, std::string& errOut) override;

private:
	bool m_available = false;
	std::mutex m_mutex;
};

} // namespace tachyon

#endif // TACHYON_HAS_ATSPI
