<p align="center">
  <img src="docs/logo.png" alt="TachyonDesk Logo" width="120">
  <h1 align="center">TachyonDesk</h1>
  <p align="center">
    <strong>Let your local AI Agent (MCP / CLI) control remote Windows machines — with zero remote agent install.</strong><br>
    Built on a single-port, pure-C++ Windows remote desktop with native VeNCrypt TLS, remote shell, file I/O, Windows UIA tree, GPU video streaming, and single-window isolation.
  </p>
  <p align="center">
    <a href="https://github.com/lizhaowu-79/TachyonDesk/releases/latest"><img src="https://img.shields.io/github/v/release/lizhaowu-79/TachyonDesk?label=Download&color=0969da" alt="Latest Release"></a>
    <img src="https://img.shields.io/badge/Platform-Windows%2010%2F11%20x64-0078d4" alt="Windows x64">
    <img src="https://img.shields.io/badge/Protocol-RFB%20%2B%20VeNCrypt%20TLS%20%2B%20MCP-2ea44f" alt="Protocol">
    <img src="https://img.shields.io/badge/Stack-Pure%20C%2B%2B%20(Zero%20Runtime)-orange" alt="Pure C++">
    <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPL--3.0-blue" alt="GPL-3.0"></a>
  </p>
  <p align="center">
    <a href="README_CN.md">简体中文</a> ·
    <a href="https://github.com/lizhaowu-79/TachyonDesk/releases/latest">Download Release</a> ·
    <a href="BUILDING.md">Build Guide</a> ·
    <a href="SECURITY.md">Security</a> ·
    <a href="PORTABLE_MODE.md">Portable &amp; Service Modes</a> ·
    <a href="docs/design.md">Architecture (CN)</a> ·
    <a href="docs/agent-design.md">AI Agent Design (CN)</a>
  </p>
</p>

---

## Why TachyonDesk for AI Agent Computer Use?

When you run **Antigravity, Claude Code, Cursor, or Codex** on your local PC and need it to get work done on remote Windows machines (lab rigs, build servers, GPU desktops, VMs, or office PCs behind NAT), you normally have to install Python, Node.js, OpenSSH, or an Agent CLI on every remote box — and expose API keys on remote hosts.

**TachyonDesk eliminates all of that:**

- **Zero Remote Agent Install**: Remote Windows hosts run only `TachyonServer.exe` — no Python, no Node.js, no OpenSSH, and **no LLM API keys on remote machines**. Everything travels over a single TCP port (direct or relayed through `TachyonRepeater`).
- **Shell + Files + Hybrid GUI (Vision + UIA) in One Toolset**: A tiny ~370 KB pure-C++ `TachyonAgent.exe` (MCP stdio + CLI) gives your local AI:
  - **Streaming Remote Shell** (PowerShell / pwsh / cmd with forced UTF-8 output and Windows Job Object process-tree cleanup);
  - **Structured Remote File I/O** (list, line-range read, atomic write, upload/download);
  - **Remote GUI Control** (on-demand scaled screenshots, **Windows UI Automation control tree**, **Set-of-Mark numbered overlays**, frame-settle `gui.wait`, native `KEYEVENTF_UNICODE` text input for CJK/symbols, and single-window isolation).
- **Multi-Machine & Zero Credential Exposure**: Manage multiple hosts by alias (`machines.ini`); passwords and optional `AgentToken` secrets live in Windows Credential Manager — **the AI never sees plaintext credentials**.
- **Built-in Security & Human-in-the-Loop**: Native RFB **VeNCrypt 0.2 TLS** + optional `AgentToken` HMAC-SHA256 secondary auth + default `confirm_dangerous` approval prompts + one-click tray live supervision (red click-target highlight) + **instant human-override pause** the moment you click or type in the viewer window.

```mermaid
flowchart LR
    AI["Local AI Agent<br/>Antigravity / Claude Code / Cursor"] -->|MCP stdio / CLI| AG["TachyonAgent.exe<br/>(~370 KB Pure C++)"]
    AG -->|Named Pipe JSON-RPC 2.0<br/>Current-User SID DACL| HUB["TachyonViewer.exe /agentd<br/>Tray Multi-Host Hub · HITL · Supervision"]
    HUB -->|Single-Port VeNCrypt TLS<br/>Direct or TachyonRepeater| S1["Remote Windows A<br/>TachyonServer.exe"]
    HUB -->|Single-Port VeNCrypt TLS| S2["Remote Windows B<br/>TachyonServer.exe"]
```

<p align="center">
  <img src="docs/demo.gif" alt="TachyonDesk AI Agent Demo" width="840"><br>
  <sub>Live capture on a remote Windows 11 host over VeNCrypt 0.2 TLS: remote PowerShell (zero SSH/Python) → Windows UIA Set-of-Mark vision → visual click → native Chinese Unicode typing.</sub>
</p>

---

## 3-Minute Quick Start (AI Agent Remote Control)

> Download the latest prebuilt `TachyonDesk-*-win-x64.zip` from [GitHub Releases](https://github.com/lizhaowu-79/TachyonDesk/releases/latest) — portable, zero runtime dependencies.

### 1. Remote Host (`TachyonServer.exe`)
Open Server Properties → **`Agent/TLS`** tab:
- Check **Enable RFB Port TLS** (and optionally **Require RFB TLS**);
- Check **Enable AI Agent Channel** and **Allow Remote Shell Execution**;
- Optionally set an **AgentToken** for secondary HMAC-SHA256 authentication, then click **OK**.

### 2. Local Controller (`TachyonViewer.exe` + `TachyonAgent.exe` in the same folder)
Register your remote machines and store credentials securely in Windows Credential Manager:

```powershell
TachyonAgent.exe machine add gpu-01 --host 192.168.1.50 --port 5701 --encryption tls --desc "RTX 4090 build box"
TachyonAgent.exe machine set-password gpu-01
TachyonAgent.exe machine set-token gpu-01
```

### 3. Plug into your MCP Client
Add to **Antigravity** (`~/.gemini/config/mcp_config.json`), **Claude Code / Claude Desktop**, or **Cursor**:

```json
{
  "mcpServers": {
    "tachyondesk": {
      "command": "C:\\Path\\To\\TachyonAgent.exe",
      "args": ["mcp"]
    }
  }
}
```

Then ask your AI: *"Connect to `gpu-01`, check disk space and recent logs, and take a Set-of-Mark screenshot of the desktop."*

---

## Overview & Capabilities

**TachyonDesk** is an open-source Windows remote desktop suite forked from [UltraVNC](https://github.com/ultravnc/UltraVNC) (baseline `7bd294a`) and licensed under **GPL-3.0-or-later**. While preserving full compatibility with standard RFB (VNC) and single-TCP-port deployment, TachyonDesk adds a capability-negotiated **multiplexed extension channel** (`rfbExtMsg`) with 4-level priority scheduling (Audio > Control > Video > Bulk) to deliver modern remote desktop and AI Agent control over one encrypted connection.

### Core Components
- **TachyonDesk Server (`TachyonServer.exe`)**: Windows desktop & service host (`TachyonDeskService`), supporting hybrid, portable (`tachyon.portable`), and system-service modes, with configurable native RFB VeNCrypt TLS and a built-in `Agent/TLS` properties tab.
- **TachyonDesk Viewer (`TachyonViewer.exe`)**: Native Win32 client with Simplified/Traditional Chinese & English UI support, plus `/agentd` tray-resident multi-machine AI Agent Hub mode.
- **TachyonDesk Repeater (`TachyonRepeater.exe`)**: Standalone relay server supporting Mode I/II reverse connections and automatic server-side reconnection (`[auto_reverse]`).
- **TachyonDesk Agent (`TachyonAgent.exe`)**: Lightweight (~370 KB), zero-runtime-dependency C++ console frontend combining an **MCP Server (stdio)** and **CLI** — control remote Windows hosts without installing any Agent CLI on remote machines.

### Extended Capabilities (Single TCP Port)
| Feature | Description | Status |
|---|---|---|
| **AI Agent Remote Control** | Zero-install on remote hosts; multi-machine registry (`machines.ini` + Windows Credential Manager secret isolation), `kChAgent` streaming remote shell (UTF-8 + Job Object process-tree cleanup), remote file read/write, on-demand screenshots / Windows UIA tree / Set-of-Mark overlays / frame settle wait, native Unicode input, optional `AgentToken` HMAC-SHA256 auth, `confirm_dangerous` approval prompts, live click highlight, and human override pause. | Stable |
| **Native RFB Port TLS (VeNCrypt)** | Configurable VeNCrypt 0.2 + Windows SChannel TLS encryption on the native RFB port (`EnableRfbTLS` / `RequireRfbTLS`), auto self-signed certificate generation, full `rfbExtMsg` protection, and viewer TOFU thumbprint pinning. | Stable |
| **Multiplexed Extension Channel** | Capability-negotiated `rfbExtMsg` channel with 64 KB chunking, 4-level priority queues, and RTT measurement. | Stable |
| **Bidirectional Lazy File Clipboard** | `Ctrl+C` / `Ctrl+V` files & folders between local and remote Explorer via OLE virtual files (`IStream`), streamed on demand with native progress & cancellation. | Stable |
| **GPU Video Mode (H.264 / HEVC / AV1)** | DXGI Desktop Duplication zero-copy capture + NVIDIA NVENC hardware encoding (with Media Foundation H.264 fallback for non-NVIDIA GPUs), AIMD adaptive bitrate control, remote cursor shape sync, and D3D11VA hardware decoding. | Stable (H.264/HEVC) / Experimental (AV1 & MF H.264) |
| **Single-Window Remote Control** | Capture and control a single remote window (WGC / `PrintWindow` + popup menu/dialog compositing + input filtering) in lossless zstd tile mode or NVENC video mode. | Stable |
| **Remote Audio** | WASAPI loopback capture (with optional remote local mute) + Media Foundation AAC-LC encoding + adaptive jitter-buffered playback. | Stable |
| **Modern File Manager & File-Only Mode** | Dual-pane local/remote file manager, transfer queue, resume interrupted transfers (`~tachyon-*.part`), drag remote items directly to local Explorer, and `/filemode` (no framebuffer traffic). | Stable (Core) / Experimental (Resume & Explorer DnD) |
| **Media Settings & Auto-Restore** | Configurable max bitrate, FPS (30/60/120), codec preference, audio bitrate, and automatic video/audio restoration after reconnect. | Experimental |
| **Auto Reverse Repeater** | Server-side automatic reverse connection & reconnect loop to `TachyonRepeater` via `tachyon.ini` (`[auto_reverse]`) or CLI flags. | Stable |

---

## Other Modes

### 1. Portable Mode
Create an empty file named `tachyon.portable` next to `TachyonServer.exe` to store `tachyon.ini` directly in the application folder. See [PORTABLE_MODE.md](PORTABLE_MODE.md) for hybrid and service-mode details.

### 2. File-Transfer-Only Mode
Launch `TachyonViewer.exe /filemode` (or check **File transfer only** in the connection dialog) to connect directly to the dual-pane file manager without requesting screen updates or sending keyboard/mouse input.

### 3. Automatic Reverse Connection (Repeater)
Add the following section to `tachyon.ini` on the server:
```ini
[auto_reverse]
AutoReverseEnabled=1
AutoReverseRepeaterHost=your-repeater-host
AutoReverseRepeaterPort=5500
AutoReverseId=ID:123456
AutoReverseReconnectInterval=5
```
Or pass CLI flags in application mode:
```text
TachyonServer.exe -autoreverse -repeater your-repeater-host:5500 -id:123456 -reconnect 5 -run
```

## Building from Source

TachyonDesk targets **Windows 10 / 11 (x64)** with **Visual Studio 2022 or newer** (C++ desktop workload).

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

Build outputs are placed in `build\bin\x64\Release\`. For full requirements, toolset options, and vcpkg notes, see [BUILDING.md](BUILDING.md).

## Roadmap

- [x] **AI Agent Remote Computer Control (High Priority)** — Structured, permission-scoped unified local Named Pipe API + pure C++ `TachyonAgent.exe` (MCP & CLI) with multi-machine management, native RFB VeNCrypt TLS, remote shell, file I/O, Windows UIA tree & Set-of-Mark overlays, approval prompts, and human-override pause
- [ ] **Complete non-NVIDIA hardware encoding** (AMD AMF / Intel QSV / Media Foundation H.264 & HEVC stabilization)
- [ ] **Optional UDP video transport** (same port number as TCP, with FEC / lower latency on lossy networks)
- [ ] **Microphone redirection** (Viewer -> Server audio channel)
- [ ] **Multi-monitor switching in Video Mode** & smoother DPI/HDR handling
- [x] **CI/CD & Automated Release Packaging** (GitHub Actions + portable x64 releases with SHA256)
- [ ] **Cross-platform Client exploration** (Linux / macOS headless Agent client & Viewer supporting `rfbExtMsg`)

## Security

If you expose TachyonDesk over the public internet, **always enable transport encryption** (native RFB VeNCrypt TLS or DSM plugin) or tunnel through a VPN. Please read [SECURITY.md](SECURITY.md) before deploying in production or service mode.

## License & Acknowledgments

TachyonDesk is free software distributed under the **GNU General Public License v3.0 or later** ([LICENSE](LICENSE)).

TachyonDesk is derived from [UltraVNC](https://github.com/ultravnc/UltraVNC) (Copyright © 2002–2025 UltraVNC Team Members, and 1999–2002 Vdacc-VNC & eSVNC Projects). All upstream copyright notices and GPL headers are preserved in the source tree.
