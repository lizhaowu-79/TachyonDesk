// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

#ifdef _WIN32

#include "LocalIpc.h"

#include <sddl.h>
#include <algorithm>
#include <cstring>

#pragma comment(lib, "advapi32.lib")

namespace localipc {

std::string GetCurrentUserSidString()
{
	HANDLE token = nullptr;
	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
		return "default";

	DWORD needed = 0;
	GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
	std::vector<uint8_t> buf(needed);
	std::string sidStr = "default";
	if (needed > 0 && GetTokenInformation(token, TokenUser, buf.data(), needed, &needed)) {
		const auto* tu = reinterpret_cast<const TOKEN_USER*>(buf.data());
		LPSTR rawSid = nullptr;
		if (ConvertSidToStringSidA(tu->User.Sid, &rawSid) && rawSid) {
			sidStr = rawSid;
			LocalFree(rawSid);
		}
	}
	CloseHandle(token);
	return sidStr;
}

std::wstring DefaultPipeName()
{
	const std::string sid = GetCurrentUserSidString();
	std::wstring wsid(sid.begin(), sid.end());
	return L"\\\\.\\pipe\\TachyonDesk.Agent." + wsid;
}

namespace {

bool WriteExactPipe(HANDLE pipe, const void* buf, size_t len)
{
	const uint8_t* p = static_cast<const uint8_t*>(buf);
	size_t off = 0;
	while (off < len) {
		DWORD written = 0;
		const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - off, 64 * 1024));
		if (!WriteFile(pipe, p + off, chunk, &written, nullptr) || written == 0)
			return false;
		off += written;
	}
	return true;
}

bool ReadExactPipe(HANDLE pipe, void* buf, size_t len)
{
	uint8_t* p = static_cast<uint8_t*>(buf);
	size_t off = 0;
	while (off < len) {
		DWORD got = 0;
		const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - off, 64 * 1024));
		if (!ReadFile(pipe, p + off, chunk, &got, nullptr) || got == 0)
			return false;
		off += got;
	}
	return true;
}

} // namespace

bool WriteFrame(HANDLE pipe, const std::string& payload)
{
	if (payload.size() > kMaxFrameBytes)
		return false;
	const uint32_t len = static_cast<uint32_t>(payload.size());
	uint8_t hdr[4] = {
		static_cast<uint8_t>((len >> 24) & 0xFFu),
		static_cast<uint8_t>((len >> 16) & 0xFFu),
		static_cast<uint8_t>((len >> 8) & 0xFFu),
		static_cast<uint8_t>(len & 0xFFu),
	};
	if (!WriteExactPipe(pipe, hdr, sizeof(hdr)))
		return false;
	if (len > 0 && !WriteExactPipe(pipe, payload.data(), len))
		return false;
	return true;
}

bool ReadFrame(HANDLE pipe, std::string& payload)
{
	uint8_t hdr[4] = {};
	if (!ReadExactPipe(pipe, hdr, sizeof(hdr)))
		return false;
	const uint32_t len =
		(static_cast<uint32_t>(hdr[0]) << 24) |
		(static_cast<uint32_t>(hdr[1]) << 16) |
		(static_cast<uint32_t>(hdr[2]) << 8) |
		static_cast<uint32_t>(hdr[3]);
	if (len > kMaxFrameBytes)
		return false;
	payload.resize(len);
	if (len > 0 && !ReadExactPipe(pipe, &payload[0], len))
		return false;
	return true;
}

// ---------------- LocalIpcServer ----------------

LocalIpcServer::LocalIpcServer() = default;

LocalIpcServer::~LocalIpcServer()
{
	Stop();
}

HANDLE LocalIpcServer::CreatePipeInstance(std::string* errorOut)
{
	PSECURITY_DESCRIPTOR sd = nullptr;
	SECURITY_ATTRIBUTES sa = {};
	sa.nLength = sizeof(sa);
	sa.bInheritHandle = FALSE;

	bool useCustomSddl = true;
	HANDLE tok = nullptr;
	if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
		DWORD isAppContainer = 0, retLen = 0;
		if (IsTokenRestricted(tok) ||
			(GetTokenInformation(tok, TokenIsAppContainer, &isAppContainer, sizeof(isAppContainer), &retLen) && isAppContainer != 0)) {
			useCustomSddl = false;
		}
		CloseHandle(tok);
	}

	if (useCustomSddl) {
		const std::string sid = GetCurrentUserSidString();
		std::wstring sddl = L"D:(A;;GA;;;SY)";
		if (sid != "default") {
			std::wstring wsid(sid.begin(), sid.end());
			sddl += L"(A;;GA;;;" + wsid + L")";
		} else {
			sddl += L"(A;;GA;;;CO)";
		}
		if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
				sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
			sa.lpSecurityDescriptor = sd;
		}
	}

	HANDLE h = CreateNamedPipeW(
		m_pipeName.c_str(),
		PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
		PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
		PIPE_UNLIMITED_INSTANCES,
		64 * 1024,
		64 * 1024,
		0,
		sd ? &sa : nullptr);
	const DWORD err = (h == INVALID_HANDLE_VALUE) ? GetLastError() : 0;
	if (sd)
		LocalFree(sd);
	if (h == INVALID_HANDLE_VALUE && errorOut)
		*errorOut = "CreateNamedPipeW failed, error " + std::to_string(err);
	return h;
}

bool LocalIpcServer::Start(const std::wstring& pipeName, RpcHandler handler, std::string* errorOut)
{
	if (m_running.load())
		return true;
	m_pipeName = pipeName;
	m_handler = std::move(handler);
	m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	if (!m_stopEvent) {
		if (errorOut) *errorOut = "CreateEventW failed";
		return false;
	}
	// Verify we can create the first pipe instance before declaring success.
	HANDLE first = CreatePipeInstance(errorOut);
	if (first == INVALID_HANDLE_VALUE) {
		CloseHandle(m_stopEvent);
		m_stopEvent = nullptr;
		return false;
	}
	m_running = true;
	m_acceptThread = std::thread([this, first]() {
		HANDLE current = first;
		while (m_running.load()) {
			if (current == INVALID_HANDLE_VALUE) {
				current = CreatePipeInstance(nullptr);
				if (current == INVALID_HANDLE_VALUE) {
					Sleep(50);
					continue;
				}
			}

			OVERLAPPED ov = {};
			ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
			BOOL connected = ConnectNamedPipe(current, &ov);
			const DWORD err = connected ? ERROR_SUCCESS : GetLastError();
			if (!connected && err == ERROR_IO_PENDING) {
				HANDLE waits[2] = { ov.hEvent, m_stopEvent };
				const DWORD wr = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
				if (wr == WAIT_OBJECT_0) {
					DWORD dummy = 0;
					connected = GetOverlappedResult(current, &ov, &dummy, FALSE);
				} else {
					CancelIoEx(current, &ov);
					CloseHandle(ov.hEvent);
					CloseHandle(current);
					current = INVALID_HANDLE_VALUE;
					break;
				}
			} else if (!connected && err == ERROR_PIPE_CONNECTED) {
				connected = TRUE;
			}
			CloseHandle(ov.hEvent);

			if (!connected) {
				CloseHandle(current);
				current = INVALID_HANDLE_VALUE;
				continue;
			}

			HANDLE clientPipe = current;
			current = INVALID_HANDLE_VALUE;
			{
				std::lock_guard<std::mutex> lk(m_clientsMutex);
				m_activePipes.push_back(clientPipe);
				m_clientThreads.emplace_back([this, clientPipe]() {
					HandleClient(clientPipe);
				});
			}
		}
		if (current != INVALID_HANDLE_VALUE)
			CloseHandle(current);
	});
	return true;
}

void LocalIpcServer::Stop()
{
	if (!m_running.exchange(false))
		return;
	if (m_stopEvent)
		SetEvent(m_stopEvent);
	if (m_acceptThread.joinable())
		m_acceptThread.join();

	std::vector<HANDLE> pipes;
	std::vector<std::thread> threads;
	{
		std::lock_guard<std::mutex> lk(m_clientsMutex);
		pipes = m_activePipes;
		threads.swap(m_clientThreads);
	}
	for (HANDLE h : pipes)
		CancelIoEx(h, nullptr);
	for (auto& t : threads) {
		if (t.joinable())
			t.join();
	}
	if (m_stopEvent) {
		CloseHandle(m_stopEvent);
		m_stopEvent = nullptr;
	}
}

void LocalIpcServer::HandleClient(HANDLE pipe)
{
	// Perform overlapped-safe synchronous reads/writes on a PIPE_ACCESS_DUPLEX
	// handle opened with FILE_FLAG_OVERLAPPED by using dedicated OVERLAPPED structs.
	auto readAll = [&](void* buf, size_t len) -> bool {
		uint8_t* p = static_cast<uint8_t*>(buf);
		size_t off = 0;
		while (off < len && m_running.load()) {
			OVERLAPPED ov = {};
			ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
			DWORD got = 0;
			const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - off, 64 * 1024));
			BOOL ok = ReadFile(pipe, p + off, chunk, &got, &ov);
			if (!ok) {
				if (GetLastError() == ERROR_IO_PENDING) {
					HANDLE waits[2] = { ov.hEvent, m_stopEvent };
					if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0) {
						ok = GetOverlappedResult(pipe, &ov, &got, FALSE);
					} else {
						CancelIoEx(pipe, &ov);
						CloseHandle(ov.hEvent);
						return false;
					}
				}
			}
			CloseHandle(ov.hEvent);
			if (!ok || got == 0)
				return false;
			off += got;
		}
		return off == len;
	};

	auto writeAll = [&](const void* buf, size_t len) -> bool {
		const uint8_t* p = static_cast<const uint8_t*>(buf);
		size_t off = 0;
		while (off < len && m_running.load()) {
			OVERLAPPED ov = {};
			ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
			DWORD written = 0;
			const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - off, 64 * 1024));
			BOOL ok = WriteFile(pipe, p + off, chunk, &written, &ov);
			if (!ok) {
				if (GetLastError() == ERROR_IO_PENDING) {
					HANDLE waits[2] = { ov.hEvent, m_stopEvent };
					if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0) {
						ok = GetOverlappedResult(pipe, &ov, &written, FALSE);
					} else {
						CancelIoEx(pipe, &ov);
						CloseHandle(ov.hEvent);
						return false;
					}
				}
			}
			CloseHandle(ov.hEvent);
			if (!ok || written == 0)
				return false;
			off += written;
		}
		return off == len;
	};

	auto sendResp = [&](const std::string& json) -> bool {
		if (json.size() > kMaxFrameBytes)
			return false;
		const uint32_t len = static_cast<uint32_t>(json.size());
		uint8_t hdr[4] = {
			static_cast<uint8_t>((len >> 24) & 0xFFu),
			static_cast<uint8_t>((len >> 16) & 0xFFu),
			static_cast<uint8_t>((len >> 8) & 0xFFu),
			static_cast<uint8_t>(len & 0xFFu),
		};
		return writeAll(hdr, 4) && (len == 0 || writeAll(json.data(), len));
	};

	while (m_running.load()) {
		uint8_t hdr[4] = {};
		if (!readAll(hdr, 4))
			break;
		const uint32_t len =
			(static_cast<uint32_t>(hdr[0]) << 24) |
			(static_cast<uint32_t>(hdr[1]) << 16) |
			(static_cast<uint32_t>(hdr[2]) << 8) |
			static_cast<uint32_t>(hdr[3]);
		if (len == 0 || len > kMaxFrameBytes)
			break;
		std::string reqStr(len, '\0');
		if (!readAll(&reqStr[0], len))
			break;

		minijson::Value req;
		std::string parseErr;
		minijson::Value resp = minijson::Value::MakeObject();
		resp.Set("jsonrpc", "2.0");

		if (!minijson::Parse(reqStr, req, &parseErr) || !req.IsObject()) {
			resp.Set("id", nullptr);
			minijson::Value errObj = minijson::Value::MakeObject();
			errObj.Set("code", -32700);
			errObj.Set("message", "parse error: " + parseErr);
			resp.Set("error", std::move(errObj));
			if (!sendResp(resp.Dump())) break;
			continue;
		}

		const minijson::Value* idVal = req.Find("id");
		resp.Set("id", idVal ? *idVal : minijson::Value(nullptr));

		const minijson::Value* methodVal = req.Find("method");
		if (!methodVal || !methodVal->IsString()) {
			minijson::Value errObj = minijson::Value::MakeObject();
			errObj.Set("code", -32600);
			errObj.Set("message", "missing method");
			resp.Set("error", std::move(errObj));
			if (!sendResp(resp.Dump())) break;
			continue;
		}

		const minijson::Value* paramsVal = req.Find("params");
		minijson::Value emptyParams = minijson::Value::MakeObject();
		const minijson::Value& params = paramsVal ? *paramsVal : emptyParams;

		minijson::Value result = minijson::Value::MakeObject();
		std::string errCode, errMsg;
		const bool ok = m_handler && m_handler(methodVal->AsString(), params, result, errCode, errMsg);
		if (ok) {
			resp.Set("result", std::move(result));
		} else {
			minijson::Value errObj = minijson::Value::MakeObject();
			errObj.Set("code", -32000);
			errObj.Set("message", errMsg.empty() ? (errCode.empty() ? "error" : errCode) : errMsg);
			minijson::Value data = minijson::Value::MakeObject();
			data.Set("code", errCode.empty() ? "internal_error" : errCode);
			errObj.Set("data", std::move(data));
			resp.Set("error", std::move(errObj));
		}

		if (!sendResp(resp.Dump()))
			break;
	}

	DisconnectNamedPipe(pipe);
	CloseHandle(pipe);
	std::lock_guard<std::mutex> lk(m_clientsMutex);
	m_activePipes.erase(std::remove(m_activePipes.begin(), m_activePipes.end(), pipe), m_activePipes.end());
}

// ---------------- LocalIpcClient ----------------

LocalIpcClient::LocalIpcClient() = default;

LocalIpcClient::~LocalIpcClient()
{
	Close();
}

bool LocalIpcClient::Connect(const std::wstring& pipeName, int waitTimeoutMs, std::string* errorOut)
{
	Close();
	const ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(waitTimeoutMs > 0 ? waitTimeoutMs : 1);
	for (;;) {
		HANDLE h = CreateFileW(
			pipeName.c_str(),
			GENERIC_READ | GENERIC_WRITE,
			0,
			nullptr,
			OPEN_EXISTING,
			0,
			nullptr);
		if (h != INVALID_HANDLE_VALUE) {
			m_pipe = h;
			return true;
		}
		const DWORD err = GetLastError();
		if (err == ERROR_PIPE_BUSY) {
			const ULONGLONG now = GetTickCount64();
			if (now >= deadline) {
				if (errorOut) *errorOut = "timed out waiting for busy pipe";
				return false;
			}
			WaitNamedPipeW(pipeName.c_str(), static_cast<DWORD>(std::min<ULONGLONG>(200, deadline - now)));
			continue;
		}
		if (GetTickCount64() >= deadline) {
			if (errorOut) *errorOut = "failed to connect to pipe, error " + std::to_string(err);
			return false;
		}
		Sleep(50);
	}
}

void LocalIpcClient::Close()
{
	std::lock_guard<std::mutex> lk(m_mu);
	if (m_pipe != INVALID_HANDLE_VALUE) {
		CloseHandle(m_pipe);
		m_pipe = INVALID_HANDLE_VALUE;
	}
}

bool LocalIpcClient::Call(const std::string& method,
                          const minijson::Value& params,
                          minijson::Value& resultOut,
                          std::string* errorCodeOut,
                          std::string* errorMsgOut)
{
	std::lock_guard<std::mutex> lk(m_mu);
	if (m_pipe == INVALID_HANDLE_VALUE) {
		if (errorCodeOut) *errorCodeOut = "not_connected";
		if (errorMsgOut) *errorMsgOut = "IPC pipe not connected";
		return false;
	}

	minijson::Value req = minijson::Value::MakeObject();
	req.Set("jsonrpc", "2.0");
	req.Set("id", m_nextId++);
	req.Set("method", method);
	req.Set("params", params);

	if (!WriteFrame(m_pipe, req.Dump())) {
		if (errorCodeOut) *errorCodeOut = "disconnected";
		if (errorMsgOut) *errorMsgOut = "failed to write IPC request";
		return false;
	}

	std::string respStr;
	if (!ReadFrame(m_pipe, respStr)) {
		if (errorCodeOut) *errorCodeOut = "disconnected";
		if (errorMsgOut) *errorMsgOut = "failed to read IPC response";
		return false;
	}

	minijson::Value resp;
	std::string parseErr;
	if (!minijson::Parse(respStr, resp, &parseErr) || !resp.IsObject()) {
		if (errorCodeOut) *errorCodeOut = "protocol_error";
		if (errorMsgOut) *errorMsgOut = "invalid JSON-RPC response: " + parseErr;
		return false;
	}

	if (const minijson::Value* err = resp.Find("error")) {
		if (errorMsgOut) {
			const auto* msg = err->Find("message");
			*errorMsgOut = (msg && msg->IsString()) ? msg->AsString() : "RPC error";
		}
		if (errorCodeOut) {
			const auto* data = err->Find("data");
			const auto* code = data ? data->Find("code") : nullptr;
			*errorCodeOut = (code && code->IsString()) ? code->AsString() : "rpc_error";
		}
		return false;
	}

	if (const minijson::Value* res = resp.Find("result"))
		resultOut = *res;
	else
		resultOut = minijson::Value::MakeObject();
	return true;
}

} // namespace localipc

#endif // _WIN32
