// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

#ifdef TACHYON_HAS_WAYLAND

#include "WaylandPortalBackend.h"

#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <spa/param/video/type-info.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

namespace tachyon {

namespace {

constexpr const char* kPortalBusName   = "org.freedesktop.portal.Desktop";
constexpr const char* kPortalObjPath   = "/org/freedesktop/portal/desktop";
constexpr const char* kPortalRD        = "org.freedesktop.portal.RemoteDesktop";
constexpr const char* kPortalScreen    = "org.freedesktop.portal.ScreenCast";
constexpr const char* kPortalRequest   = "org.freedesktop.portal.Request";

// Linux evdev button codes
constexpr int32_t kBtnLeft   = 272;
constexpr int32_t kBtnRight  = 273;
constexpr int32_t kBtnMiddle = 274;

// X11 keysyms for special characters
constexpr uint32_t kKeysymReturn = 0xFF0D;
constexpr uint32_t kKeysymTab    = 0xFF09;

bool NextUtf8CodePoint(const std::string& s, size_t& pos, uint32_t& cpOut)
{
	if (pos >= s.size())
		return false;
	const uint8_t b0 = static_cast<uint8_t>(s[pos]);
	if (b0 < 0x80) { cpOut = b0; pos += 1; return true; }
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

struct PortalResponseWaiter {
	GMainLoop* loop = nullptr;
	uint32_t response = 99;
	GVariant* results = nullptr;
};

void OnPortalResponse(GDBusConnection*, const gchar*, const gchar*, const gchar*,
                      const gchar*, GVariant* params, gpointer userData)
{
	auto* w = static_cast<PortalResponseWaiter*>(userData);
	if (!params)
		return;
	GVariant* res = nullptr;
	g_variant_get(params, "(u@a{sv})", &w->response, &res);
	w->results = res;
	if (w->loop && g_main_loop_is_running(w->loop))
		g_main_loop_quit(w->loop);
}

std::string MakeHandleToken(const char* prefix)
{
	static std::atomic<uint32_t> seq{1};
	return std::string(prefix) + "_" + std::to_string(::getpid()) + "_" + std::to_string(seq.fetch_add(1));
}

bool CallPortalAndWait(GDBusConnection* bus, const char* iface, const char* method,
                       GVariant* args, uint32_t& responseOut, GVariant** resultsOut,
                       std::string& errOut, int timeoutSec = 60)
{
	GError* err = nullptr;
	GVariant* ret = g_dbus_connection_call_sync(
		bus, kPortalBusName, kPortalObjPath, iface, method, args,
		G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, -1, nullptr, &err);
	if (err || !ret) {
		errOut = err ? err->message : "portal call returned null";
		if (err) g_error_free(err);
		return false;
	}

	const gchar* reqPath = nullptr;
	g_variant_get(ret, "(&o)", &reqPath);

	PortalResponseWaiter waiter;
	waiter.loop = g_main_loop_new(nullptr, FALSE);
	guint subId = g_dbus_connection_signal_subscribe(
		bus, kPortalBusName, kPortalRequest, "Response", reqPath,
		nullptr, G_DBUS_SIGNAL_FLAGS_NO_MATCH_RULE, OnPortalResponse, &waiter, nullptr);

	guint timerId = g_timeout_add_seconds(
		static_cast<guint>(timeoutSec),
		[](gpointer data) -> gboolean {
			auto* loop = static_cast<GMainLoop*>(data);
			if (g_main_loop_is_running(loop))
				g_main_loop_quit(loop);
			return G_SOURCE_REMOVE;
		},
		waiter.loop);

	g_main_loop_run(waiter.loop);
	g_source_remove(timerId);
	g_dbus_connection_signal_unsubscribe(bus, subId);
	g_main_loop_unref(waiter.loop);
	g_variant_unref(ret);

	responseOut = waiter.response;
	if (resultsOut)
		*resultsOut = waiter.results;
	else if (waiter.results)
		g_variant_unref(waiter.results);

	if (responseOut != 0) {
		errOut = std::string(method) + " denied/failed with portal response=" + std::to_string(responseOut);
		return false;
	}
	return true;
}

} // namespace

struct WaylandPortalSession::Impl {
	WaylandPortalSession* self = nullptr;
	GDBusConnection* bus = nullptr;
	std::string sessionHandle;
	std::mutex dbusMutex;

	// PipeWire state
	pw_thread_loop* pwLoop = nullptr;
	pw_context* pwCtx = nullptr;
	pw_core* pwCore = nullptr;
	pw_stream* pwStream = nullptr;
	spa_hook streamListener{};
	spa_video_info_raw format{};
	int pwFd = -1;

	static void OnStreamParamChanged(void* userdata, uint32_t id, const spa_pod* param)
	{
		auto* impl = static_cast<Impl*>(userdata);
		if (!param || id != SPA_PARAM_Format)
			return;
		if (spa_format_video_raw_parse(param, &impl->format) < 0)
			return;
		if (impl->format.size.width > 0 && impl->format.size.height > 0) {
			impl->self->m_width.store(static_cast<int>(impl->format.size.width));
			impl->self->m_height.store(static_cast<int>(impl->format.size.height));
		}
	}

	static void OnStreamProcess(void* userdata)
	{
		auto* impl = static_cast<Impl*>(userdata);
		pw_buffer* b = pw_stream_dequeue_buffer(impl->pwStream);
		if (!b)
			return;
		spa_buffer* buf = b->buffer;
		if (buf->datas[0].data == nullptr || buf->datas[0].chunk->size == 0) {
			pw_stream_queue_buffer(impl->pwStream, b);
			return;
		}

		const int w = static_cast<int>(impl->format.size.width);
		const int h = static_cast<int>(impl->format.size.height);
		const int srcStride = buf->datas[0].chunk->stride > 0
			? static_cast<int>(buf->datas[0].chunk->stride)
			: w * 4;
		const uint8_t* src = static_cast<const uint8_t*>(buf->datas[0].data) +
			buf->datas[0].chunk->offset;

		if (w > 0 && h > 0) {
			const int dstStride = w * 4;
			const bool swapRB = (impl->format.format == SPA_VIDEO_FORMAT_RGBx ||
			                     impl->format.format == SPA_VIDEO_FORMAT_RGBA);
			std::lock_guard<std::mutex> lk(impl->self->m_frameMutex);
			CaptureFrame& f = impl->self->m_latestFrame;
			f.width = w;
			f.height = h;
			f.stride = dstStride;
			f.pixels.resize(static_cast<size_t>(dstStride) * static_cast<size_t>(h));

			for (int y = 0; y < h; ++y) {
				const uint8_t* sr = src + static_cast<size_t>(y) * static_cast<size_t>(srcStride);
				uint8_t* dr = f.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(dstStride);
				if (!swapRB) {
					std::memcpy(dr, sr, static_cast<size_t>(dstStride));
				} else {
					for (int x = 0; x < w; ++x) {
						dr[x * 4 + 0] = sr[x * 4 + 2]; // B
						dr[x * 4 + 1] = sr[x * 4 + 1]; // G
						dr[x * 4 + 2] = sr[x * 4 + 0]; // R
						dr[x * 4 + 3] = 0;
					}
				}
			}
		}

		pw_stream_queue_buffer(impl->pwStream, b);
	}
};

WaylandPortalSession::WaylandPortalSession()
	: m_impl(std::make_unique<Impl>())
{
	m_impl->self = this;
}

WaylandPortalSession::~WaylandPortalSession()
{
	Close();
}

bool WaylandPortalSession::Open(std::string& errOut)
{
	if (m_open.load())
		return true;

	const char* wayland = std::getenv("WAYLAND_DISPLAY");
	const char* dbus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
	if (!wayland || wayland[0] == '\0' || !dbus || dbus[0] == '\0') {
		errOut = "WAYLAND_DISPLAY or DBUS_SESSION_BUS_ADDRESS not set";
		return false;
	}

	GError* err = nullptr;
	m_impl->bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
	if (err || !m_impl->bus) {
		errOut = err ? err->message : "failed to connect to session D-Bus";
		if (err) g_error_free(err);
		return false;
	}

	uint32_t resp = 99;
	GVariant* res = nullptr;

	// 1. CreateSession
	{
		GVariantBuilder opts;
		g_variant_builder_init(&opts, G_VARIANT_TYPE_VARDICT);
		g_variant_builder_add(&opts, "{sv}", "handle_token",
		                      g_variant_new_string(MakeHandleToken("td_req").c_str()));
		g_variant_builder_add(&opts, "{sv}", "session_handle_token",
		                      g_variant_new_string(MakeHandleToken("td_ses").c_str()));
		if (!CallPortalAndWait(m_impl->bus, kPortalRD, "CreateSession",
		                       g_variant_new("(a{sv})", &opts), resp, &res, errOut, 15)) {
			Close();
			return false;
		}
		const gchar* sh = nullptr;
		if (res && g_variant_lookup(res, "session_handle", "&s", &sh) && sh)
			m_impl->sessionHandle = sh;
		if (res) g_variant_unref(res);
		if (m_impl->sessionHandle.empty()) {
			errOut = "portal CreateSession returned empty session_handle";
			Close();
			return false;
		}
	}

	// 2. SelectDevices (keyboard + pointer)
	{
		GVariantBuilder opts;
		g_variant_builder_init(&opts, G_VARIANT_TYPE_VARDICT);
		g_variant_builder_add(&opts, "{sv}", "handle_token",
		                      g_variant_new_string(MakeHandleToken("td_dev").c_str()));
		g_variant_builder_add(&opts, "{sv}", "types", g_variant_new_uint32(1 | 2));
		if (!CallPortalAndWait(m_impl->bus, kPortalRD, "SelectDevices",
		                       g_variant_new("(oa{sv})", m_impl->sessionHandle.c_str(), &opts),
		                       resp, nullptr, errOut, 15)) {
			Close();
			return false;
		}
	}

	// 3. ScreenCast SelectSources (single monitor, embedded cursor)
	{
		GVariantBuilder opts;
		g_variant_builder_init(&opts, G_VARIANT_TYPE_VARDICT);
		g_variant_builder_add(&opts, "{sv}", "handle_token",
		                      g_variant_new_string(MakeHandleToken("td_src").c_str()));
		g_variant_builder_add(&opts, "{sv}", "types", g_variant_new_uint32(1));
		g_variant_builder_add(&opts, "{sv}", "multiple", g_variant_new_boolean(FALSE));
		g_variant_builder_add(&opts, "{sv}", "cursor_mode", g_variant_new_uint32(2));
		if (!CallPortalAndWait(m_impl->bus, kPortalScreen, "SelectSources",
		                       g_variant_new("(oa{sv})", m_impl->sessionHandle.c_str(), &opts),
		                       resp, nullptr, errOut, 15)) {
			Close();
			return false;
		}
	}

	// 4. Start (prompts user on Wayland desktop, extracts PipeWire node_id)
	{
		GVariantBuilder opts;
		g_variant_builder_init(&opts, G_VARIANT_TYPE_VARDICT);
		g_variant_builder_add(&opts, "{sv}", "handle_token",
		                      g_variant_new_string(MakeHandleToken("td_start").c_str()));
		res = nullptr;
		if (!CallPortalAndWait(m_impl->bus, kPortalRD, "Start",
		                       g_variant_new("(osa{sv})", m_impl->sessionHandle.c_str(), "", &opts),
		                       resp, &res, errOut, 60)) {
			Close();
			return false;
		}
		if (res) {
			GVariant* streams = g_variant_lookup_value(res, "streams", G_VARIANT_TYPE("a(ua{sv})"));
			if (streams) {
				GVariantIter iter;
				g_variant_iter_init(&iter, streams);
				uint32_t nodeId = 0;
				GVariant* props = nullptr;
				if (g_variant_iter_next(&iter, "(u@a{sv})", &nodeId, &props)) {
					m_nodeId = nodeId;
					if (props) {
						int32_t sw = 0, sh = 0;
						if (g_variant_lookup(props, "size", "(ii)", &sw, &sh) && sw > 0 && sh > 0) {
							m_width.store(sw);
							m_height.store(sh);
						}
						g_variant_unref(props);
					}
				}
				g_variant_unref(streams);
			}
			g_variant_unref(res);
		}
		if (m_nodeId == 0) {
			errOut = "portal Start returned no PipeWire stream node_id";
			Close();
			return false;
		}
	}

	// 5. OpenPipeWireRemote -> fd
	{
		GVariantBuilder opts;
		g_variant_builder_init(&opts, G_VARIANT_TYPE_VARDICT);
		GUnixFDList* fdList = nullptr;
		GVariant* ret = g_dbus_connection_call_with_unix_fd_list_sync(
			m_impl->bus, kPortalBusName, kPortalObjPath, kPortalScreen,
			"OpenPipeWireRemote",
			g_variant_new("(oa{sv})", m_impl->sessionHandle.c_str(), &opts),
			G_VARIANT_TYPE("(h)"), G_DBUS_CALL_FLAGS_NONE, -1,
			nullptr, &fdList, nullptr, &err);
		if (err || !ret || !fdList) {
			errOut = err ? err->message : "OpenPipeWireRemote failed";
			if (err) g_error_free(err);
			if (ret) g_variant_unref(ret);
			if (fdList) g_object_unref(fdList);
			Close();
			return false;
		}
		int idx = 0;
		g_variant_get(ret, "(h)", &idx);
		m_impl->pwFd = g_unix_fd_list_get(fdList, idx, &err);
		g_variant_unref(ret);
		g_object_unref(fdList);
		if (err || m_impl->pwFd < 0) {
			errOut = err ? err->message : "invalid PipeWire fd";
			if (err) g_error_free(err);
			Close();
			return false;
		}
	}

	// 6. Connect PipeWire thread loop & video capture stream
	pw_init(nullptr, nullptr);
	m_impl->pwLoop = pw_thread_loop_new("tachyon-pw", nullptr);
	m_impl->pwCtx = pw_context_new(pw_thread_loop_get_loop(m_impl->pwLoop), nullptr, 0);
	m_impl->pwCore = pw_context_connect_fd(m_impl->pwCtx, m_impl->pwFd, nullptr, 0);
	if (!m_impl->pwCore) {
		errOut = "pw_context_connect_fd failed";
		Close();
		return false;
	}
	m_impl->pwFd = -1; // owned by pwCore now

	static const pw_stream_events kEvents = [] {
		pw_stream_events e{};
		e.version = PW_VERSION_STREAM_EVENTS;
		e.param_changed = Impl::OnStreamParamChanged;
		e.process = Impl::OnStreamProcess;
		return e;
	}();

	m_impl->pwStream = pw_stream_new(
		m_impl->pwCore, "tachyon-screencast",
		pw_properties_new(
			PW_KEY_MEDIA_TYPE, "Video",
			PW_KEY_MEDIA_CATEGORY, "Capture",
			PW_KEY_MEDIA_ROLE, "Screen",
			nullptr));
	pw_stream_add_listener(m_impl->pwStream, &m_impl->streamListener, &kEvents, m_impl.get());

	uint8_t podBuf[1024];
	spa_pod_builder b = SPA_POD_BUILDER_INIT(podBuf, sizeof(podBuf));
	spa_rectangle defSize = SPA_RECTANGLE(1280, 720);
	spa_rectangle minSize = SPA_RECTANGLE(1, 1);
	spa_rectangle maxSize = SPA_RECTANGLE(7680, 4320);
	const spa_pod* params[1];
	params[0] = reinterpret_cast<const spa_pod*>(spa_pod_builder_add_object(
		&b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
		SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
		SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
		SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(
			4, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRA,
			SPA_VIDEO_FORMAT_RGBx, SPA_VIDEO_FORMAT_RGBA),
		SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&defSize, &minSize, &maxSize)));

	pw_stream_connect(
		m_impl->pwStream, PW_DIRECTION_INPUT, m_nodeId,
		static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS),
		params, 1);

	pw_thread_loop_start(m_impl->pwLoop);
	m_open.store(true);
	if (m_width.load() <= 0 || m_height.load() <= 0) {
		m_width.store(1280);
		m_height.store(720);
	}
	std::fprintf(stderr, "[tachyon-unix] Wayland PipeWire capture active (node=%u, %dx%d)\n",
	             m_nodeId, m_width.load(), m_height.load());
	return true;
}

void WaylandPortalSession::Close()
{
	m_open.store(false);
	if (m_impl->pwLoop)
		pw_thread_loop_stop(m_impl->pwLoop);
	if (m_impl->pwStream) {
		pw_stream_destroy(m_impl->pwStream);
		m_impl->pwStream = nullptr;
	}
	if (m_impl->pwCore) {
		pw_core_disconnect(m_impl->pwCore);
		m_impl->pwCore = nullptr;
	}
	if (m_impl->pwCtx) {
		pw_context_destroy(m_impl->pwCtx);
		m_impl->pwCtx = nullptr;
	}
	if (m_impl->pwLoop) {
		pw_thread_loop_destroy(m_impl->pwLoop);
		m_impl->pwLoop = nullptr;
	}
	if (m_impl->pwFd >= 0) {
		::close(m_impl->pwFd);
		m_impl->pwFd = -1;
	}
	if (m_impl->bus) {
		g_object_unref(m_impl->bus);
		m_impl->bus = nullptr;
	}
	m_impl->sessionHandle.clear();
}

bool WaylandPortalSession::Capture(CaptureFrame& out)
{
	std::lock_guard<std::mutex> lk(m_frameMutex);
	if (m_latestFrame.pixels.empty())
		return false;
	out = m_latestFrame;
	return true;
}

void WaylandPortalSession::PointerMotionAbsolute(double x, double y)
{
	std::lock_guard<std::mutex> lk(m_impl->dbusMutex);
	if (!m_impl->bus || m_impl->sessionHandle.empty())
		return;
	GVariantBuilder opts;
	g_variant_builder_init(&opts, G_VARIANT_TYPE_VARDICT);
	g_dbus_connection_call(
		m_impl->bus, kPortalBusName, kPortalObjPath, kPortalRD,
		"NotifyPointerMotionAbsolute",
		g_variant_new("(oa{sv}udd)", m_impl->sessionHandle.c_str(), &opts, m_nodeId, x, y),
		nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
}

void WaylandPortalSession::PointerButton(int buttonMask)
{
	std::lock_guard<std::mutex> lk(m_impl->dbusMutex);
	if (!m_impl->bus || m_impl->sessionHandle.empty())
		return;

	struct BtnMap { int bit; int32_t code; };
	static const BtnMap kBtns[] = {
		{1, kBtnLeft},
		{2, kBtnMiddle},
		{4, kBtnRight},
	};
	for (const auto& b : kBtns) {
		const bool wasDown = (m_lastButtonMask & b.bit) != 0;
		const bool isDown = (buttonMask & b.bit) != 0;
		if (wasDown != isDown) {
			GVariantBuilder opts;
			g_variant_builder_init(&opts, G_VARIANT_TYPE_VARDICT);
			g_dbus_connection_call(
				m_impl->bus, kPortalBusName, kPortalObjPath, kPortalRD,
				"NotifyPointerButton",
				g_variant_new("(oa{sv}iu)", m_impl->sessionHandle.c_str(), &opts,
				              b.code, isDown ? 1u : 0u),
				nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
		}
	}

	// Wheel up (bit 8) / down (bit 16)
	const int wheelDir = ((buttonMask & 8) && !(m_lastButtonMask & 8)) ? -1
		: (((buttonMask & 16) && !(m_lastButtonMask & 16)) ? 1 : 0);
	if (wheelDir != 0) {
		GVariantBuilder opts;
		g_variant_builder_init(&opts, G_VARIANT_TYPE_VARDICT);
		g_dbus_connection_call(
			m_impl->bus, kPortalBusName, kPortalObjPath, kPortalRD,
			"NotifyPointerAxisDiscrete",
			g_variant_new("(oa{sv}ui)", m_impl->sessionHandle.c_str(), &opts, 0u, wheelDir),
			nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
	}

	m_lastButtonMask = buttonMask;
}

void WaylandPortalSession::KeyboardKeysym(bool down, uint32_t keysym)
{
	std::lock_guard<std::mutex> lk(m_impl->dbusMutex);
	if (!m_impl->bus || m_impl->sessionHandle.empty())
		return;
	GVariantBuilder opts;
	g_variant_builder_init(&opts, G_VARIANT_TYPE_VARDICT);
	g_dbus_connection_call(
		m_impl->bus, kPortalBusName, kPortalObjPath, kPortalRD,
		"NotifyKeyboardKeysym",
		g_variant_new("(oa{sv}iu)", m_impl->sessionHandle.c_str(), &opts,
		              static_cast<int32_t>(keysym), down ? 1u : 0u),
		nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
}

bool WaylandPortalSession::TypeUnicode(const std::string& utf8, bool pressEnter, std::string& errOut)
{
	if (!m_open.load()) {
		errOut = "Wayland portal session not open";
		return false;
	}
	size_t pos = 0;
	while (pos < utf8.size()) {
		uint32_t cp = 0;
		if (!NextUtf8CodePoint(utf8, pos, cp) || cp == 0)
			continue;
		uint32_t ks = (cp == '\n' || cp == '\r') ? kKeysymReturn
			: (cp == '\t') ? kKeysymTab
			: (cp >= 0x20 && cp <= 0x7E) ? cp
			: (cp >= 0xA0 && cp <= 0xFF) ? cp
			: (0x01000000u | cp);
		KeyboardKeysym(true, ks);
		KeyboardKeysym(false, ks);
	}
	if (pressEnter) {
		KeyboardKeysym(true, kKeysymReturn);
		KeyboardKeysym(false, kKeysymReturn);
	}
	return true;
}

} // namespace tachyon

#endif // TACHYON_HAS_WAYLAND
