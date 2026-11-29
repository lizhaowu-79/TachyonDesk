// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

// Windows Named Pipe transport for the unified local Agent API
// (docs/agent-design.md section 4).
//
// Pipe name: \\.\pipe\TachyonDesk.Agent.<CurrentUserSID>
// Security:  DACL grants access only to the current user SID and SYSTEM.
// Framing:   4-byte big-endian uint32 length + UTF-8 JSON-RPC 2.0 payload.

#pragma once

#ifdef _WIN32

#include <winsock2.h>
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "MiniJson.h"

namespace localipc {

constexpr uint32_t kMaxFrameBytes = 32 * 1024 * 1024;

// Returns the current user's SID string (e.g. "S-1-5-21-..."), or "default" on failure.
std::string GetCurrentUserSidString();

// Default pipe path for the current user: \\.\pipe\TachyonDesk.Agent.<UserSID>
std::wstring DefaultPipeName();

// Low-level framed I/O helpers (4-byte big-endian length + UTF-8 payload).
bool WriteFrame(HANDLE pipe, const std::string& payload);
bool ReadFrame(HANDLE pipe, std::string& payload);

// Multi-client concurrent Named Pipe JSON-RPC 2.0 server.
class LocalIpcServer {
public:
	// Handler receives (method, params) and returns a JSON-RPC result or fills
	// errorCode + errorMessage (returning false on error).
	using RpcHandler = std::function<bool(
		const std::string& method,
		const minijson::Value& params,
		minijson::Value& resultOut,
		std::string& errorCodeOut,
		std::string& errorMsgOut)>;

	LocalIpcServer();
	~LocalIpcServer();

	LocalIpcServer(const LocalIpcServer&) = delete;
	LocalIpcServer& operator=(const LocalIpcServer&) = delete;

	bool Start(const std::wstring& pipeName, RpcHandler handler, std::string* errorOut = nullptr);
	void Stop();
	bool IsRunning() const { return m_running.load(); }

private:
	void AcceptLoop();
	void HandleClient(HANDLE pipe);
	HANDLE CreatePipeInstance(std::string* errorOut);

	std::wstring m_pipeName;
	RpcHandler m_handler;
	std::atomic<bool> m_running{false};
	HANDLE m_stopEvent = nullptr;
	std::thread m_acceptThread;

	std::mutex m_clientsMutex;
	std::vector<HANDLE> m_activePipes;
	std::vector<std::thread> m_clientThreads;
};

// Named Pipe JSON-RPC 2.0 client.
class LocalIpcClient {
public:
	LocalIpcClient();
	~LocalIpcClient();

	LocalIpcClient(const LocalIpcClient&) = delete;
	LocalIpcClient& operator=(const LocalIpcClient&) = delete;

	bool Connect(const std::wstring& pipeName, int waitTimeoutMs = 3000, std::string* errorOut = nullptr);
	void Close();
	bool IsConnected() const { return m_pipe != INVALID_HANDLE_VALUE; }

	// Send one JSON-RPC 2.0 request and wait for its response.
	bool Call(const std::string& method,
	          const minijson::Value& params,
	          minijson::Value& resultOut,
	          std::string* errorCodeOut = nullptr,
	          std::string* errorMsgOut = nullptr);

private:
	HANDLE m_pipe = INVALID_HANDLE_VALUE;
	std::mutex m_mu;
	int64_t m_nextId = 1;
};

} // namespace localipc

#endif // _WIN32
