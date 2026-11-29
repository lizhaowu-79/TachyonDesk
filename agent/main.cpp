// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

// TachyonAgent.exe — lightweight pure-C++ MCP Server (stdio) & CLI frontend
// for the TachyonDesk multi-machine local Agent Hub (TachyonViewer.exe /agentd).
// See docs/agent-design.md section 5.

#include <winsock2.h>
#include <windows.h>
#include <wincred.h>
#include <fcntl.h>
#include <io.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "common/LocalIpc.h"
#include "common/MiniJson.h"

#pragma comment(lib, "advapi32.lib")

using namespace minijson;
using namespace localipc;

namespace {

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

bool WriteAliasSecret(const wchar_t* prefix, const std::string& alias, const std::string& secret)
{
	if (alias.empty() || secret.empty() || secret.size() > 512)
		return false;
	const std::wstring target = std::wstring(L"tachyondesk:") + prefix + L":" + Utf8ToWide(alias);
	CREDENTIALW cred = {};
	cred.Type = CRED_TYPE_GENERIC;
	cred.TargetName = const_cast<LPWSTR>(target.c_str());
	cred.Persist = CRED_PERSIST_LOCAL_MACHINE;
	cred.CredentialBlobSize = static_cast<DWORD>(secret.size());
	cred.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char*>(secret.data()));
	cred.UserName = const_cast<LPWSTR>(L"TachyonDesk");
	return CredWriteW(&cred, 0) != FALSE;
}

std::string PromptHiddenSecret(const char* prompt)
{
	std::fprintf(stderr, "%s", prompt);
	std::fflush(stderr);
	HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
	DWORD oldMode = 0;
	const bool isConsole = hIn && GetConsoleMode(hIn, &oldMode);
	if (isConsole)
		SetConsoleMode(hIn, oldMode & ~ENABLE_ECHO_INPUT);
	std::string line;
	std::getline(std::cin, line);
	if (isConsole) {
		SetConsoleMode(hIn, oldMode);
		std::fprintf(stderr, "\n");
	}
	if (!line.empty() && line.back() == '\r')
		line.pop_back();
	return line;
}

bool LaunchHubProcess(std::string* errOut)
{
	wchar_t exePath[MAX_PATH] = {};
	const DWORD n = GetModuleFileNameW(nullptr, exePath, ARRAYSIZE(exePath));
	if (n == 0 || n >= ARRAYSIZE(exePath)) {
		if (errOut) *errOut = "failed to resolve TachyonAgent.exe path";
		return false;
	}
	std::wstring dir(exePath, n);
	const size_t slash = dir.find_last_of(L"\\/");
	if (slash != std::wstring::npos)
		dir.resize(slash + 1);

	const std::wstring viewerExe = dir + L"TachyonViewer.exe";
	if (GetFileAttributesW(viewerExe.c_str()) == INVALID_FILE_ATTRIBUTES) {
		if (errOut) *errOut = "TachyonViewer.exe not found next to TachyonAgent.exe";
		return false;
	}
	std::wstring cmd = L"\"" + viewerExe + L"\" /agentd";
	STARTUPINFOW si = {};
	si.cb = sizeof(si);
	PROCESS_INFORMATION pi = {};
	if (!CreateProcessW(viewerExe.c_str(), &cmd[0], nullptr, nullptr, FALSE,
		DETACHED_PROCESS, nullptr, dir.c_str(), &si, &pi)) {
		if (errOut) *errOut = "failed to launch TachyonViewer.exe /agentd, error " + std::to_string(GetLastError());
		return false;
	}
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return true;
}

bool ConnectOrStartHub(LocalIpcClient& cli, bool autoStart, std::string* errOut)
{
	const std::wstring pipe = DefaultPipeName();
	if (cli.Connect(pipe, 250, errOut))
		return true;
	if (!autoStart)
		return false;
	std::string launchErr;
	if (!LaunchHubProcess(&launchErr)) {
		if (errOut) *errOut = launchErr;
		return false;
	}
	return cli.Connect(pipe, 5000, errOut);
}

// ---------------- MCP Server (stdio JSON-RPC 2.0) ----------------

Value MakeProp(const char* type, const char* desc)
{
	Value o = Value::MakeObject();
	o.Set("type", type);
	o.Set("description", desc);
	return o;
}

Value MakeToolDef(const char* name, const char* desc, Value props, const std::vector<std::string>& required = {})
{
	Value t = Value::MakeObject();
	t.Set("name", name);
	t.Set("description", desc);
	Value schema = Value::MakeObject();
	schema.Set("type", "object");
	schema.Set("properties", std::move(props));
	if (!required.empty()) {
		Value req = Value::MakeArray();
		for (const auto& r : required) req.Push(r);
		schema.Set("required", std::move(req));
	}
	t.Set("inputSchema", std::move(schema));
	return t;
}

Value BuildMcpToolsList()
{
	Value tools = Value::MakeArray();

	{
		Value p = Value::MakeObject();
		tools.Push(MakeToolDef("tachyon_machine_list",
			"List all configured remote Windows machines (aliases, descriptions, tags, connection status).",
			std::move(p)));
	}
	{
		Value p = Value::MakeObject();
		p.Set("target", MakeProp("string", "Machine alias from machines.ini or host:port"));
		p.Set("headless", MakeProp("boolean", "Keep remote desktop window hidden in background (default true)"));
		tools.Push(MakeToolDef("tachyon_session_open",
			"Connect to a remote Windows machine and open a managed session.",
			std::move(p), { "target" }));
	}
	{
		Value p = Value::MakeObject();
		tools.Push(MakeToolDef("tachyon_session_list", "List active remote sessions.", std::move(p)));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		tools.Push(MakeToolDef("tachyon_session_close", "Disconnect and close a remote session.", std::move(p), { "session" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		tools.Push(MakeToolDef("tachyon_session_show", "Show the remote desktop viewer window for live supervision.", std::move(p), { "session" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		tools.Push(MakeToolDef("tachyon_session_hide", "Hide the remote desktop viewer window back to background.", std::move(p), { "session" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		p.Set("command", MakeProp("string", "Command to execute on the remote Windows machine"));
		p.Set("shell", MakeProp("string", "Shell: powershell (default), pwsh, cmd, or raw"));
		p.Set("cwd", MakeProp("string", "Optional working directory on the remote machine"));
		p.Set("timeout_ms", MakeProp("integer", "Timeout in milliseconds (default 30000)"));
		p.Set("max_output_bytes", MakeProp("integer", "Maximum output bytes to return"));
		tools.Push(MakeToolDef("tachyon_shell_exec",
			"Execute a command synchronously on a remote Windows machine (no remote Agent CLI needed).",
			std::move(p), { "session", "command" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		p.Set("command", MakeProp("string", "Command to run asynchronously"));
		p.Set("shell", MakeProp("string", "powershell, pwsh, cmd, or raw"));
		p.Set("cwd", MakeProp("string", "Optional working directory"));
		tools.Push(MakeToolDef("tachyon_shell_start", "Start a long-running remote shell job.", std::move(p), { "session", "command" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		p.Set("job_id", MakeProp("integer", "Job ID returned by tachyon_shell_start"));
		p.Set("wait_ms", MakeProp("integer", "Optional long-poll wait in milliseconds"));
		tools.Push(MakeToolDef("tachyon_shell_poll", "Read incremental stdout/stderr and status of a remote shell job.", std::move(p), { "session", "job_id" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		p.Set("job_id", MakeProp("integer", "Job ID"));
		p.Set("data", MakeProp("string", "Text to write to stdin"));
		p.Set("eof", MakeProp("boolean", "Close stdin after writing"));
		tools.Push(MakeToolDef("tachyon_shell_write", "Write to stdin of a running remote shell job.", std::move(p), { "session", "job_id" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		p.Set("job_id", MakeProp("integer", "Job ID to terminate (kills entire process tree)"));
		tools.Push(MakeToolDef("tachyon_shell_kill", "Terminate a running remote shell job and its child processes.", std::move(p), { "session", "job_id" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		p.Set("path", MakeProp("string", "Remote Windows directory path (e.g. C:\\Users)"));
		tools.Push(MakeToolDef("tachyon_file_list", "List files and subdirectories in a remote Windows directory.", std::move(p), { "session", "path" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		p.Set("path", MakeProp("string", "Remote Windows file path"));
		p.Set("start_line", MakeProp("integer", "1-based starting line number (optional)"));
		p.Set("max_lines", MakeProp("integer", "Maximum number of lines to read (optional)"));
		p.Set("max_bytes", MakeProp("integer", "Maximum bytes to read (default 262144)"));
		tools.Push(MakeToolDef("tachyon_file_read", "Read a remote text file (optionally by line range).", std::move(p), { "session", "path" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		p.Set("path", MakeProp("string", "Remote Windows file path"));
		p.Set("content", MakeProp("string", "UTF-8 file content to write atomically"));
		p.Set("overwrite", MakeProp("boolean", "Overwrite if exists (default true)"));
		tools.Push(MakeToolDef("tachyon_file_write", "Atomically write UTF-8 text to a remote file.", std::move(p), { "session", "path", "content" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		p.Set("path", MakeProp("string", "Remote file or directory path to delete"));
		tools.Push(MakeToolDef("tachyon_file_delete", "Delete a remote file or directory.", std::move(p), { "session", "path" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		p.Set("local_path", MakeProp("string", "Local file path"));
		p.Set("remote_path", MakeProp("string", "Remote destination file path"));
		tools.Push(MakeToolDef("tachyon_file_upload", "Upload a local file to the remote machine.", std::move(p), { "session", "local_path", "remote_path" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		p.Set("remote_path", MakeProp("string", "Remote source file path"));
		p.Set("local_path", MakeProp("string", "Local destination file path"));
		tools.Push(MakeToolDef("tachyon_file_download", "Download a remote file to the local machine.", std::move(p), { "session", "remote_path", "local_path" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		p.Set("max_long_edge", MakeProp("integer", "Resize longest edge to this many pixels (default 1280, 0=original)"));
		p.Set("som", MakeProp("boolean", "Overlay Set-of-Mark numbered UIA element boxes and return elements list (default false)"));
		tools.Push(MakeToolDef("tachyon_gui_screenshot",
			"Capture a screenshot of the remote desktop or locked window and return image + coordinate mapping.",
			std::move(p), { "session" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		p.Set("hwnd", MakeProp("integer", "Optional window handle (0 = foreground window)"));
		p.Set("max_depth", MakeProp("integer", "Max UIA tree traversal depth (default 8)"));
		p.Set("max_nodes", MakeProp("integer", "Max elements to return (default 400)"));
		tools.Push(MakeToolDef("tachyon_gui_ui_tree",
			"Inspect the Windows UI Automation (UIA) control tree of the foreground or specified remote window.",
			std::move(p), { "session" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		p.Set("mode", MakeProp("string", "'change' (wait for screen to change) or 'idle' (wait for screen to stabilize)"));
		p.Set("timeout_ms", MakeProp("integer", "Timeout in milliseconds (default 10000)"));
		p.Set("stable_ms", MakeProp("integer", "Required quiet duration for mode='idle' (default 600)"));
		tools.Push(MakeToolDef("tachyon_gui_wait",
			"Wait for the remote screen to change or stabilize after an action.",
			std::move(p), { "session" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		tools.Push(MakeToolDef("tachyon_gui_windows", "List top-level windows on the remote Windows desktop.", std::move(p), { "session" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		p.Set("hwnd", MakeProp("integer", "Window handle from tachyon_gui_windows (0 to unlock)"));
		tools.Push(MakeToolDef("tachyon_gui_lock_window", "Lock capture and input isolation to a single remote window.", std::move(p), { "session", "hwnd" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		p.Set("hwnd", MakeProp("integer", "Window handle"));
		p.Set("action", MakeProp("string", "focus, restore, minimize, maximize, or close"));
		tools.Push(MakeToolDef("tachyon_gui_window_action", "Focus, restore, minimize, maximize, or close a remote window.", std::move(p), { "session", "hwnd", "action" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		p.Set("x", MakeProp("number", "X coordinate"));
		p.Set("y", MakeProp("number", "Y coordinate"));
		p.Set("button", MakeProp("string", "left (default), right, or middle"));
		p.Set("clicks", MakeProp("integer", "1 (default) or 2 for double-click"));
		p.Set("screenshot_id", MakeProp("string", "Optional screenshot_id to map image coordinates automatically"));
		tools.Push(MakeToolDef("tachyon_gui_click", "Click at (x, y) on the remote desktop or locked window.", std::move(p), { "session", "x", "y" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		p.Set("text", MakeProp("string", "UTF-8 text to type natively via Windows SendInput(KEYEVENTF_UNICODE)"));
		p.Set("press_enter", MakeProp("boolean", "Press Enter after typing (default false)"));
		tools.Push(MakeToolDef("tachyon_gui_type", "Type Unicode text (supports Chinese/symbols/emoji) on the remote machine.", std::move(p), { "session", "text" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		Value keysProp = Value::MakeObject();
		keysProp.Set("type", "array");
		keysProp.Set("description", "Key sequence e.g. [\"ctrl\", \"s\"] or [\"alt\", \"tab\"]");
		p.Set("keys", std::move(keysProp));
		tools.Push(MakeToolDef("tachyon_gui_hotkey", "Send a keyboard shortcut / hotkey chord to the remote machine.", std::move(p), { "session", "keys" }));
	}
	{
		Value p = Value::MakeObject();
		p.Set("session", MakeProp("string", "Session ID or machine alias"));
		p.Set("text", MakeProp("string", "If provided, sets remote clipboard text; if omitted, reads remote clipboard text"));
		tools.Push(MakeToolDef("tachyon_clipboard", "Get or set remote plain-text clipboard without affecting local clipboard.", std::move(p), { "session" }));
	}

	Value res = Value::MakeObject();
	res.Set("tools", std::move(tools));
	return res;
}

std::string MapMcpToolToRpcMethod(const std::string& tool, const Value& args)
{
	if (tool == "tachyon_machine_list") return "machine.list";
	if (tool == "tachyon_session_open") return "session.open";
	if (tool == "tachyon_session_list") return "session.list";
	if (tool == "tachyon_session_close") return "session.close";
	if (tool == "tachyon_session_show") return "session.show";
	if (tool == "tachyon_session_hide") return "session.hide";
	if (tool == "tachyon_shell_exec") return "shell.exec";
	if (tool == "tachyon_shell_start") return "shell.start";
	if (tool == "tachyon_shell_poll") return "shell.poll";
	if (tool == "tachyon_shell_write") return "shell.write";
	if (tool == "tachyon_shell_kill") return "shell.kill";
	if (tool == "tachyon_file_list") return "file.list";
	if (tool == "tachyon_file_read") return "file.read";
	if (tool == "tachyon_file_write") return "file.write";
	if (tool == "tachyon_file_delete") return "file.delete";
	if (tool == "tachyon_file_upload") return "file.upload";
	if (tool == "tachyon_file_download") return "file.download";
	if (tool == "tachyon_gui_screenshot") return "gui.screenshot";
	if (tool == "tachyon_gui_ui_tree") return "gui.ui_tree";
	if (tool == "tachyon_gui_wait") return "gui.wait";
	if (tool == "tachyon_gui_windows") return "gui.windows";
	if (tool == "tachyon_gui_lock_window") {
		const auto* hv = args.Find("hwnd");
		return (hv && hv->AsInt(0) == 0) ? "gui.unlock_window" : "gui.lock_window";
	}
	if (tool == "tachyon_gui_window_action") return "gui.window_action";
	if (tool == "tachyon_gui_click") return "gui.click";
	if (tool == "tachyon_gui_type") return "gui.type";
	if (tool == "tachyon_gui_hotkey") return "gui.hotkey";
	if (tool == "tachyon_clipboard") {
		return args.Has("text") ? "clipboard.set" : "clipboard.get";
	}
	return {};
}

int RunMcpServer()
{
	_setmode(_fileno(stdout), _O_BINARY);
	LocalIpcClient ipc;

	auto sendJson = [](const Value& v) {
		const std::string line = v.Dump() + "\n";
		std::fwrite(line.data(), 1, line.size(), stdout);
		std::fflush(stdout);
	};

	std::string line;
	while (std::getline(std::cin, line)) {
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		if (line.empty())
			continue;

		Value req;
		std::string err;
		if (!Parse(line, req, &err) || !req.IsObject())
			continue;

		const Value* id = req.Find("id");
		const Value* m = req.Find("method");
		if (!m || !m->IsString())
			continue;
		const std::string method = m->AsString();

		// Notifications have no id and expect no reply.
		if (!id)
			continue;

		Value resp = Value::MakeObject();
		resp.Set("jsonrpc", "2.0");
		resp.Set("id", *id);

		if (method == "initialize") {
			Value res = Value::MakeObject();
			res.Set("protocolVersion", "2024-11-05");
			Value caps = Value::MakeObject();
			caps.Set("tools", Value::MakeObject());
			res.Set("capabilities", std::move(caps));
			Value info = Value::MakeObject();
			info.Set("name", "tachyondesk");
			info.Set("version", "0.1.0");
			res.Set("serverInfo", std::move(info));
			resp.Set("result", std::move(res));
			sendJson(resp);
			continue;
		}
		if (method == "ping") {
			resp.Set("result", Value::MakeObject());
			sendJson(resp);
			continue;
		}
		if (method == "tools/list") {
			resp.Set("result", BuildMcpToolsList());
			sendJson(resp);
			continue;
		}
		if (method == "tools/call") {
			const Value* params = req.Find("params");
			const Value* nameVal = params ? params->Find("name") : nullptr;
			const Value* argsVal = params ? params->Find("arguments") : nullptr;
			const std::string toolName = (nameVal && nameVal->IsString()) ? nameVal->AsString() : "";
			Value args = (argsVal && argsVal->IsObject()) ? *argsVal : Value::MakeObject();

			const std::string rpcMethod = MapMcpToolToRpcMethod(toolName, args);
			if (rpcMethod.empty()) {
				Value errObj = Value::MakeObject();
				errObj.Set("code", -32601);
				errObj.Set("message", "unknown tool: " + toolName);
				resp.Set("error", std::move(errObj));
				sendJson(resp);
				continue;
			}
			if (toolName == "tachyon_gui_screenshot")
				args.Set("return_base64", true);

			std::string connErr;
			if (!ipc.IsConnected() && !ConnectOrStartHub(ipc, true, &connErr)) {
				Value toolRes = Value::MakeObject();
				toolRes.Set("isError", true);
				Value content = Value::MakeArray();
				Value tb = Value::MakeObject();
				tb.Set("type", "text");
				tb.Set("text", "Failed to connect to TachyonDesk Agent Hub: " + connErr);
				content.Push(std::move(tb));
				toolRes.Set("content", std::move(content));
				resp.Set("result", std::move(toolRes));
				sendJson(resp);
				continue;
			}

			Value rpcRes;
			std::string ec, em;
			bool ok = ipc.Call(rpcMethod, args, rpcRes, &ec, &em);
			if (!ok && ec == "disconnected") {
				ipc.Close();
				if (ConnectOrStartHub(ipc, true, &connErr))
					ok = ipc.Call(rpcMethod, args, rpcRes, &ec, &em);
			}

			Value toolRes = Value::MakeObject();
			Value content = Value::MakeArray();
			if (!ok) {
				toolRes.Set("isError", true);
				Value tb = Value::MakeObject();
				tb.Set("type", "text");
				tb.Set("text", "[" + ec + "] " + em);
				content.Push(std::move(tb));
			} else if (toolName == "tachyon_gui_screenshot" && rpcRes.Find("base64")) {
				Value img = Value::MakeObject();
				img.Set("type", "image");
				img.Set("data", rpcRes.Find("base64")->AsString());
				img.Set("mimeType", rpcRes.Find("mime_type") ? rpcRes.Find("mime_type")->AsString() : "image/jpeg");
				content.Push(std::move(img));

				// Include compact coordinate metadata without repeating base64.
				Value meta = Value::MakeObject();
				for (const auto& kv : rpcRes.AsObject()) {
					if (kv.first != "base64")
						meta.Set(kv.first, kv.second);
				}
				Value tb = Value::MakeObject();
				tb.Set("type", "text");
				tb.Set("text", meta.Dump());
				content.Push(std::move(tb));
			} else {
				Value tb = Value::MakeObject();
				tb.Set("type", "text");
				tb.Set("text", rpcRes.Dump());
				content.Push(std::move(tb));
			}
			toolRes.Set("content", std::move(content));
			resp.Set("result", std::move(toolRes));
			sendJson(resp);
			continue;
		}

		Value errObj = Value::MakeObject();
		errObj.Set("code", -32601);
		errObj.Set("message", "method not found: " + method);
		resp.Set("error", std::move(errObj));
		sendJson(resp);
	}
	return 0;
}

void PrintUsage()
{
	std::printf(
		"TachyonAgent - TachyonDesk AI Agent MCP Server & CLI\n\n"
		"Usage:\n"
		"  TachyonAgent.exe mcp\n"
		"  TachyonAgent.exe hub <status|start|stop>\n"
		"  TachyonAgent.exe machine list\n"
		"  TachyonAgent.exe machine add <alias> --host <h> [--port 5701] [--repeater h:p --repeater-id ID:x] [--encryption tls|none] [--desc ...] [--approval confirm_dangerous|auto|step_by_step]\n"
		"  TachyonAgent.exe machine remove <alias>\n"
		"  TachyonAgent.exe machine set-password <alias>\n"
		"  TachyonAgent.exe machine set-token <alias>\n"
		"  TachyonAgent.exe session <list|open|close|status|show|hide|pause|resume> [target|session]\n"
		"  TachyonAgent.exe exec <session> <command> [--shell powershell|pwsh|cmd|raw] [--cwd <dir>] [--timeout-ms 30000]\n"
		"  TachyonAgent.exe file <roots|ls|stat|read|write|mkdir|rename|rm|upload|download> <session> ...\n"
		"  TachyonAgent.exe gui <screenshot|windows|lock|unlock|click|type|hotkey> <session> ...\n"
		"  TachyonAgent.exe clipboard <get|set> <session> [text]\n");
}

int DoRpcCli(const std::string& method, const Value& params, bool autoStart = true)
{
	LocalIpcClient cli;
	std::string err;
	if (!ConnectOrStartHub(cli, autoStart, &err)) {
		std::fprintf(stderr, "error: %s\n", err.c_str());
		return 1;
	}
	Value res;
	std::string ec, em;
	if (!cli.Call(method, params, res, &ec, &em)) {
		std::fprintf(stderr, "error [%s]: %s\n", ec.c_str(), em.c_str());
		return 1;
	}
	std::printf("%s\n", res.Dump().c_str());
	return 0;
}

} // namespace

int main(int argc, char** argv)
{
	SetConsoleOutputCP(CP_UTF8);
	SetConsoleCP(CP_UTF8);

	if (argc < 2) {
		PrintUsage();
		return 1;
	}

	const std::string cmd = argv[1];
	if (cmd == "mcp")
		return RunMcpServer();
	if (cmd == "-h" || cmd == "--help" || cmd == "help") {
		PrintUsage();
		return 0;
	}

	if (cmd == "hub" && argc >= 3) {
		const std::string sub = argv[2];
		if (sub == "status") return DoRpcCli("hub.status", Value::MakeObject(), false);
		if (sub == "start") return DoRpcCli("hub.status", Value::MakeObject(), true);
		if (sub == "stop") return DoRpcCli("hub.stop", Value::MakeObject(), false);
	}

	if (cmd == "machine" && argc >= 3) {
		const std::string sub = argv[2];
		if (sub == "list") return DoRpcCli("machine.list", Value::MakeObject());
		if (sub == "remove" && argc >= 4) {
			Value p = Value::MakeObject();
			p.Set("alias", argv[3]);
			return DoRpcCli("machine.remove", p);
		}
		if (sub == "set-password" && argc >= 4) {
			const std::string pw = PromptHiddenSecret("Enter VNC password: ");
			if (!WriteAliasSecret(L"machine-vnc", argv[3], pw)) {
				std::fprintf(stderr, "error: failed to store password in Windows Credential Manager\n");
				return 1;
			}
			std::printf("{\"saved\":true,\"alias\":\"%s\"}\n", argv[3]);
			return 0;
		}
		if (sub == "set-token" && argc >= 4) {
			const std::string tok = PromptHiddenSecret("Enter AgentToken: ");
			if (!WriteAliasSecret(L"agent-token", argv[3], tok)) {
				std::fprintf(stderr, "error: failed to store AgentToken in Windows Credential Manager\n");
				return 1;
			}
			std::printf("{\"saved\":true,\"alias\":\"%s\"}\n", argv[3]);
			return 0;
		}
		if (sub == "add" && argc >= 4) {
			Value p = Value::MakeObject();
			p.Set("alias", argv[3]);
			for (int i = 4; i + 1 < argc; i += 2) {
				const std::string flag = argv[i];
				const std::string val = argv[i + 1];
				if (flag == "--host") p.Set("host", val);
				else if (flag == "--port") p.Set("port", std::stoi(val));
				else if (flag == "--repeater") p.Set("repeater", val);
				else if (flag == "--repeater-id") p.Set("repeater_id", val);
				else if (flag == "--encryption") p.Set("encryption", val);
				else if (flag == "--desc") p.Set("description", val);
				else if (flag == "--approval") p.Set("approval", val);
				else if (flag == "--cwd") p.Set("default_cwd", val);
			}
			return DoRpcCli("machine.add", p);
		}
	}

	if (cmd == "session" && argc >= 3) {
		const std::string sub = argv[2];
		Value p = Value::MakeObject();
		if (sub == "list") return DoRpcCli("session.list", p);
		if (sub == "open" && argc >= 4) {
			p.Set("target", argv[3]);
			for (int i = 4; i < argc; ++i) {
				if (std::strcmp(argv[i], "--show") == 0) p.Set("headless", false);
			}
			return DoRpcCli("session.open", p);
		}
		if (argc >= 4) p.Set("session", argv[3]);
		if (sub == "close" || sub == "status" || sub == "show" || sub == "hide" || sub == "pause" || sub == "resume")
			return DoRpcCli("session." + sub, p);
	}

	if (cmd == "exec" && argc >= 4) {
		Value p = Value::MakeObject();
		p.Set("session", argv[2]);
		p.Set("command", argv[3]);
		for (int i = 4; i + 1 < argc; i += 2) {
			const std::string flag = argv[i];
			const std::string val = argv[i + 1];
			if (flag == "--shell") p.Set("shell", val);
			else if (flag == "--cwd") p.Set("cwd", val);
			else if (flag == "--timeout-ms") p.Set("timeout_ms", std::stoi(val));
		}
		return DoRpcCli("shell.exec", p);
	}

	if (cmd == "file" && argc >= 4) {
		const std::string sub = argv[2];
		Value p = Value::MakeObject();
		p.Set("session", argv[3]);
		if (sub == "roots") return DoRpcCli("file.roots", p);
		if (sub == "ls" && argc >= 5) { p.Set("path", argv[4]); return DoRpcCli("file.list", p); }
		if (sub == "stat" && argc >= 5) { p.Set("path", argv[4]); return DoRpcCli("file.stat", p); }
		if (sub == "read" && argc >= 5) { p.Set("path", argv[4]); return DoRpcCli("file.read", p); }
		if (sub == "write" && argc >= 6) { p.Set("path", argv[4]); p.Set("content", argv[5]); return DoRpcCli("file.write", p); }
		if (sub == "mkdir" && argc >= 5) { p.Set("path", argv[4]); return DoRpcCli("file.mkdir", p); }
		if (sub == "rename" && argc >= 6) { p.Set("path", argv[4]); p.Set("new_path", argv[5]); return DoRpcCli("file.rename", p); }
		if (sub == "rm" && argc >= 5) { p.Set("path", argv[4]); return DoRpcCli("file.delete", p); }
		if (sub == "upload" && argc >= 6) { p.Set("local_path", argv[4]); p.Set("remote_path", argv[5]); return DoRpcCli("file.upload", p); }
		if (sub == "download" && argc >= 6) { p.Set("remote_path", argv[4]); p.Set("local_path", argv[5]); return DoRpcCli("file.download", p); }
	}

	if (cmd == "gui" && argc >= 4) {
		const std::string sub = argv[2];
		Value p = Value::MakeObject();
		p.Set("session", argv[3]);
		if (sub == "screenshot") {
			for (int i = 4; i < argc; ++i) {
				if (std::strcmp(argv[i], "--max-edge") == 0 && i + 1 < argc) p.Set("max_long_edge", std::stoi(argv[++i]));
				else if (std::strcmp(argv[i], "--som") == 0) p.Set("som", true);
			}
			return DoRpcCli("gui.screenshot", p);
		}
		if (sub == "ui-tree") {
			for (int i = 4; i + 1 < argc; i += 2) {
				if (std::strcmp(argv[i], "--hwnd") == 0) p.Set("hwnd", static_cast<int64_t>(std::stoll(argv[i + 1])));
				else if (std::strcmp(argv[i], "--max-depth") == 0) p.Set("max_depth", std::stoi(argv[i + 1]));
				else if (std::strcmp(argv[i], "--max-nodes") == 0) p.Set("max_nodes", std::stoi(argv[i + 1]));
			}
			return DoRpcCli("gui.ui_tree", p);
		}
		if (sub == "wait") {
			for (int i = 4; i + 1 < argc; i += 2) {
				if (std::strcmp(argv[i], "--mode") == 0) p.Set("mode", argv[i + 1]);
				else if (std::strcmp(argv[i], "--timeout-ms") == 0) p.Set("timeout_ms", std::stoi(argv[i + 1]));
				else if (std::strcmp(argv[i], "--stable-ms") == 0) p.Set("stable_ms", std::stoi(argv[i + 1]));
			}
			return DoRpcCli("gui.wait", p);
		}
		if (sub == "windows") return DoRpcCli("gui.windows", p);
		if (sub == "lock" && argc >= 5) { p.Set("hwnd", static_cast<int64_t>(std::stoll(argv[4]))); return DoRpcCli("gui.lock_window", p); }
		if (sub == "unlock") return DoRpcCli("gui.unlock_window", p);
		if (sub == "click" && argc >= 6) { p.Set("x", std::stoi(argv[4])); p.Set("y", std::stoi(argv[5])); return DoRpcCli("gui.click", p); }
		if (sub == "type" && argc >= 5) {
			p.Set("text", argv[4]);
			for (int i = 5; i < argc; ++i) {
				if (std::strcmp(argv[i], "--enter") == 0) p.Set("press_enter", true);
			}
			return DoRpcCli("gui.type", p);
		}
		if (sub == "hotkey" && argc >= 5) {
			Value keys = Value::MakeArray();
			for (int i = 4; i < argc; ++i) keys.Push(argv[i]);
			p.Set("keys", std::move(keys));
			return DoRpcCli("gui.hotkey", p);
		}
	}

	if (cmd == "clipboard" && argc >= 4) {
		const std::string sub = argv[2];
		Value p = Value::MakeObject();
		p.Set("session", argv[3]);
		if (sub == "get") return DoRpcCli("clipboard.get", p);
		if (sub == "set" && argc >= 5) { p.Set("text", argv[4]); return DoRpcCli("clipboard.set", p); }
	}

	PrintUsage();
	return 1;
}
