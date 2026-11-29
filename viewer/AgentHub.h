// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

// Multi-machine AI Agent Hub hosted inside TachyonViewer.exe /agentd
// (docs/agent-design.md sections 3, 4, and 6).

#pragma once

#ifdef _WIN32

#include <winsock2.h>
#include <windows.h>

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "common/LocalIpc.h"
#include "common/MiniJson.h"
#include "MachineStore.h"

class VNCviewerApp32;
class ClientConnection;

class AgentHub {
public:
	explicit AgentHub(VNCviewerApp32* app);
	~AgentHub();

	AgentHub(const AgentHub&) = delete;
	AgentHub& operator=(const AgentHub&) = delete;

	bool Start(std::string* errorOut = nullptr);
	void Stop();
	bool IsRunning() const { return m_running.load(); }

private:
	struct ScreenshotMeta {
		int originX = 0;
		int originY = 0;
		int remoteW = 0;
		int remoteH = 0;
		int imageW = 0;
		int imageH = 0;
		double scale = 1.0;
	};

	struct ManagedSession {
		std::string sessionId;
		std::string alias;
		std::string targetDesc;
		std::string approvalPolicy = "confirm_dangerous";
		ClientConnection* conn = nullptr;
		bool paused = false;
		std::set<std::string> allowedCategories; // session-scoped approvals
		std::map<std::string, ScreenshotMeta> screenshots;
		int nextShotSeq = 1;
	};

	static LRESULT CALLBACK TrayWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
	bool CreateTrayWindow();
	void DestroyTrayWindow();
	void ShowTrayMenu();
	void UpdateTrayTooltip();

	bool DispatchRpc(const std::string& method,
	                 const minijson::Value& params,
	                 minijson::Value& resultOut,
	                 std::string& errCode,
	                 std::string& errMsg);

	std::shared_ptr<ManagedSession> ResolveSession(
		const minijson::Value& params,
		bool autoOpen,
		std::string& errCode,
		std::string& errMsg);

	std::shared_ptr<ManagedSession> OpenSessionInternal(
		const std::string& target,
		bool headless,
		std::string& errCode,
		std::string& errMsg);

	bool CheckApproval(const std::shared_ptr<ManagedSession>& sess,
	                   const std::string& method,
	                   const std::string& category,
	                   const std::string& summary,
	                   std::string& errCode,
	                   std::string& errMsg);

	void WriteAudit(const std::string& sessionId,
	                const std::string& alias,
	                const std::string& method,
	                const std::string& approvalResult,
	                const std::string& status,
	                uint64_t durationMs);

	bool ResolveCoords(const std::shared_ptr<ManagedSession>& sess,
	                   const minijson::Value& params,
	                   int& outX, int& outY,
	                   std::string& errCode, std::string& errMsg);

	// RPC handlers.
	bool HandleHubStatus(minijson::Value& out);
	bool HandleMachineList(minijson::Value& out);
	bool HandleMachineAdd(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleMachineRemove(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleSessionOpen(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleSessionClose(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleSessionList(minijson::Value& out);
	bool HandleSessionStatus(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleSessionShowHide(const minijson::Value& p, bool show, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleSessionPauseResume(const minijson::Value& p, bool pause, minijson::Value& out, std::string& ec, std::string& em);

	bool HandleShellExec(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleShellStart(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleShellPoll(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleShellWrite(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleShellKill(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleShellList(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);

	bool HandleFileRoots(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleFileList(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleFileStat(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleFileRead(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleFileWrite(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleFileMkDir(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleFileRename(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleFileDelete(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleFileUpload(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleFileDownload(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);

	bool HandleGuiScreenshot(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleGuiWindows(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleGuiLockWindow(const minijson::Value& p, bool lock, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleGuiWindowAction(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleGuiClick(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleGuiMove(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleGuiDrag(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleGuiScroll(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleGuiHotkey(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleGuiType(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleGuiUiTree(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleGuiWait(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleClipboardGet(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);
	bool HandleClipboardSet(const minijson::Value& p, minijson::Value& out, std::string& ec, std::string& em);

	VNCviewerApp32* m_app;
	HANDLE m_instanceMutex = nullptr;
	HWND m_trayHwnd = nullptr;
	NOTIFYICONDATAW m_nid{};
	bool m_trayAdded = false;

	std::atomic<bool> m_running{false};
	std::atomic<bool> m_globalPaused{false};

	localipc::LocalIpcServer m_ipc;
	std::mutex m_storeMutex;
	MachineStore m_store;

	std::mutex m_sessionsMutex;
	int m_nextSessionSeq = 1;
	std::map<std::string, std::shared_ptr<ManagedSession>> m_sessions;

	std::mutex m_auditMutex;
};

#endif // _WIN32
