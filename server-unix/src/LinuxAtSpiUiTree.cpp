// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

#ifdef TACHYON_HAS_ATSPI

#include "LinuxAtSpiUiTree.h"

#include "MiniJson.h"

#include <atspi/atspi.h>

#include <algorithm>
#include <cstdlib>
#include <queue>
#include <string>

namespace tachyon {

namespace {

std::string TakeGString(gchar* s, size_t maxLen = 256)
{
	if (!s)
		return {};
	std::string out(s);
	g_free(s);
	if (out.size() > maxLen)
		out.resize(maxLen);
	return out;
}

bool HasState(AtspiAccessible* node, AtspiStateType st)
{
	AtspiStateSet* ss = atspi_accessible_get_state_set(node);
	if (!ss)
		return false;
	bool has = atspi_state_set_contains(ss, st) != FALSE;
	g_object_unref(ss);
	return has;
}

} // namespace

LinuxAtSpiUiTree::LinuxAtSpiUiTree()
{
	// Avoid hanging when no D-Bus session bus exists (e.g. headless CI).
	const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
	const char* a11y = std::getenv("AT_SPI_BUS_ADDRESS");
	if ((!bus || bus[0] == '\0') && (!a11y || a11y[0] == '\0')) {
		m_available = false;
		return;
	}
	if (atspi_init() == 0) {
		m_available = (atspi_get_desktop_count() > 0);
	}
}

bool LinuxAtSpiUiTree::GetUiTree(uint64_t windowId, uint16_t maxDepth, uint16_t maxNodes,
                                 uint8_t flags, uint64_t& resolvedWindowId,
                                 std::vector<uint8_t>& jsonOut, std::string& errOut)
{
	std::lock_guard<std::mutex> lk(m_mutex);
	if (!m_available) {
		errOut = "AT-SPI2 accessibility bus unavailable";
		return false;
	}

	resolvedWindowId = windowId;
	AtspiAccessible* desktop = atspi_get_desktop(0);
	if (!desktop) {
		errOut = "atspi_get_desktop(0) returned null";
		return false;
	}

	const int depthLimit = std::clamp<int>(maxDepth ? maxDepth : 8, 1, 16);
	const int nodeLimit = std::clamp<int>(maxNodes ? maxNodes : 400, 1, 1000);
	const bool includeOffscreen = (flags & 0x01) != 0;

	minijson::Value elems = minijson::Value::MakeArray();
	struct QueueItem {
		AtspiAccessible* el;
		int depth;
	};
	std::queue<QueueItem> q;
	q.push({desktop, 0});
	int nextId = 1;

	while (!q.empty() && nextId <= nodeLimit) {
		QueueItem cur = q.front();
		q.pop();

		GError* err = nullptr;
		int x = 0, y = 0, w = 0, h = 0;
		bool hasRect = false;
		if (AtspiComponent* comp = atspi_accessible_get_component_iface(cur.el)) {
			AtspiRect* rc = atspi_component_get_extents(comp, ATSPI_COORD_TYPE_SCREEN, &err);
			if (err) {
				g_error_free(err);
				err = nullptr;
			}
			if (rc) {
				x = rc->x;
				y = rc->y;
				w = rc->width;
				h = rc->height;
				g_free(rc);
				hasRect = true;
			}
			g_object_unref(comp);
		}

		const bool showing = HasState(cur.el, ATSPI_STATE_SHOWING);
		if (cur.depth > 0 && (includeOffscreen || (hasRect && showing && w > 0 && h > 0))) {
			const bool enabled = HasState(cur.el, ATSPI_STATE_ENABLED);
			const bool focused = HasState(cur.el, ATSPI_STATE_FOCUSED);
			std::string role = TakeGString(atspi_accessible_get_role_name(cur.el, &err), 64);
			if (err) { g_error_free(err); err = nullptr; }
			std::string name = TakeGString(atspi_accessible_get_name(cur.el, &err), 256);
			if (err) { g_error_free(err); err = nullptr; }

			std::string valStr;
			if (AtspiText* txt = atspi_accessible_get_text_iface(cur.el)) {
				gint count = atspi_text_get_character_count(txt, &err);
				if (err) { g_error_free(err); err = nullptr; count = 0; }
				if (count > 0) {
					valStr = TakeGString(
						atspi_text_get_text(txt, 0, std::min<gint>(count, 256), &err), 256);
					if (err) { g_error_free(err); err = nullptr; }
				}
				g_object_unref(txt);
			}

			minijson::Value node = minijson::Value::MakeObject();
			node.Set("id", static_cast<int64_t>(nextId++));
			if (!role.empty()) node.Set("role", role);
			if (!name.empty()) node.Set("name", name);
			node.Set("enabled", enabled);
			if (focused) node.Set("focused", true);
			if (!valStr.empty()) node.Set("value", valStr);
			minijson::Value rObj = minijson::Value::MakeObject();
			rObj.Set("x", static_cast<int64_t>(x));
			rObj.Set("y", static_cast<int64_t>(y));
			rObj.Set("w", static_cast<int64_t>(w));
			rObj.Set("h", static_cast<int64_t>(h));
			node.Set("rect", std::move(rObj));
			elems.Push(std::move(node));
		}

		if (cur.depth < depthLimit && nextId <= nodeLimit) {
			gint nChildren = atspi_accessible_get_child_count(cur.el, &err);
			if (err) { g_error_free(err); err = nullptr; nChildren = 0; }
			const gint cap = std::min<gint>(nChildren, 200);
			for (gint i = 0; i < cap && nextId + static_cast<int>(q.size()) <= nodeLimit * 2; ++i) {
				AtspiAccessible* child = atspi_accessible_get_child_at_index(cur.el, i, &err);
				if (err) { g_error_free(err); err = nullptr; }
				if (child)
					q.push({child, cur.depth + 1});
			}
		}

		g_object_unref(cur.el);
	}

	while (!q.empty()) {
		g_object_unref(q.front().el);
		q.pop();
	}

	minijson::Value doc = minijson::Value::MakeObject();
	doc.Set("window_hwnd", static_cast<int64_t>(resolvedWindowId));
	doc.Set("elements", std::move(elems));
	const std::string json = doc.Dump();
	jsonOut.assign(json.begin(), json.end());
	return true;
}

} // namespace tachyon

#endif // TACHYON_HAS_ATSPI
