// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

#ifdef _WIN32

#include "stdhdrs.h"
#include "vncviewer.h"
#include "Exception.h"
#include "VNCviewerApp32.h"
#include "ClientConnection.h"
#include "ClientConnectionExt.h"
#include "CredentialManager.h"
#include "AgentHub.h"
#include "common/AgentClient.h"
#include "common/FileManClient.h"
#include "common/WindowProto.h"
#include "keysymdef.h"

#include <jpeglib.h>
#include <libyuv/scale_argb.h>
#include <shlobj.h>
#include <shellapi.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>

namespace {

constexpr UINT kMsgTrayIcon = WM_APP + 101;
constexpr UINT kMsgOpenConn = WM_APP + 102;
constexpr UINT kMsgCloseConn = WM_APP + 103;
constexpr UINT kMsgShowConn = WM_APP + 104;

constexpr UINT kCmdGlobalPause = 1001;
constexpr UINT kCmdExitHub = 1002;
constexpr UINT kCmdSessionShowBase = 2000;
constexpr UINT kCmdSessionCloseBase = 3000;
constexpr UINT kCmdSessionPauseBase = 4000;

std::wstring Utf8ToWide(const std::string& s)
{
	if (s.empty()) return {};
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
	if (n <= 0) return {};
	std::wstring w(static_cast<size_t>(n), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
	return w;
}

std::string WideToUtf8(const std::wstring& w)
{
	if (w.empty()) return {};
	const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
	if (n <= 0) return {};
	std::string s(static_cast<size_t>(n), '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), &s[0], n, nullptr, nullptr);
	return s;
}

std::string Base64Encode(const uint8_t* data, size_t len)
{
	static const char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	out.reserve(((len + 2) / 3) * 4);
	for (size_t i = 0; i < len; i += 3) {
		const uint32_t b0 = data[i];
		const uint32_t b1 = (i + 1 < len) ? data[i + 1] : 0;
		const uint32_t b2 = (i + 2 < len) ? data[i + 2] : 0;
		const uint32_t t = (b0 << 16) | (b1 << 8) | b2;
		out.push_back(kTable[(t >> 18) & 0x3Fu]);
		out.push_back(kTable[(t >> 12) & 0x3Fu]);
		out.push_back((i + 1 < len) ? kTable[(t >> 6) & 0x3Fu] : '=');
		out.push_back((i + 2 < len) ? kTable[t & 0x3Fu] : '=');
	}
	return out;
}

std::string CurrentIsoTimestamp()
{
	std::time_t now = std::time(nullptr);
	std::tm tmBuf{};
	localtime_s(&tmBuf, &now);
	char buf[32];
	std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d",
		tmBuf.tm_year + 1900, tmBuf.tm_mon + 1, tmBuf.tm_mday,
		tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec);
	return buf;
}

std::wstring GetDataSubDir(const wchar_t* sub)
{
	wchar_t appData[MAX_PATH] = {};
	std::wstring base;
	if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, appData))) {
		base = std::wstring(appData) + L"\\TachyonDesk\\" + sub;
	} else {
		base = sub;
	}
	SHCreateDirectoryExW(nullptr, base.c_str(), nullptr);
	return base;
}

bool EncodeBgraToJpeg(const uint8_t* bgra, int w, int h, int quality, std::vector<uint8_t>& outJpeg)
{
	if (!bgra || w <= 0 || h <= 0)
		return false;
	std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3);
	for (size_t i = 0, n = static_cast<size_t>(w) * h; i < n; ++i) {
		rgb[i * 3 + 0] = bgra[i * 4 + 2]; // R
		rgb[i * 3 + 1] = bgra[i * 4 + 1]; // G
		rgb[i * 3 + 2] = bgra[i * 4 + 0]; // B
	}

	jpeg_compress_struct cinfo{};
	jpeg_error_mgr jerr{};
	cinfo.err = jpeg_std_error(&jerr);
	jpeg_create_compress(&cinfo);

	unsigned char* memBuf = nullptr;
	unsigned long memSize = 0;
	jpeg_mem_dest(&cinfo, &memBuf, &memSize);

	cinfo.image_width = static_cast<JDIMENSION>(w);
	cinfo.image_height = static_cast<JDIMENSION>(h);
	cinfo.input_components = 3;
	cinfo.in_color_space = JCS_RGB;
	jpeg_set_defaults(&cinfo);
	jpeg_set_quality(&cinfo, std::clamp(quality, 10, 100), TRUE);
	jpeg_start_compress(&cinfo, TRUE);

	while (cinfo.next_scanline < cinfo.image_height) {
		JSAMPROW row = &rgb[static_cast<size_t>(cinfo.next_scanline) * w * 3];
		jpeg_write_scanlines(&cinfo, &row, 1);
	}
	jpeg_finish_compress(&cinfo);
	jpeg_destroy_compress(&cinfo);

	if (memBuf && memSize > 0) {
		outJpeg.assign(memBuf, memBuf + memSize);
		free(memBuf);
		return true;
	}
	if (memBuf) free(memBuf);
	return false;
}

std::string Lower(std::string s)
{
	for (char& c : s) {
		if (c >= 'A' && c <= 'Z')
			c = static_cast<char>(c - 'A' + 'a');
	}
	return s;
}

uint8_t ParseShellType(const std::string& s)
{
	const std::string l = Lower(s);
	if (l == "pwsh") return agentproto::kShellPwsh;
	if (l == "cmd") return agentproto::kShellCmd;
	if (l == "raw") return agentproto::kShellRaw;
	return agentproto::kShellPowerShell;
}

CARD32 KeyNameToKeysym(const std::string& name)
{
	const std::string k = Lower(name);
	if (k.size() == 1) {
		const unsigned char c = static_cast<unsigned char>(k[0]);
		if (c >= 0x20 && c <= 0x7E)
			return c;
	}
	if (k == "ctrl" || k == "control" || k == "lctrl") return XK_Control_L;
	if (k == "rctrl") return XK_Control_R;
	if (k == "alt" || k == "lalt") return XK_Alt_L;
	if (k == "ralt") return XK_Alt_R;
	if (k == "shift" || k == "lshift") return XK_Shift_L;
	if (k == "rshift") return XK_Shift_R;
	if (k == "win" || k == "super" || k == "meta" || k == "lwin") return XK_Super_L;
	if (k == "enter" || k == "return") return XK_Return;
	if (k == "tab") return XK_Tab;
	if (k == "esc" || k == "escape") return XK_Escape;
	if (k == "space") return XK_space;
	if (k == "backspace" || k == "bs") return XK_BackSpace;
	if (k == "del" || k == "delete") return XK_Delete;
	if (k == "ins" || k == "insert") return XK_Insert;
	if (k == "home") return XK_Home;
	if (k == "end") return XK_End;
	if (k == "pageup" || k == "pgup") return XK_Page_Up;
	if (k == "pagedown" || k == "pgdn") return XK_Page_Down;
	if (k == "up") return XK_Up;
	if (k == "down") return XK_Down;
	if (k == "left") return XK_Left;
	if (k == "right") return XK_Right;
	if (k == "f1") return XK_F1;
	if (k == "f2") return XK_F2;
	if (k == "f3") return XK_F3;
	if (k == "f4") return XK_F4;
	if (k == "f5") return XK_F5;
	if (k == "f6") return XK_F6;
	if (k == "f7") return XK_F7;
	if (k == "f8") return XK_F8;
	if (k == "f9") return XK_F9;
	if (k == "f10") return XK_F10;
	if (k == "f11") return XK_F11;
	if (k == "f12") return XK_F12;
	return 0;
}

bool IsSensitiveHotkey(const std::vector<std::string>& keys)
{
	bool hasAlt = false, hasCtrl = false, hasWin = false, hasF4 = false, hasDel = false, hasR = false, hasX = false;
	for (const auto& raw : keys) {
		const std::string k = Lower(raw);
		if (k == "alt" || k == "lalt" || k == "ralt") hasAlt = true;
		if (k == "ctrl" || k == "control" || k == "lctrl" || k == "rctrl") hasCtrl = true;
		if (k == "win" || k == "super" || k == "meta" || k == "lwin") hasWin = true;
		if (k == "f4") hasF4 = true;
		if (k == "del" || k == "delete") hasDel = true;
		if (k == "r") hasR = true;
		if (k == "x") hasX = true;
	}
	return (hasAlt && hasF4) || (hasCtrl && hasAlt && hasDel) || (hasWin && (hasR || hasX));
}

std::string GetStringParam(const minijson::Value& p, const char* key, const std::string& def = {})
{
	const auto* v = p.Find(key);
	return (v && v->IsString()) ? v->AsString() : def;
}

int64_t GetIntParam(const minijson::Value& p, const char* key, int64_t def = 0)
{
	const auto* v = p.Find(key);
	return (v && v->IsNumber()) ? v->AsInt(def) : def;
}

bool GetBoolParam(const minijson::Value& p, const char* key, bool def = false)
{
	const auto* v = p.Find(key);
	return (v && v->IsBool()) ? v->AsBool(def) : def;
}

struct OpenConnRequest {
	MachineProfile profile;
	bool headless = true;
	std::string password;
	std::string agentToken;
	ClientConnection* conn = nullptr;
	std::string error;
	HANDLE doneEvent = nullptr;
};

} // namespace

// ---------------- ClientConnection Agent Helpers ----------------

void ClientConnection::SetAgentHidden(bool hidden)
{
	m_agentHidden.store(hidden);
	if (m_hwndMain && IsWindow(m_hwndMain)) {
		if (hidden) {
			ShowWindowAsync(m_hwndMain, SW_HIDE);
		} else {
			ShowWindowAsync(m_hwndMain, SW_SHOWNORMAL);
			SetForegroundWindow(m_hwndMain);
		}
	}
}

bool ClientConnection::CaptureAgentFramebuffer(std::vector<uint8_t>& outBgra, int& outW, int& outH, bool requestFresh)
{
	if (!IsAgentConnected())
		return false;
	if (requestFresh && !m_windowActive.load()) {
		SendFullFramebufferUpdateRequest(true);
		Sleep(180);
	}

	omni_mutex_lock l(m_bitmapdcMutex);
	const int w = m_si.framebufferWidth;
	const int h = m_si.framebufferHeight;
	if (w <= 0 || h <= 0 || !m_DIBbits || m_myFormat.bitsPerPixel != 32)
		return false;
	const size_t bytes = static_cast<size_t>(w) * h * 4;
	outBgra.resize(bytes);
	memcpy(outBgra.data(), m_DIBbits, bytes);
	outW = w;
	outH = h;
	return true;
}

void ClientConnection::SendAgentPointer(int x, int y, int buttonMask)
{
	if (!IsAgentConnected())
		return;
	SendPointerEvent(x, y, buttonMask);
}

void ClientConnection::SendAgentKey(CARD32 key, bool down)
{
	if (!IsAgentConnected())
		return;
	SendKeyEvent(key, down);
}

bool ClientConnection::ListAgentWindows(std::vector<window::Entry>& out, int timeoutMs)
{
	if (!m_ext || !m_ext->ChannelUsable(extmsg::kChWindow))
		return false;
	if (!m_agentListEvent)
		m_agentListEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	ResetEvent(m_agentListEvent);
	m_agentListingWindows.store(true);
	if (!SendWindowMessage(window::kListReq, {})) {
		m_agentListingWindows.store(false);
		return false;
	}
	const DWORD wr = WaitForSingleObject(m_agentListEvent, static_cast<DWORD>(timeoutMs));
	m_agentListingWindows.store(false);
	if (wr != WAIT_OBJECT_0)
		return false;
	omni_mutex_lock l(m_windowMutex);
	out = m_windowList;
	return true;
}

bool ClientConnection::LockAgentWindow(uint64_t hwnd)
{
	if (!m_ext || !m_ext->ChannelUsable(extmsg::kChWindow) || hwnd == 0)
		return false;
	m_windowHandle = hwnd;
	m_windowRequested = true;
	const uint8_t transport = m_videoActive.load() ? window::kTransportVideo : window::kTransportTiles;
	return SendWindowMessage(window::kSelect, window::EncodeSelect(hwnd, transport));
}

void ClientConnection::UnlockAgentWindow()
{
	LeaveWindowMode(true);
}

void ClientConnection::CloseAgentConnection()
{
	m_bKillThread = true;
	if (m_hwndMain && IsWindow(m_hwndMain))
		PostMessage(m_hwndMain, WM_CLOSE, 0, 0);
}

void ClientConnection::NotifyAgentHighlight(int remoteX, int remoteY)
{
	m_agentHlX.store(remoteX);
	m_agentHlY.store(remoteY);
	m_agentHlExpire.store(GetTickCount64() + 900);
	if (m_hwndcn && IsWindow(m_hwndcn) && !m_agentHidden.load())
		InvalidateRect(m_hwndcn, nullptr, FALSE);
}

void ClientConnection::SetAgentHumanOverrideCallback(std::function<void()> cb)
{
	m_onHumanOverride = std::move(cb);
}

void ClientConnection::DrawAgentHighlightOverlay(HDC hdc)
{
	const uint64_t exp = m_agentHlExpire.load();
	if (exp == 0 || GetTickCount64() >= exp)
		return;
	const int rx = m_agentHlX.load();
	const int ry = m_agentHlY.load();
	if (rx < 0 || ry < 0)
		return;

	int cx = rx - m_hScrollPos;
	int cy = ry - m_vScrollPos;
	if (m_opts && m_opts->m_scaling && m_opts->m_scale_den > 0) {
		cx = (rx * m_opts->m_scale_num) / m_opts->m_scale_den - m_hScrollPos;
		cy = (ry * m_opts->m_scale_num) / m_opts->m_scale_den - m_vScrollPos;
	}

	HPEN pen = CreatePen(PS_SOLID, 3, RGB(255, 59, 48));
	HGDIOBJ oldPen = SelectObject(hdc, pen);
	HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
	Ellipse(hdc, cx - 18, cy - 18, cx + 18, cy + 18);
	MoveToEx(hdc, cx - 24, cy, nullptr);
	LineTo(hdc, cx + 24, cy);
	MoveToEx(hdc, cx, cy - 24, nullptr);
	LineTo(hdc, cx, cy + 24);
	SelectObject(hdc, oldBrush);
	SelectObject(hdc, oldPen);
	DeleteObject(pen);
}

// ---------------- AgentHub ----------------

AgentHub::AgentHub(VNCviewerApp32* app)
	: m_app(app)
{
}

AgentHub::~AgentHub()
{
	Stop();
}

bool AgentHub::Start(std::string* errorOut)
{
	if (m_running.load())
		return true;

	const std::string sid = localipc::GetCurrentUserSidString();
	const std::wstring mutexName = L"Local\\TachyonDesk.AgentHub." + Utf8ToWide(sid);
	m_instanceMutex = CreateMutexW(nullptr, TRUE, mutexName.c_str());
	if (!m_instanceMutex) {
		if (errorOut) *errorOut = "CreateMutexW failed";
		return false;
	}
	if (GetLastError() == ERROR_ALREADY_EXISTS) {
		CloseHandle(m_instanceMutex);
		m_instanceMutex = nullptr;
		if (errorOut) *errorOut = "TachyonDesk Agent Hub is already running";
		return false;
	}

	{
		std::lock_guard<std::mutex> lk(m_storeMutex);
		m_store.Load();
	}

	if (!CreateTrayWindow()) {
		CloseHandle(m_instanceMutex);
		m_instanceMutex = nullptr;
		if (errorOut) *errorOut = "failed to create tray window";
		return false;
	}

	const std::wstring pipeName = localipc::DefaultPipeName();
	if (!m_ipc.Start(pipeName,
		[this](const std::string& method, const minijson::Value& params,
		       minijson::Value& resultOut, std::string& errCode, std::string& errMsg) {
			return DispatchRpc(method, params, resultOut, errCode, errMsg);
		}, errorOut)) {
		DestroyTrayWindow();
		CloseHandle(m_instanceMutex);
		m_instanceMutex = nullptr;
		return false;
	}

	m_running = true;
	UpdateTrayTooltip();
	return true;
}

void AgentHub::Stop()
{
	if (!m_running.exchange(false))
		return;
	m_ipc.Stop();

	std::vector<std::shared_ptr<ManagedSession>> sessions;
	{
		std::lock_guard<std::mutex> lk(m_sessionsMutex);
		for (auto& kv : m_sessions)
			sessions.push_back(kv.second);
		m_sessions.clear();
	}
	for (auto& s : sessions) {
		if (s->conn)
			s->conn->CloseAgentConnection();
	}

	DestroyTrayWindow();
	if (m_instanceMutex) {
		CloseHandle(m_instanceMutex);
		m_instanceMutex = nullptr;
	}
}

bool AgentHub::CreateTrayWindow()
{
	WNDCLASSW wc = {};
	wc.lpfnWndProc = TrayWndProc;
	wc.hInstance = m_app ? m_app->m_instance : GetModuleHandleW(nullptr);
	wc.lpszClassName = L"TachyonDeskAgentHubWnd";
	RegisterClassW(&wc);

	m_trayHwnd = CreateWindowExW(
		0, wc.lpszClassName, L"TachyonDesk Agent Hub",
		0, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, this);
	if (!m_trayHwnd)
		return false;

	m_nid = {};
	m_nid.cbSize = sizeof(m_nid);
	m_nid.hWnd = m_trayHwnd;
	m_nid.uID = 1;
	m_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
	m_nid.uCallbackMessage = kMsgTrayIcon;
	m_nid.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(IDR_TRAY));
	if (!m_nid.hIcon)
		m_nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
	wcsncpy_s(m_nid.szTip, L"TachyonDesk Agent Hub", _TRUNCATE);
	m_trayAdded = Shell_NotifyIconW(NIM_ADD, &m_nid) != FALSE;
	return true;
}

void AgentHub::DestroyTrayWindow()
{
	if (m_trayAdded) {
		Shell_NotifyIconW(NIM_DELETE, &m_nid);
		m_trayAdded = false;
	}
	if (m_trayHwnd) {
		DestroyWindow(m_trayHwnd);
		m_trayHwnd = nullptr;
	}
}

void AgentHub::UpdateTrayTooltip()
{
	if (!m_trayAdded)
		return;
	size_t count = 0;
	size_t pausedCount = 0;
	{
		std::lock_guard<std::mutex> lk(m_sessionsMutex);
		count = m_sessions.size();
		for (const auto& kv : m_sessions) {
			if (kv.second && kv.second->paused)
				++pausedCount;
		}
	}
	std::wstring tip = L"TachyonDesk Agent Hub (" + std::to_wstring(count) + L" session(s))";
	if (m_globalPaused.load())
		tip += L" [PAUSED]";
	else if (pausedCount > 0)
		tip += L" [" + std::to_wstring(pausedCount) + L" paused]";
	wcsncpy_s(m_nid.szTip, tip.c_str(), _TRUNCATE);
	Shell_NotifyIconW(NIM_MODIFY, &m_nid);
}

void AgentHub::ShowTrayMenu()
{
	HMENU menu = CreatePopupMenu();
	if (!menu) return;

	std::vector<std::shared_ptr<ManagedSession>> list;
	{
		std::lock_guard<std::mutex> lk(m_sessionsMutex);
		for (auto& kv : m_sessions)
			list.push_back(kv.second);
	}

	if (list.empty()) {
		AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"(No active remote sessions)");
	} else {
		for (size_t i = 0; i < list.size() && i < 50; ++i) {
			const auto& s = list[i];
			const std::wstring name = Utf8ToWide(s->alias.empty() ? s->sessionId : s->alias);
			const std::wstring label = name +
				(s->paused ? L" [PAUSED]" : L"") +
				(s->conn && !s->conn->IsAgentHidden() ? L" [Hide Window]" : L" [Show Window]");
			AppendMenuW(menu, MF_STRING, kCmdSessionShowBase + i, label.c_str());
			const std::wstring pauseLabel = s->paused
				? (L"  Resume AI: " + name)
				: (L"  Pause AI: " + name);
			AppendMenuW(menu, MF_STRING, kCmdSessionPauseBase + i, pauseLabel.c_str());
			const std::wstring closeLabel = L"  Disconnect " + name;
			AppendMenuW(menu, MF_STRING, kCmdSessionCloseBase + i, closeLabel.c_str());
		}
	}

	AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
	AppendMenuW(menu, MF_STRING, kCmdGlobalPause,
		m_globalPaused.load() ? L"Resume All AI Agent Operations" : L"Emergency Pause All AI Operations");
	AppendMenuW(menu, MF_STRING, kCmdExitHub, L"Exit TachyonDesk Agent Hub");

	POINT pt{};
	GetCursorPos(&pt);
	SetForegroundWindow(m_trayHwnd);
	const UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, m_trayHwnd, nullptr);
	DestroyMenu(menu);

	if (cmd == kCmdGlobalPause) {
		m_globalPaused.store(!m_globalPaused.load());
		UpdateTrayTooltip();
	} else if (cmd == kCmdExitHub) {
		PostQuitMessage(0);
	} else if (cmd >= kCmdSessionShowBase && cmd < kCmdSessionShowBase + list.size()) {
		auto& s = list[cmd - kCmdSessionShowBase];
		if (s->conn)
			s->conn->SetAgentHidden(!s->conn->IsAgentHidden());
	} else if (cmd >= kCmdSessionPauseBase && cmd < kCmdSessionPauseBase + list.size()) {
		auto& s = list[cmd - kCmdSessionPauseBase];
		s->paused = !s->paused;
		UpdateTrayTooltip();
	} else if (cmd >= kCmdSessionCloseBase && cmd < kCmdSessionCloseBase + list.size()) {
		auto& s = list[cmd - kCmdSessionCloseBase];
		if (s->conn)
			s->conn->CloseAgentConnection();
		std::lock_guard<std::mutex> lk(m_sessionsMutex);
		m_sessions.erase(s->sessionId);
		UpdateTrayTooltip();
	}
}

LRESULT CALLBACK AgentHub::TrayWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	AgentHub* self = reinterpret_cast<AgentHub*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
	if (msg == WM_NCCREATE) {
		auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
		self = static_cast<AgentHub*>(cs->lpCreateParams);
		SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
		return TRUE;
	}
	if (!self)
		return DefWindowProcW(hwnd, msg, wp, lp);

	if (msg == kMsgTrayIcon && (lp == WM_RBUTTONUP || lp == WM_LBUTTONDBLCLK)) {
		self->ShowTrayMenu();
		return 0;
	}
	if (msg == kMsgOpenConn) {
		auto* req = reinterpret_cast<OpenConnRequest*>(lp);
		try {
			std::wstring hostW;
			int port = req->profile.port > 0 ? req->profile.port : 5701;
			if (!req->profile.repeater.empty()) {
				hostW = Utf8ToWide(req->profile.repeaterId);
			} else {
				hostW = Utf8ToWide(req->profile.host);
			}
			ClientConnection* pcc = new ClientConnection(self->m_app, const_cast<LPTSTR>(hostW.c_str()), port);
			pcc->m_optsCopy = self->m_app->m_options;
			pcc->m_optsCopy.m_agentMode = req->headless;
			pcc->m_optsCopy.m_NoStatus = true;
			pcc->m_optsCopy.m_NoHotKeys = true;
			pcc->m_optsCopy.m_fExitCheck = false;
			pcc->m_optsCopy.m_DisableClipboard = true;
			if (!req->profile.repeater.empty()) {
				pcc->m_optsCopy.m_connectionType = REPEATER_SERVER;
				const size_t colon = req->profile.repeater.rfind(':');
				const std::string rh = colon != std::string::npos ? req->profile.repeater.substr(0, colon) : req->profile.repeater;
				const int rp = colon != std::string::npos ? std::stoi(req->profile.repeater.substr(colon + 1)) : 5901;
				wcsncpy_s(pcc->m_optsCopy.m_proxyhost, Utf8ToWide(rh).c_str(), _TRUNCATE);
				pcc->m_optsCopy.m_proxyport = rp;
			}
			if (req->profile.encryption == "tls")
				pcc->m_optsCopy.m_fRequireEncryption = true;
			if (!req->password.empty())
				strncpy_s(pcc->m_optsCopy.m_clearPassword, req->password.c_str(), _TRUNCATE);
			pcc->m_opts = &pcc->m_optsCopy;
			if (pcc->ExtChannel() && pcc->ExtChannel()->Agent() && !req->agentToken.empty())
				pcc->ExtChannel()->Agent()->SetAgentToken(req->agentToken);
			pcc->Run();
			req->conn = pcc;
		} catch (Exception& e) {
			req->error = WideToUtf8(e.GetInfo() ? e.GetInfo() : L"connection exception");
		} catch (...) {
			req->error = "unknown connection error";
		}
		if (req->doneEvent)
			SetEvent(req->doneEvent);
		return 0;
	}
	if (msg == kMsgCloseConn) {
		auto* pcc = reinterpret_cast<ClientConnection*>(lp);
		if (pcc)
			pcc->CloseAgentConnection();
		return 0;
	}
	if (msg == kMsgShowConn) {
		auto* pcc = reinterpret_cast<ClientConnection*>(lp);
		if (pcc)
			pcc->SetAgentHidden(wp == 0);
		return 0;
	}
	return DefWindowProcW(hwnd, msg, wp, lp);
}

void AgentHub::WriteAudit(const std::string& sessionId, const std::string& alias,
                          const std::string& method, const std::string& approvalResult,
                          const std::string& status, uint64_t durationMs)
{
	std::lock_guard<std::mutex> lk(m_auditMutex);
	const std::wstring dir = GetDataSubDir(L"logs");
	const std::wstring path = dir + L"\\agent-hub-audit.jsonl";
	std::ofstream ofs(path, std::ios::app | std::ios::binary);
	if (!ofs) return;
	minijson::Value rec = minijson::Value::MakeObject();
	rec.Set("ts", CurrentIsoTimestamp());
	rec.Set("session_id", sessionId);
	rec.Set("alias", alias);
	rec.Set("method", method);
	rec.Set("approval", approvalResult);
	rec.Set("status", status);
	rec.Set("duration_ms", static_cast<int64_t>(durationMs));
	const std::string line = rec.Dump() + "\n";
	ofs.write(line.data(), static_cast<std::streamsize>(line.size()));
}

bool AgentHub::CheckApproval(const std::shared_ptr<ManagedSession>& sess,
                             const std::string& method,
                             const std::string& category,
                             const std::string& summary,
                             std::string& errCode,
                             std::string& errMsg)
{
	if (m_globalPaused.load() || sess->paused) {
		errCode = "paused_by_human";
		errMsg = "AI operations are currently paused by user";
		return false;
	}
	if (sess->approvalPolicy == "auto")
		return true;

	bool needsPrompt = false;
	if (sess->approvalPolicy == "step_by_step") {
		needsPrompt = true;
	} else {
		// confirm_dangerous (default)
		needsPrompt = (category == "shell" || category == "file_delete" ||
			category == "file_overwrite" || category == "window_close" || category == "sensitive_hotkey");
	}
	if (!needsPrompt)
		return true;

	{
		std::lock_guard<std::mutex> lk(m_sessionsMutex);
		if (sess->allowedCategories.count(category) > 0)
			return true;
	}

	const std::wstring title = L"TachyonDesk AI Agent Approval";
	const std::wstring body =
		L"Machine: " + Utf8ToWide(sess->alias.empty() ? sess->sessionId : sess->alias) + L"\n" +
		L"Action: " + Utf8ToWide(method) + L"\n\n" +
		Utf8ToWide(summary) + L"\n\n" +
		L"[Yes] Allow once    [No] Deny    [Cancel] Allow '" + Utf8ToWide(category) + L"' for this session";

	const int choice = MessageBoxW(nullptr, body.c_str(), title.c_str(),
		MB_YESNOCANCEL | MB_ICONWARNING | MB_SETFOREGROUND | MB_TOPMOST);
	if (choice == IDYES) {
		return true;
	}
	if (choice == IDCANCEL) {
		std::lock_guard<std::mutex> lk(m_sessionsMutex);
		sess->allowedCategories.insert(category);
		return true;
	}
	errCode = "denied_by_user";
	errMsg = "operation denied by user in approval dialog";
	return false;
}

std::shared_ptr<AgentHub::ManagedSession> AgentHub::OpenSessionInternal(
	const std::string& target, bool headless, std::string& errCode, std::string& errMsg)
{
	MachineProfile profile;
	bool fromStore = false;
	{
		std::lock_guard<std::mutex> lk(m_storeMutex);
		m_store.Load();
		fromStore = m_store.Get(target, profile);
	}
	if (!fromStore) {
		// Allow direct "host:port" or "host" as ad-hoc target.
		const size_t colon = target.rfind(':');
		if (colon != std::string::npos) {
			profile.host = target.substr(0, colon);
			try { profile.port = std::stoi(target.substr(colon + 1)); } catch (...) { profile.port = 5701; }
		} else {
			profile.host = target;
			profile.port = 5701;
		}
		profile.alias = target;
		profile.approval = "confirm_dangerous";
	}

	// Read secrets from Windows Credential Manager (never exposed to AI).
	char pwBuf[256] = {};
	char tokBuf[512] = {};
	const std::wstring aliasW = Utf8ToWide(profile.alias);
	const std::wstring hostW = Utf8ToWide(profile.host);
	if (!CredentialManager::ReadMachinePassword(aliasW.c_str(), pwBuf, sizeof(pwBuf)) && !hostW.empty()) {
		CredentialManager::ReadVncPassword(hostW.c_str(), profile.port, pwBuf, sizeof(pwBuf));
	}
	CredentialManager::ReadAgentToken(aliasW.c_str(), tokBuf, sizeof(tokBuf));

	OpenConnRequest req;
	req.profile = profile;
	req.headless = headless;
	req.password = pwBuf;
	req.agentToken = tokBuf;
	req.doneEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	PostMessageW(m_trayHwnd, kMsgOpenConn, 0, reinterpret_cast<LPARAM>(&req));
	WaitForSingleObject(req.doneEvent, 15000);
	CloseHandle(req.doneEvent);

	if (!req.conn) {
		errCode = "not_connected";
		errMsg = req.error.empty() ? "failed to open connection" : req.error;
		return nullptr;
	}

	// Wait briefly for worker thread startup, RFB handshake & ExtChannel negotiation.
	// Note: ClientConnection::Run() starts the worker thread asynchronously and
	// m_running is only set to true inside run_undetached(), so during startup we
	// must check IsAgentClosed() rather than !IsAgentConnected().
	const ULONGLONG deadline = GetTickCount64() + 12000;
	while (GetTickCount64() < deadline) {
		if (req.conn->IsAgentClosed()) {
			errCode = "not_connected";
			errMsg = "connection closed during handshake";
			return nullptr;
		}
		if (req.conn->IsAgentConnected() &&
			req.conn->ExtChannel() && req.conn->ExtChannel()->IsNegotiated())
			break;
		Sleep(50);
	}

	if (!req.conn->IsAgentConnected()) {
		if (!req.conn->IsAgentClosed())
			PostMessageW(m_trayHwnd, kMsgCloseConn, 0, reinterpret_cast<LPARAM>(req.conn));
		errCode = "not_connected";
		errMsg = "connection closed during handshake";
		return nullptr;
	}

	if (req.conn->ExtChannel() && req.conn->ExtChannel()->ChannelUsable(extmsg::kChAgent)) {
		std::string authErr;
		req.conn->ExtChannel()->Agent()->WaitReady(5000, &authErr);
	}

	auto sess = std::make_shared<ManagedSession>();
	{
		std::lock_guard<std::mutex> lk(m_sessionsMutex);
		sess->sessionId = "s" + std::to_string(m_nextSessionSeq++);
		sess->alias = profile.alias;
		sess->targetDesc = !profile.repeater.empty()
			? (profile.repeater + " (" + profile.repeaterId + ")")
			: (profile.host + ":" + std::to_string(profile.port));
		sess->approvalPolicy = profile.approval.empty() ? "confirm_dangerous" : profile.approval;
		sess->conn = req.conn;
		std::weak_ptr<ManagedSession> weakSess = sess;
		req.conn->SetAgentHumanOverrideCallback([this, weakSess]() {
			if (auto s = weakSess.lock()) {
				if (!s->paused) {
					s->paused = true;
					UpdateTrayTooltip();
				}
			}
		});
		m_sessions[sess->sessionId] = sess;
	}
	UpdateTrayTooltip();
	return sess;
}

std::shared_ptr<AgentHub::ManagedSession> AgentHub::ResolveSession(
	const minijson::Value& params, bool autoOpen, std::string& errCode, std::string& errMsg)
{
	const std::string key = GetStringParam(params, "session",
		GetStringParam(params, "machine", GetStringParam(params, "target")));
	if (key.empty()) {
		errCode = "invalid_argument";
		errMsg = "missing 'session' (or 'machine') parameter";
		return nullptr;
	}

	{
		std::lock_guard<std::mutex> lk(m_sessionsMutex);
		auto it = m_sessions.find(key);
		if (it != m_sessions.end() && it->second->conn && it->second->conn->IsAgentConnected())
			return it->second;
		for (auto& kv : m_sessions) {
			if (kv.second->alias == key && kv.second->conn && kv.second->conn->IsAgentConnected())
				return kv.second;
		}
	}

	if (autoOpen)
		return OpenSessionInternal(key, true, errCode, errMsg);

	errCode = "not_connected";
	errMsg = "session not found: " + key;
	return nullptr;
}

bool AgentHub::DispatchRpc(const std::string& method, const minijson::Value& params,
                           minijson::Value& resultOut, std::string& errCode, std::string& errMsg)
{
	const auto t0 = std::chrono::steady_clock::now();
	bool ok = false;

	if (method == "hub.status") ok = HandleHubStatus(resultOut);
	else if (method == "hub.stop") {
		resultOut.Set("stopping", true);
		PostMessageW(m_trayHwnd, WM_CLOSE, 0, 0);
		PostQuitMessage(0);
		ok = true;
	}
	else if (method == "machine.list") ok = HandleMachineList(resultOut);
	else if (method == "machine.add") ok = HandleMachineAdd(params, resultOut, errCode, errMsg);
	else if (method == "machine.remove") ok = HandleMachineRemove(params, resultOut, errCode, errMsg);
	else if (method == "session.open") ok = HandleSessionOpen(params, resultOut, errCode, errMsg);
	else if (method == "session.close") ok = HandleSessionClose(params, resultOut, errCode, errMsg);
	else if (method == "session.list") ok = HandleSessionList(resultOut);
	else if (method == "session.status") ok = HandleSessionStatus(params, resultOut, errCode, errMsg);
	else if (method == "session.show") ok = HandleSessionShowHide(params, true, resultOut, errCode, errMsg);
	else if (method == "session.hide") ok = HandleSessionShowHide(params, false, resultOut, errCode, errMsg);
	else if (method == "session.pause") ok = HandleSessionPauseResume(params, true, resultOut, errCode, errMsg);
	else if (method == "session.resume") ok = HandleSessionPauseResume(params, false, resultOut, errCode, errMsg);
	else if (method == "shell.exec") ok = HandleShellExec(params, resultOut, errCode, errMsg);
	else if (method == "shell.start") ok = HandleShellStart(params, resultOut, errCode, errMsg);
	else if (method == "shell.poll") ok = HandleShellPoll(params, resultOut, errCode, errMsg);
	else if (method == "shell.write") ok = HandleShellWrite(params, resultOut, errCode, errMsg);
	else if (method == "shell.kill") ok = HandleShellKill(params, resultOut, errCode, errMsg);
	else if (method == "shell.list") ok = HandleShellList(params, resultOut, errCode, errMsg);
	else if (method == "file.roots") ok = HandleFileRoots(params, resultOut, errCode, errMsg);
	else if (method == "file.list") ok = HandleFileList(params, resultOut, errCode, errMsg);
	else if (method == "file.stat") ok = HandleFileStat(params, resultOut, errCode, errMsg);
	else if (method == "file.read") ok = HandleFileRead(params, resultOut, errCode, errMsg);
	else if (method == "file.write") ok = HandleFileWrite(params, resultOut, errCode, errMsg);
	else if (method == "file.mkdir") ok = HandleFileMkDir(params, resultOut, errCode, errMsg);
	else if (method == "file.rename") ok = HandleFileRename(params, resultOut, errCode, errMsg);
	else if (method == "file.delete") ok = HandleFileDelete(params, resultOut, errCode, errMsg);
	else if (method == "file.upload") ok = HandleFileUpload(params, resultOut, errCode, errMsg);
	else if (method == "file.download") ok = HandleFileDownload(params, resultOut, errCode, errMsg);
	else if (method == "gui.screenshot") ok = HandleGuiScreenshot(params, resultOut, errCode, errMsg);
	else if (method == "gui.windows") ok = HandleGuiWindows(params, resultOut, errCode, errMsg);
	else if (method == "gui.lock_window") ok = HandleGuiLockWindow(params, true, resultOut, errCode, errMsg);
	else if (method == "gui.unlock_window") ok = HandleGuiLockWindow(params, false, resultOut, errCode, errMsg);
	else if (method == "gui.window_action") ok = HandleGuiWindowAction(params, resultOut, errCode, errMsg);
	else if (method == "gui.click") ok = HandleGuiClick(params, resultOut, errCode, errMsg);
	else if (method == "gui.move") ok = HandleGuiMove(params, resultOut, errCode, errMsg);
	else if (method == "gui.drag") ok = HandleGuiDrag(params, resultOut, errCode, errMsg);
	else if (method == "gui.scroll") ok = HandleGuiScroll(params, resultOut, errCode, errMsg);
	else if (method == "gui.hotkey") ok = HandleGuiHotkey(params, resultOut, errCode, errMsg);
	else if (method == "gui.type") ok = HandleGuiType(params, resultOut, errCode, errMsg);
	else if (method == "gui.ui_tree") ok = HandleGuiUiTree(params, resultOut, errCode, errMsg);
	else if (method == "gui.wait") ok = HandleGuiWait(params, resultOut, errCode, errMsg);
	else if (method == "clipboard.get") ok = HandleClipboardGet(params, resultOut, errCode, errMsg);
	else if (method == "clipboard.set") ok = HandleClipboardSet(params, resultOut, errCode, errMsg);
	else {
		errCode = "method_not_found";
		errMsg = "unknown method: " + method;
		ok = false;
	}

	const uint64_t ms = static_cast<uint64_t>(
		std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now() - t0).count());
	WriteAudit(GetStringParam(params, "session"), GetStringParam(params, "machine"),
		method, ok ? "allowed" : errCode, ok ? "ok" : "error", ms);
	return ok;
}

bool AgentHub::HandleHubStatus(minijson::Value& out)
{
	out.Set("running", true);
	out.Set("pid", static_cast<int64_t>(GetCurrentProcessId()));
	out.Set("global_paused", m_globalPaused.load());
	out.Set("pipe", WideToUtf8(localipc::DefaultPipeName()));
	std::lock_guard<std::mutex> lk(m_sessionsMutex);
	out.Set("session_count", static_cast<int64_t>(m_sessions.size()));
	return true;
}

bool AgentHub::HandleMachineList(minijson::Value& out)
{
	std::vector<MachineProfile> machines;
	{
		std::lock_guard<std::mutex> lk(m_storeMutex);
		m_store.Load();
		machines = m_store.List();
	}
	minijson::Value arr = minijson::Value::MakeArray();
	std::lock_guard<std::mutex> lk(m_sessionsMutex);
	for (const auto& m : machines) {
		minijson::Value item = minijson::Value::MakeObject();
		item.Set("alias", m.alias);
		item.Set("host", m.host);
		item.Set("port", m.port);
		item.Set("repeater", m.repeater);
		item.Set("repeater_id", m.repeaterId);
		item.Set("encryption", m.encryption);
		item.Set("description", m.description);
		item.Set("approval", m.approval);
		minijson::Value tags = minijson::Value::MakeArray();
		for (const auto& t : m.tags) tags.Push(t);
		item.Set("tags", std::move(tags));
		std::string activeSess;
		for (const auto& kv : m_sessions) {
			if (kv.second->alias == m.alias && kv.second->conn && kv.second->conn->IsAgentConnected()) {
				activeSess = kv.first;
				break;
			}
		}
		item.Set("connected", !activeSess.empty());
		if (!activeSess.empty())
			item.Set("session_id", activeSess);
		arr.Push(std::move(item));
	}
	out.Set("machines", std::move(arr));
	return true;
}

bool AgentHub::HandleMachineAdd(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	MachineProfile m;
	m.alias = GetStringParam(p, "alias");
	if (!MachineStore::IsValidAlias(m.alias)) {
		ec = "invalid_argument";
		em = "invalid machine alias (use letters, digits, '-', '_', '.')";
		return false;
	}
	m.host = GetStringParam(p, "host");
	m.port = static_cast<int>(GetIntParam(p, "port", 5701));
	m.repeater = GetStringParam(p, "repeater");
	m.repeaterId = GetStringParam(p, "repeater_id");
	m.encryption = GetStringParam(p, "encryption", "tls");
	m.description = GetStringParam(p, "description");
	m.approval = GetStringParam(p, "approval", "confirm_dangerous");
	m.defaultCwd = GetStringParam(p, "default_cwd");
	m.defaultShell = GetStringParam(p, "default_shell", "powershell");
	if (const auto* tv = p.Find("tags"); tv && tv->IsArray()) {
		for (const auto& e : tv->AsArray()) {
			if (e.IsString()) m.tags.push_back(e.AsString());
		}
	}
	if (m.host.empty() && m.repeater.empty()) {
		ec = "invalid_argument";
		em = "either 'host' or 'repeater' must be specified";
		return false;
	}
	std::lock_guard<std::mutex> lk(m_storeMutex);
	m_store.Load();
	m_store.Upsert(m);
	if (!m_store.Save()) {
		ec = "internal_error";
		em = "failed to save machines.ini";
		return false;
	}
	out.Set("alias", m.alias);
	out.Set("saved", true);
	return true;
}

bool AgentHub::HandleMachineRemove(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	const std::string alias = GetStringParam(p, "alias");
	std::lock_guard<std::mutex> lk(m_storeMutex);
	m_store.Load();
	if (!m_store.Remove(alias)) {
		ec = "machine_not_found";
		em = "machine not found: " + alias;
		return false;
	}
	m_store.Save();
	out.Set("removed", true);
	return true;
}

bool AgentHub::HandleSessionOpen(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	const std::string target = GetStringParam(p, "target", GetStringParam(p, "machine"));
	if (target.empty()) {
		ec = "invalid_argument";
		em = "missing 'target' or 'machine'";
		return false;
	}
	const bool headless = GetBoolParam(p, "headless", true);
	auto sess = OpenSessionInternal(target, headless, ec, em);
	if (!sess) return false;

	out.Set("session_id", sess->sessionId);
	out.Set("alias", sess->alias);
	out.Set("approval_policy", sess->approvalPolicy);
	out.Set("desktop_width", sess->conn->DesktopWidth());
	out.Set("desktop_height", sess->conn->DesktopHeight());
	if (sess->conn->ExtChannel()) {
		out.Set("ext_channels", static_cast<int64_t>(sess->conn->ExtChannel()->NegotiatedMask()));
		const auto info = sess->conn->ExtChannel()->Agent()->GetRemoteInfo();
		out.Set("agent_authenticated", info.authenticated);
		out.Set("agent_caps", static_cast<int64_t>(info.effectiveCaps));
		out.Set("hostname", info.hostname);
		out.Set("os_version", info.osVersion);
		out.Set("desktop_user", info.desktopUser);
	}
	return true;
}

bool AgentHub::HandleSessionClose(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, false, ec, em);
	if (!sess) return false;
	PostMessageW(m_trayHwnd, kMsgCloseConn, 0, reinterpret_cast<LPARAM>(sess->conn));
	{
		std::lock_guard<std::mutex> lk(m_sessionsMutex);
		m_sessions.erase(sess->sessionId);
	}
	UpdateTrayTooltip();
	out.Set("closed", true);
	return true;
}

bool AgentHub::HandleSessionList(minijson::Value& out)
{
	minijson::Value arr = minijson::Value::MakeArray();
	std::lock_guard<std::mutex> lk(m_sessionsMutex);
	for (const auto& kv : m_sessions) {
		const auto& s = kv.second;
		minijson::Value item = minijson::Value::MakeObject();
		item.Set("session_id", s->sessionId);
		item.Set("alias", s->alias);
		item.Set("target", s->targetDesc);
		item.Set("connected", s->conn && s->conn->IsAgentConnected());
		item.Set("visible", s->conn && !s->conn->IsAgentHidden());
		item.Set("paused", s->paused || m_globalPaused.load());
		item.Set("approval_policy", s->approvalPolicy);
		arr.Push(std::move(item));
	}
	out.Set("sessions", std::move(arr));
	return true;
}

bool AgentHub::HandleSessionStatus(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, false, ec, em);
	if (!sess) return false;
	out.Set("session_id", sess->sessionId);
	out.Set("alias", sess->alias);
	out.Set("connected", sess->conn->IsAgentConnected());
	out.Set("visible", !sess->conn->IsAgentHidden());
	out.Set("paused", sess->paused || m_globalPaused.load());
	out.Set("desktop_width", sess->conn->DesktopWidth());
	out.Set("desktop_height", sess->conn->DesktopHeight());
	out.Set("window_locked", sess->conn->IsWindowLocked());
	if (sess->conn->ExtChannel()) {
		out.Set("rtt_us", static_cast<int64_t>(sess->conn->ExtChannel()->RttMicros()));
		const auto info = sess->conn->ExtChannel()->Agent()->GetRemoteInfo();
		out.Set("agent_authenticated", info.authenticated);
		out.Set("agent_caps", static_cast<int64_t>(info.effectiveCaps));
		out.Set("hostname", info.hostname);
		out.Set("desktop_user", info.desktopUser);
	}
	return true;
}

bool AgentHub::HandleSessionShowHide(const minijson::Value& p, bool show, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, false, ec, em);
	if (!sess) return false;
	PostMessageW(m_trayHwnd, kMsgShowConn, show ? 1 : 0, reinterpret_cast<LPARAM>(sess->conn));
	out.Set("visible", show);
	return true;
}

bool AgentHub::HandleSessionPauseResume(const minijson::Value& p, bool pause, minijson::Value& out, std::string& ec, std::string& em)
{
	const std::string key = GetStringParam(p, "session", GetStringParam(p, "machine"));
	if (key.empty()) {
		m_globalPaused.store(pause);
		UpdateTrayTooltip();
		out.Set("global_paused", pause);
		return true;
	}
	auto sess = ResolveSession(p, false, ec, em);
	if (!sess) return false;
	sess->paused = pause;
	out.Set("paused", pause);
	return true;
}

bool AgentHub::HandleShellExec(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	const std::string cmd = GetStringParam(p, "command");
	if (cmd.empty()) { ec = "invalid_argument"; em = "missing 'command'"; return false; }
	if (!CheckApproval(sess, "shell.exec", "shell", "Command: " + cmd, ec, em)) return false;

	auto* agent = sess->conn->ExtChannel() ? sess->conn->ExtChannel()->Agent() : nullptr;
	if (!agent || !sess->conn->ExtChannel()->ChannelUsable(extmsg::kChAgent)) {
		ec = "capability_disabled";
		em = "server does not have [agent] AgentEnabled=1";
		return false;
	}
	const auto res = agent->ExecShell(
		cmd,
		ParseShellType(GetStringParam(p, "shell", "powershell")),
		GetStringParam(p, "cwd"),
		static_cast<int>(GetIntParam(p, "timeout_ms", 30000)),
		static_cast<uint32_t>(GetIntParam(p, "max_output_bytes", 0)),
		GetBoolParam(p, "merge_stderr", false));
	if (!res.Ok()) {
		ec = agentproto::StatusName(res.status);
		em = res.message;
		return false;
	}
	out.Set("job_id", static_cast<int64_t>(res.jobId));
	out.Set("pid", static_cast<int64_t>(res.pid));
	out.Set("exit_code", static_cast<int64_t>(res.exitCode));
	out.Set("timed_out", res.timedOut);
	out.Set("truncated", res.truncated);
	out.Set("duration_ms", static_cast<int64_t>(res.durationMs));
	out.Set("stdout", res.stdoutText);
	out.Set("stderr", res.stderrText);
	return true;
}

bool AgentHub::HandleShellStart(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	const std::string cmd = GetStringParam(p, "command");
	if (cmd.empty()) { ec = "invalid_argument"; em = "missing 'command'"; return false; }
	if (!CheckApproval(sess, "shell.start", "shell", "Background command: " + cmd, ec, em)) return false;

	auto* agent = sess->conn->ExtChannel() ? sess->conn->ExtChannel()->Agent() : nullptr;
	if (!agent || !sess->conn->ExtChannel()->ChannelUsable(extmsg::kChAgent)) {
		ec = "capability_disabled"; em = "agent channel not enabled on server"; return false;
	}
	const auto res = agent->StartShell(
		cmd, ParseShellType(GetStringParam(p, "shell", "powershell")),
		GetStringParam(p, "cwd"), static_cast<uint32_t>(GetIntParam(p, "max_output_bytes", 0)),
		GetBoolParam(p, "merge_stderr", false));
	if (!res.Ok()) { ec = agentproto::StatusName(res.status); em = res.message; return false; }
	out.Set("job_id", static_cast<int64_t>(res.jobId));
	out.Set("pid", static_cast<int64_t>(res.pid));
	return true;
}

bool AgentHub::HandleShellPoll(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, false, ec, em);
	if (!sess) return false;
	auto* agent = sess->conn->ExtChannel()->Agent();
	const auto res = agent->PollShell(
		static_cast<uint32_t>(GetIntParam(p, "job_id", 0)),
		static_cast<int>(GetIntParam(p, "wait_ms", 0)));
	if (!res.Ok()) { ec = agentproto::StatusName(res.status); em = res.message; return false; }
	out.Set("running", res.running);
	out.Set("exit_code", static_cast<int64_t>(res.exitCode));
	out.Set("truncated", res.truncated);
	out.Set("stdout_delta", res.stdoutDelta);
	out.Set("stderr_delta", res.stderrDelta);
	return true;
}

bool AgentHub::HandleShellWrite(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, false, ec, em);
	if (!sess) return false;
	const auto res = sess->conn->ExtChannel()->Agent()->WriteShell(
		static_cast<uint32_t>(GetIntParam(p, "job_id", 0)),
		GetStringParam(p, "data"), GetBoolParam(p, "eof", false));
	if (!res.Ok()) { ec = agentproto::StatusName(res.status); em = res.message; return false; }
	out.Set("ok", true);
	return true;
}

bool AgentHub::HandleShellKill(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, false, ec, em);
	if (!sess) return false;
	const auto res = sess->conn->ExtChannel()->Agent()->KillShell(
		static_cast<uint32_t>(GetIntParam(p, "job_id", 0)));
	if (!res.Ok()) { ec = agentproto::StatusName(res.status); em = res.message; return false; }
	out.Set("ok", true);
	return true;
}

bool AgentHub::HandleShellList(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, false, ec, em);
	if (!sess) return false;
	const auto list = sess->conn->ExtChannel()->Agent()->ListShells();
	minijson::Value arr = minijson::Value::MakeArray();
	for (const auto& j : list) {
		minijson::Value item = minijson::Value::MakeObject();
		item.Set("job_id", static_cast<int64_t>(j.jobId));
		item.Set("pid", static_cast<int64_t>(j.pid));
		item.Set("running", j.running);
		item.Set("exit_code", static_cast<int64_t>(j.exitCode));
		item.Set("command", j.command);
		arr.Push(std::move(item));
	}
	out.Set("jobs", std::move(arr));
	return true;
}

// ---------------- File operations (reuse kChFiles / FileManClient) ----------------

bool AgentHub::HandleFileRoots(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	auto* fm = sess->conn->ExtChannel()->Files();
	if (!fm || !fm->Connected()) { ec = "capability_disabled"; em = "file channel unavailable"; return false; }
	std::vector<fileman::Root> roots;
	HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	fileman::Result fres;
	fm->Roots([&](const fileman::Result& r, std::vector<fileman::Root>& list) {
		fres = r;
		roots.swap(list);
		SetEvent(ev);
	});
	WaitForSingleObject(ev, 15000);
	CloseHandle(ev);
	if (!fres.Ok()) { ec = "path_error"; em = fres.Describe(); return false; }
	minijson::Value arr = minijson::Value::MakeArray();
	for (const auto& r : roots) {
		minijson::Value item = minijson::Value::MakeObject();
		item.Set("path", r.path);
		item.Set("label", r.label);
		item.Set("type", static_cast<int64_t>(r.type));
		item.Set("total_bytes", static_cast<int64_t>(r.totalBytes));
		item.Set("free_bytes", static_cast<int64_t>(r.freeBytes));
		arr.Push(std::move(item));
	}
	out.Set("roots", std::move(arr));
	return true;
}

bool AgentHub::HandleFileList(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	auto* fm = sess->conn->ExtChannel()->Files();
	if (!fm || !fm->Connected()) { ec = "capability_disabled"; em = "file channel unavailable"; return false; }
	std::vector<fileman::Entry> entries;
	const auto r = fm->ListSync(GetStringParam(p, "path"), entries);
	if (!r.Ok()) { ec = "path_error"; em = r.Describe(); return false; }
	minijson::Value arr = minijson::Value::MakeArray();
	for (const auto& e : entries) {
		minijson::Value item = minijson::Value::MakeObject();
		item.Set("name", e.name);
		item.Set("is_dir", (e.attributes & fileman::kAttrDirectory) != 0);
		item.Set("size", static_cast<int64_t>(e.size));
		item.Set("mtime", static_cast<int64_t>(e.mtime));
		arr.Push(std::move(item));
	}
	out.Set("entries", std::move(arr));
	return true;
}

bool AgentHub::HandleFileStat(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	auto* fm = sess->conn->ExtChannel()->Files();
	if (!fm || !fm->Connected()) { ec = "capability_disabled"; em = "file channel unavailable"; return false; }
	fileman::Entry e;
	const auto r = fm->StatSync(GetStringParam(p, "path"), e);
	if (!r.Ok()) { ec = "path_error"; em = r.Describe(); return false; }
	out.Set("exists", true);
	out.Set("is_dir", (e.attributes & fileman::kAttrDirectory) != 0);
	out.Set("size", static_cast<int64_t>(e.size));
	out.Set("mtime", static_cast<int64_t>(e.mtime));
	return true;
}

bool AgentHub::HandleFileRead(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	auto* fm = sess->conn->ExtChannel()->Files();
	if (!fm || !fm->Connected()) { ec = "capability_disabled"; em = "file channel unavailable"; return false; }

	const std::string remotePath = GetStringParam(p, "path");
	const int64_t maxBytes = std::clamp<int64_t>(GetIntParam(p, "max_bytes", 256 * 1024), 1, 4 * 1024 * 1024);
	const int64_t startLine = GetIntParam(p, "start_line", 0);
	const int64_t maxLines = GetIntParam(p, "max_lines", 0);

	fileman::Result r;
	auto reader = fm->OpenReader(remotePath, r);
	if (!r.Ok() || !reader) { ec = "path_error"; em = r.Describe(); return false; }

	std::string raw;
	std::vector<char> chunk(64 * 1024);
	bool eof = false;
	while (static_cast<int64_t>(raw.size()) < maxBytes) {
		size_t got = 0;
		const size_t want = std::min<size_t>(chunk.size(), static_cast<size_t>(maxBytes - raw.size()));
		const auto rr = reader->Read(chunk.data(), want, got);
		if (!rr.Ok()) { ec = "io_error"; em = rr.Describe(); return false; }
		if (got == 0) { eof = true; break; }
		raw.append(chunk.data(), got);
	}
	const uint64_t totalSize = reader->Size();
	reader->Close();

	if (startLine > 0 || maxLines > 0) {
		std::istringstream iss(raw);
		std::string line, filtered;
		int64_t cur = 0;
		const int64_t from = startLine > 0 ? startLine : 1;
		int64_t taken = 0;
		while (std::getline(iss, line)) {
			++cur;
			if (cur < from) continue;
			if (maxLines > 0 && taken >= maxLines) { eof = false; break; }
			filtered.append(line);
			filtered.push_back('\n');
			++taken;
		}
		raw.swap(filtered);
	}

	out.Set("content", raw);
	out.Set("total_size", static_cast<int64_t>(totalSize));
	out.Set("eof", eof);
	return true;
}

bool AgentHub::HandleFileWrite(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	auto* fm = sess->conn->ExtChannel()->Files();
	if (!fm || !fm->Connected()) { ec = "capability_disabled"; em = "file channel unavailable"; return false; }

	const std::string remotePath = GetStringParam(p, "path");
	const std::string content = GetStringParam(p, "content");
	const bool overwrite = GetBoolParam(p, "overwrite", true);

	fileman::Entry st;
	const bool exists = fm->StatSync(remotePath, st).Ok();
	if (exists && !overwrite) { ec = "already_exists"; em = "target file exists and overwrite=false"; return false; }
	if (exists && !CheckApproval(sess, "file.write", "file_overwrite", "Overwrite remote file: " + remotePath, ec, em))
		return false;

	wchar_t tempDir[MAX_PATH] = {}, tempFile[MAX_PATH] = {};
	GetTempPathW(ARRAYSIZE(tempDir), tempDir);
	GetTempFileNameW(tempDir, L"tda", 0, tempFile);
	{
		std::ofstream ofs(tempFile, std::ios::binary | std::ios::trunc);
		ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
	}
	std::atomic<bool> cancel{false};
	const auto ur = fm->Upload(tempFile, remotePath, true, nullptr, cancel);
	DeleteFileW(tempFile);
	if (!ur.Ok()) { ec = "io_error"; em = ur.Describe(); return false; }
	out.Set("bytes_written", static_cast<int64_t>(content.size()));
	return true;
}

bool AgentHub::HandleFileMkDir(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	const auto r = sess->conn->ExtChannel()->Files()->MkDirSync(GetStringParam(p, "path"));
	if (!r.Ok()) { ec = "path_error"; em = r.Describe(); return false; }
	out.Set("ok", true);
	return true;
}

bool AgentHub::HandleFileRename(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	fileman::Result res;
	sess->conn->ExtChannel()->Files()->Rename(
		GetStringParam(p, "path"), GetStringParam(p, "new_path"),
		[&](const fileman::Result& r) { res = r; SetEvent(ev); });
	WaitForSingleObject(ev, 15000);
	CloseHandle(ev);
	if (!res.Ok()) { ec = "path_error"; em = res.Describe(); return false; }
	out.Set("ok", true);
	return true;
}

bool AgentHub::HandleFileDelete(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	const std::string path = GetStringParam(p, "path");
	if (!CheckApproval(sess, "file.delete", "file_delete", "Delete remote path: " + path, ec, em))
		return false;
	const auto r = sess->conn->ExtChannel()->Files()->DeleteSync(path);
	if (!r.Ok()) { ec = "path_error"; em = r.Describe(); return false; }
	out.Set("ok", true);
	return true;
}

bool AgentHub::HandleFileUpload(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	auto* fm = sess->conn->ExtChannel()->Files();
	const std::string localPath = GetStringParam(p, "local_path");
	const std::string remotePath = GetStringParam(p, "remote_path");
	const bool overwrite = GetBoolParam(p, "overwrite", true);
	fileman::Entry st;
	if (fm->StatSync(remotePath, st).Ok()) {
		if (!overwrite) { ec = "already_exists"; em = "remote file exists"; return false; }
		if (!CheckApproval(sess, "file.upload", "file_overwrite",
			"Overwrite remote file: " + remotePath + " from " + localPath, ec, em))
			return false;
	}
	std::atomic<bool> cancel{false};
	const auto r = fm->Upload(Utf8ToWide(localPath), remotePath, true, nullptr, cancel);
	if (!r.Ok()) { ec = "io_error"; em = r.Describe(); return false; }
	out.Set("ok", true);
	return true;
}

bool AgentHub::HandleFileDownload(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	std::atomic<bool> cancel{false};
	const auto r = sess->conn->ExtChannel()->Files()->Download(
		GetStringParam(p, "remote_path"), Utf8ToWide(GetStringParam(p, "local_path")),
		true, nullptr, cancel);
	if (!r.Ok()) { ec = "io_error"; em = r.Describe(); return false; }
	out.Set("ok", true);
	return true;
}

// ---------------- GUI Observation & Control ----------------

bool AgentHub::ResolveCoords(const std::shared_ptr<ManagedSession>& sess,
                             const minijson::Value& params, int& outX, int& outY,
                             std::string& errCode, std::string& errMsg)
{
	if (!params.Has("x") || !params.Has("y")) {
		errCode = "invalid_argument";
		errMsg = "missing 'x' or 'y'";
		return false;
	}
	double x = params.Find("x")->AsDouble();
	double y = params.Find("y")->AsDouble();
	const std::string shotId = GetStringParam(params, "screenshot_id");
	const std::string space = GetStringParam(params, "coord_space", shotId.empty() ? "remote" : "image");
	if (space == "image" && !shotId.empty()) {
		std::lock_guard<std::mutex> lk(m_sessionsMutex);
		auto it = sess->screenshots.find(shotId);
		if (it != sess->screenshots.end() && it->second.scale > 0.0) {
			x = it->second.originX + x / it->second.scale;
			y = it->second.originY + y / it->second.scale;
		}
	}
	outX = static_cast<int>(std::lround(x));
	outY = static_cast<int>(std::lround(y));
	return true;
}

bool AgentHub::HandleGuiScreenshot(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;

	std::vector<uint8_t> bgra;
	int remW = 0, remH = 0;
	if (!sess->conn->CaptureAgentFramebuffer(bgra, remW, remH, true)) {
		ec = "internal_error";
		em = "framebuffer unavailable (ensure 32-bit true color)";
		return false;
	}

	int cropX = 0, cropY = 0, cropW = remW, cropH = remH;
	if (const auto* rv = p.Find("rect"); rv && rv->IsObject()) {
		cropX = std::clamp<int>(static_cast<int>(GetIntParam(*rv, "x", 0)), 0, remW - 1);
		cropY = std::clamp<int>(static_cast<int>(GetIntParam(*rv, "y", 0)), 0, remH - 1);
		cropW = std::clamp<int>(static_cast<int>(GetIntParam(*rv, "w", remW - cropX)), 1, remW - cropX);
		cropH = std::clamp<int>(static_cast<int>(GetIntParam(*rv, "h", remH - cropY)), 1, remH - cropY);
	}

	std::vector<uint8_t> cropped;
	const uint8_t* srcPtr = bgra.data();
	int srcStride = remW * 4;
	if (cropX != 0 || cropY != 0 || cropW != remW || cropH != remH) {
		cropped.resize(static_cast<size_t>(cropW) * cropH * 4);
		for (int row = 0; row < cropH; ++row) {
			memcpy(&cropped[static_cast<size_t>(row) * cropW * 4],
			       &bgra[(static_cast<size_t>(cropY + row) * remW + cropX) * 4],
			       static_cast<size_t>(cropW) * 4);
		}
		srcPtr = cropped.data();
		srcStride = cropW * 4;
	}

	const int maxEdge = static_cast<int>(GetIntParam(p, "max_long_edge", 1280));
	int dstW = cropW, dstH = cropH;
	double scale = 1.0;
	if (maxEdge > 0 && std::max(cropW, cropH) > maxEdge) {
		scale = static_cast<double>(maxEdge) / static_cast<double>(std::max(cropW, cropH));
		dstW = std::max(1, static_cast<int>(std::lround(cropW * scale)));
		dstH = std::max(1, static_cast<int>(std::lround(cropH * scale)));
	}

	std::vector<uint8_t> scaled;
	uint8_t* encPtr = nullptr;
	if (dstW != cropW || dstH != cropH) {
		scaled.resize(static_cast<size_t>(dstW) * dstH * 4);
		libyuv::ARGBScale(srcPtr, srcStride, cropW, cropH,
			scaled.data(), dstW * 4, dstW, dstH, libyuv::kFilterBilinear);
		encPtr = scaled.data();
	} else {
		scaled.assign(srcPtr, srcPtr + static_cast<size_t>(dstW) * dstH * 4);
		encPtr = scaled.data();
	}

	// Optional Set-of-Mark (SoM) bounding-box overlay using Windows UIA elements.
	minijson::Value somElements;
	if (GetBoolParam(p, "som", false) && sess->conn->ExtChannel() &&
		sess->conn->ExtChannel()->ChannelUsable(extmsg::kChAgent)) {
		const auto ur = sess->conn->ExtChannel()->Agent()->GetUiTree(0, 8, 120, 0, 8000);
		minijson::Value doc;
		if (ur.Ok() && minijson::Parse(ur.json, doc)) {
			const auto* arr = doc.Find("elements");
			if (arr && arr->IsArray()) {
				auto putPx = [&](int px, int py, uint8_t b, uint8_t g, uint8_t r) {
					if (px < 0 || py < 0 || px >= dstW || py >= dstH) return;
					uint8_t* d = encPtr + (static_cast<size_t>(py) * dstW + px) * 4;
					d[0] = b; d[1] = g; d[2] = r; d[3] = 255;
				};
				auto drawRect = [&](int rx, int ry, int rw, int rh) {
					for (int x = rx; x < rx + rw; ++x) {
						putPx(x, ry, 48, 59, 255);
						putPx(x, ry + 1, 48, 59, 255);
						putPx(x, ry + rh - 1, 48, 59, 255);
					}
					for (int y = ry; y < ry + rh; ++y) {
						putPx(rx, y, 48, 59, 255);
						putPx(rx + 1, y, 48, 59, 255);
						putPx(rx + rw - 1, y, 48, 59, 255);
					}
				};
				// Tiny 3x5 digit font for Set-of-Mark ID badges.
				static const uint8_t kDigits[10][5] = {
					{7,5,5,5,7},{2,6,2,2,7},{7,1,7,4,7},{7,1,7,1,7},{5,5,7,1,1},
					{7,4,7,1,7},{7,4,7,5,7},{7,1,1,1,1},{7,5,7,5,7},{7,5,7,1,7}
				};
				auto drawBadge = [&](int bx, int by, int id) {
					const std::string s = std::to_string(id);
					const int bw = static_cast<int>(s.size()) * 5 + 4;
					const int bh = 9;
					for (int dy = 0; dy < bh; ++dy)
						for (int dx = 0; dx < bw; ++dx)
							putPx(bx + dx, by + dy, 30, 30, 220);
					for (size_t ci = 0; ci < s.size(); ++ci) {
						const int d = s[ci] - '0';
						if (d < 0 || d > 9) continue;
						for (int row = 0; row < 5; ++row)
							for (int col = 0; col < 3; ++col)
								if (kDigits[d][row] & (4 >> col))
									putPx(bx + 2 + static_cast<int>(ci) * 5 + col, by + 2 + row, 255, 255, 255);
					}
				};
				for (const auto& el : arr->AsArray()) {
					const auto* rv = el.Find("rect");
					const auto* idv = el.Find("id");
					if (!rv || !idv) continue;
					const int rx = static_cast<int>(std::lround((rv->Find("x")->AsInt() - cropX) * scale));
					const int ry = static_cast<int>(std::lround((rv->Find("y")->AsInt() - cropY) * scale));
					const int rw = static_cast<int>(std::lround(rv->Find("w")->AsInt() * scale));
					const int rh = static_cast<int>(std::lround(rv->Find("h")->AsInt() * scale));
					if (rw < 6 || rh < 6 || rw > dstW - 4 || rh > dstH - 4) continue;
					drawRect(rx, ry, rw, rh);
					drawBadge(std::max(0, rx), std::max(0, ry - 9), static_cast<int>(idv->AsInt()));
				}
				somElements = *arr;
			}
		}
	}

	std::vector<uint8_t> jpeg;
	const int quality = static_cast<int>(GetIntParam(p, "quality", 82));
	if (!EncodeBgraToJpeg(encPtr, dstW, dstH, quality, jpeg)) {
		ec = "internal_error";
		em = "JPEG encoding failed";
		return false;
	}

	std::string shotId;
	{
		std::lock_guard<std::mutex> lk(m_sessionsMutex);
		shotId = sess->sessionId + "_" + std::to_string(sess->nextShotSeq++);
		if (sess->screenshots.size() > 16)
			sess->screenshots.erase(sess->screenshots.begin());
		sess->screenshots[shotId] = { cropX, cropY, remW, remH, dstW, dstH, scale };
	}

	const std::wstring dir = GetDataSubDir(L"screenshots");
	const std::wstring imgPathW = dir + L"\\" + Utf8ToWide(shotId) + L".jpg";
	{
		std::ofstream ofs(imgPathW, std::ios::binary | std::ios::trunc);
		ofs.write(reinterpret_cast<const char*>(jpeg.data()), static_cast<std::streamsize>(jpeg.size()));
	}

	out.Set("screenshot_id", shotId);
	out.Set("image_path", WideToUtf8(imgPathW));
	out.Set("mime_type", "image/jpeg");
	out.Set("image_width", dstW);
	out.Set("image_height", dstH);
	out.Set("remote_width", remW);
	out.Set("remote_height", remH);
	out.Set("origin_x", cropX);
	out.Set("origin_y", cropY);
	out.Set("scale", scale);
	if (somElements.IsArray())
		out.Set("elements", std::move(somElements));
	if (GetBoolParam(p, "return_base64", false))
		out.Set("base64", Base64Encode(jpeg.data(), jpeg.size()));
	return true;
}

bool AgentHub::HandleGuiWindows(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	std::vector<window::Entry> list;
	if (!sess->conn->ListAgentWindows(list, 5000)) {
		ec = "capability_disabled";
		em = "failed to list remote windows";
		return false;
	}
	minijson::Value arr = minijson::Value::MakeArray();
	for (const auto& w : list) {
		minijson::Value item = minijson::Value::MakeObject();
		item.Set("hwnd", static_cast<int64_t>(w.handle));
		item.Set("pid", static_cast<int64_t>(w.pid));
		item.Set("minimized", w.minimized);
		item.Set("program", w.program);
		item.Set("title", w.title);
		arr.Push(std::move(item));
	}
	out.Set("windows", std::move(arr));
	return true;
}

bool AgentHub::HandleGuiLockWindow(const minijson::Value& p, bool lock, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	if (lock) {
		const uint64_t hwnd = static_cast<uint64_t>(GetIntParam(p, "hwnd", 0));
		if (!sess->conn->LockAgentWindow(hwnd)) {
			ec = "invalid_argument"; em = "failed to lock window"; return false;
		}
	} else {
		sess->conn->UnlockAgentWindow();
	}
	out.Set("locked", lock);
	return true;
}

bool AgentHub::HandleGuiWindowAction(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	const uint64_t hwnd = static_cast<uint64_t>(GetIntParam(p, "hwnd", 0));
	const std::string actStr = Lower(GetStringParam(p, "action", "focus"));
	uint8_t op = agentproto::kWinFocus;
	if (actStr == "restore") op = agentproto::kWinRestore;
	else if (actStr == "minimize") op = agentproto::kWinMinimize;
	else if (actStr == "maximize") op = agentproto::kWinMaximize;
	else if (actStr == "close") op = agentproto::kWinClose;
	if (op == agentproto::kWinClose) {
		if (!CheckApproval(sess, "gui.window_action", "window_close",
			"Close remote window hwnd=" + std::to_string(hwnd), ec, em))
			return false;
	}
	const auto r = sess->conn->ExtChannel()->Agent()->WindowAction(hwnd, op);
	if (!r.Ok()) { ec = agentproto::StatusName(r.status); em = r.message; return false; }
	out.Set("ok", true);
	return true;
}

bool AgentHub::HandleGuiClick(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	int x = 0, y = 0;
	if (!ResolveCoords(sess, p, x, y, ec, em)) return false;
	if (!CheckApproval(sess, "gui.click", "gui_input", "Click (" + std::to_string(x) + "," + std::to_string(y) + ")", ec, em))
		return false;

	const std::string btn = Lower(GetStringParam(p, "button", "left"));
	int mask = rfbButton1Mask;
	if (btn == "middle") mask = rfbButton2Mask;
	else if (btn == "right") mask = rfbButton3Mask;
	const int clicks = std::clamp<int>(static_cast<int>(GetIntParam(p, "clicks", 1)), 1, 3);

	sess->conn->NotifyAgentHighlight(x, y);
	for (int i = 0; i < clicks; ++i) {
		sess->conn->SendAgentPointer(x, y, mask);
		Sleep(25);
		sess->conn->SendAgentPointer(x, y, 0);
		if (i + 1 < clicks) Sleep(60);
	}
	out.Set("ok", true);
	out.Set("remote_x", x);
	out.Set("remote_y", y);
	return true;
}

bool AgentHub::HandleGuiMove(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	int x = 0, y = 0;
	if (!ResolveCoords(sess, p, x, y, ec, em)) return false;
	sess->conn->SendAgentPointer(x, y, 0);
	out.Set("ok", true);
	return true;
}

bool AgentHub::HandleGuiDrag(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	int x1 = 0, y1 = 0;
	if (!ResolveCoords(sess, p, x1, y1, ec, em)) return false;
	minijson::Value p2 = minijson::Value::MakeObject();
	p2.Set("x", GetIntParam(p, "to_x", x1));
	p2.Set("y", GetIntParam(p, "to_y", y1));
	p2.Set("screenshot_id", GetStringParam(p, "screenshot_id"));
	p2.Set("coord_space", GetStringParam(p, "coord_space", "remote"));
	int x2 = 0, y2 = 0;
	if (!ResolveCoords(sess, p2, x2, y2, ec, em)) return false;
	if (!CheckApproval(sess, "gui.drag", "gui_input", "Drag mouse", ec, em)) return false;

	sess->conn->NotifyAgentHighlight(x1, y1);
	sess->conn->SendAgentPointer(x1, y1, 0);
	Sleep(20);
	sess->conn->SendAgentPointer(x1, y1, rfbButton1Mask);
	for (int i = 1; i <= 8; ++i) {
		const int mx = x1 + ((x2 - x1) * i) / 8;
		const int my = y1 + ((y2 - y1) * i) / 8;
		Sleep(15);
		sess->conn->SendAgentPointer(mx, my, rfbButton1Mask);
	}
	Sleep(20);
	sess->conn->SendAgentPointer(x2, y2, 0);
	out.Set("ok", true);
	return true;
}

bool AgentHub::HandleGuiScroll(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	int x = 0, y = 0;
	if (!ResolveCoords(sess, p, x, y, ec, em)) return false;
	const int dy = static_cast<int>(GetIntParam(p, "delta_y", -3));
	const int mask = dy > 0 ? rfbButton4Mask : rfbButton5Mask;
	const int steps = std::clamp(std::abs(dy), 1, 20);
	for (int i = 0; i < steps; ++i) {
		sess->conn->SendAgentPointer(x, y, mask);
		sess->conn->SendAgentPointer(x, y, 0);
		Sleep(15);
	}
	out.Set("ok", true);
	return true;
}

bool AgentHub::HandleGuiHotkey(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	const auto* kv = p.Find("keys");
	if (!kv || !kv->IsArray() || kv->AsArray().empty()) {
		ec = "invalid_argument"; em = "missing non-empty 'keys' array"; return false;
	}
	std::vector<std::string> names;
	std::vector<CARD32> syms;
	for (const auto& e : kv->AsArray()) {
		if (!e.IsString()) continue;
		const CARD32 sym = KeyNameToKeysym(e.AsString());
		if (sym == 0) {
			ec = "invalid_argument"; em = "unknown key name: " + e.AsString(); return false;
		}
		names.push_back(e.AsString());
		syms.push_back(sym);
	}
	const std::string cat = IsSensitiveHotkey(names) ? "sensitive_hotkey" : "gui_input";
	if (!CheckApproval(sess, "gui.hotkey", cat, "Hotkey sequence", ec, em)) return false;

	for (CARD32 sym : syms) {
		sess->conn->SendAgentKey(sym, true);
		Sleep(15);
	}
	for (auto it = syms.rbegin(); it != syms.rend(); ++it) {
		sess->conn->SendAgentKey(*it, false);
		Sleep(15);
	}
	out.Set("ok", true);
	return true;
}

bool AgentHub::HandleGuiType(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	const std::string text = GetStringParam(p, "text");
	const bool enter = GetBoolParam(p, "press_enter", false);
	if (!CheckApproval(sess, "gui.type", "gui_input", "Type text (" + std::to_string(text.size()) + " bytes)", ec, em))
		return false;

	const auto r = sess->conn->ExtChannel()->Agent()->TypeUnicode(text, enter);
	if (!r.Ok()) { ec = agentproto::StatusName(r.status); em = r.message; return false; }
	out.Set("ok", true);
	return true;
}

bool AgentHub::HandleGuiUiTree(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	auto* agent = sess->conn->ExtChannel() ? sess->conn->ExtChannel()->Agent() : nullptr;
	if (!agent || !sess->conn->ExtChannel()->ChannelUsable(extmsg::kChAgent)) {
		ec = "capability_disabled"; em = "agent channel not enabled on server"; return false;
	}
	const uint64_t hwnd = static_cast<uint64_t>(GetIntParam(p, "hwnd", 0));
	const uint16_t maxDepth = static_cast<uint16_t>(std::clamp<int64_t>(GetIntParam(p, "max_depth", 8), 1, 16));
	const uint16_t maxNodes = static_cast<uint16_t>(std::clamp<int64_t>(GetIntParam(p, "max_nodes", 400), 1, 1000));
	const uint8_t flags = GetBoolParam(p, "include_offscreen", false) ? 1 : 0;

	const auto r = agent->GetUiTree(hwnd, maxDepth, maxNodes, flags, 15000);
	if (!r.Ok()) { ec = agentproto::StatusName(r.status); em = r.message; return false; }

	minijson::Value parsed;
	if (minijson::Parse(r.json, parsed) && parsed.IsObject()) {
		out = std::move(parsed);
	} else {
		out.Set("window_hwnd", static_cast<int64_t>(r.windowHwnd));
		out.Set("raw", r.json);
	}
	return true;
}

bool AgentHub::HandleGuiWait(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;

	const std::string mode = Lower(GetStringParam(p, "mode", "change"));
	const int timeoutMs = static_cast<int>(std::clamp<int64_t>(GetIntParam(p, "timeout_ms", 10000), 200, 60000));
	const int pollMs = static_cast<int>(std::clamp<int64_t>(GetIntParam(p, "poll_ms", 200), 50, 2000));
	const int stableMs = static_cast<int>(std::clamp<int64_t>(GetIntParam(p, "stable_ms", 600), 100, 10000));
	const double threshold = p.Find("threshold") ? p.Find("threshold")->AsDouble(0.002) : 0.002;

	auto frameDiffRatio = [](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) -> double {
		if (a.size() != b.size() || a.size() < 4) return 1.0;
		const size_t pixels = a.size() / 4;
		size_t sampled = 0, diff = 0;
		for (size_t i = 0; i < pixels; i += 4) {
			const size_t o = i * 4;
			const int d = std::abs(static_cast<int>(a[o]) - static_cast<int>(b[o])) +
			              std::abs(static_cast<int>(a[o + 1]) - static_cast<int>(b[o + 1])) +
			              std::abs(static_cast<int>(a[o + 2]) - static_cast<int>(b[o + 2]));
			if (d > 24) ++diff;
			++sampled;
		}
		return sampled > 0 ? static_cast<double>(diff) / static_cast<double>(sampled) : 0.0;
	};

	std::vector<uint8_t> prev;
	int w = 0, h = 0;
	if (!sess->conn->CaptureAgentFramebuffer(prev, w, h, true)) {
		ec = "internal_error"; em = "framebuffer unavailable"; return false;
	}

	const auto t0 = std::chrono::steady_clock::now();
	auto stableStart = t0;
	double lastRatio = 0.0;

	while (true) {
		const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now() - t0).count();
		if (elapsed >= timeoutMs) {
			out.Set("timed_out", true);
			out.Set(mode == "idle" ? "stable" : "changed", false);
			out.Set("diff_ratio", lastRatio);
			out.Set("duration_ms", static_cast<int64_t>(elapsed));
			return true;
		}

		Sleep(static_cast<DWORD>(pollMs));
		std::vector<uint8_t> cur;
		int cw = 0, ch = 0;
		if (!sess->conn->CaptureAgentFramebuffer(cur, cw, ch, true))
			continue;

		lastRatio = frameDiffRatio(prev, cur);
		const auto now = std::chrono::steady_clock::now();
		if (mode == "idle") {
			if (lastRatio > threshold) {
				stableStart = now;
			} else if (std::chrono::duration_cast<std::chrono::milliseconds>(now - stableStart).count() >= stableMs) {
				out.Set("stable", true);
				out.Set("timed_out", false);
				out.Set("diff_ratio", lastRatio);
				out.Set("duration_ms", static_cast<int64_t>(
					std::chrono::duration_cast<std::chrono::milliseconds>(now - t0).count()));
				return true;
			}
			prev.swap(cur);
		} else {
			if (lastRatio > threshold) {
				out.Set("changed", true);
				out.Set("timed_out", false);
				out.Set("diff_ratio", lastRatio);
				out.Set("duration_ms", static_cast<int64_t>(
					std::chrono::duration_cast<std::chrono::milliseconds>(now - t0).count()));
				return true;
			}
		}
	}
}

bool AgentHub::HandleClipboardGet(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	const auto r = sess->conn->ExtChannel()->Agent()->ClipboardGet(
		static_cast<uint32_t>(GetIntParam(p, "max_bytes", 0)));
	if (!r.Ok()) { ec = agentproto::StatusName(r.status); em = r.message; return false; }
	out.Set("text", r.text);
	out.Set("truncated", r.truncated);
	return true;
}

bool AgentHub::HandleClipboardSet(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em)
{
	auto sess = ResolveSession(p, true, ec, em);
	if (!sess) return false;
	const auto r = sess->conn->ExtChannel()->Agent()->ClipboardSet(GetStringParam(p, "text"));
	if (!r.Ok()) { ec = agentproto::StatusName(r.status); em = r.message; return false; }
	out.Set("ok", true);
	return true;
}

#endif // _WIN32
