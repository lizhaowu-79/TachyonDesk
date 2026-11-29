<p align="center">
  <img src="docs/logo.png" alt="TachyonDesk Logo" width="120">
  <h1 align="center">TachyonDesk（快子桌面）</h1>
  <p align="center">
    <strong>让本地 AI Agent（MCP / CLI）免部署接管多台远程 Windows</strong><br>
    基于单端口、纯 C++ 高性能远程桌面套件：原生 VeNCrypt TLS、远程 Shell、文件读写、Windows UIA 控件树、GPU 视频流与单窗口隔离。
  </p>
  <p align="center">
    <a href="https://github.com/lizhaowu-79/TachyonDesk/releases/latest"><img src="https://img.shields.io/github/v/release/lizhaowu-79/TachyonDesk?label=Download&color=0969da" alt="Latest Release"></a>
    <img src="https://img.shields.io/badge/Platform-Windows%2010%2F11%20x64-0078d4" alt="Windows x64">
    <img src="https://img.shields.io/badge/Protocol-RFB%20%2B%20VeNCrypt%20TLS%20%2B%20MCP-2ea44f" alt="Protocol">
    <img src="https://img.shields.io/badge/Stack-Pure%20C%2B%2B%20(Zero%20Runtime)-orange" alt="Pure C++">
    <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPL--3.0-blue" alt="GPL-3.0"></a>
  </p>
  <p align="center">
    <a href="README.md">English</a> ·
    <a href="https://github.com/lizhaowu-79/TachyonDesk/releases/latest">下载预编译版</a> ·
    <a href="BUILDING.md">编译指南</a> ·
    <a href="SECURITY.md">安全须知</a> ·
    <a href="PORTABLE_MODE.md">便携与服务模式</a> ·
    <a href="docs/design.md">架构设计</a> ·
    <a href="docs/agent-design.md">AI Agent 设计</a>
  </p>
</p>

---

## 为什么选择 TachyonDesk 做 AI Agent 远程操控？

当你在本地电脑上使用 **Antigravity / Claude Code / Cursor / Codex**，却需要让 AI 操控远处的测试机、编译机、带独显的台式机或公司内网 Windows 时，通常不得不给每台远程电脑装 Python / Node / OpenSSH / Agent CLI，还要把 API Key 放到远程机器上。

**TachyonDesk 把这一切简化到了极致：**

- **远程零 Agent 部署**：被控 Windows 只需运行单个 `TachyonServer.exe` —— 无需 Python/Node、无需 OpenSSH、**无需把模型 API Key 放到远程机器**，单 TCP 端口直连或经 `TachyonRepeater` 内网穿透。
- **Shell + 文件 + GUI（视觉 + UIA 语义）三位一体**：一个仅 ~370 KB 的纯 C++ `TachyonAgent.exe`（MCP + CLI 合一）即可同时赋予本地 AI：
  - **远程流式 Shell**（PowerShell / pwsh / cmd，强制 UTF-8 防中文乱码，Windows Job Object 彻底清理子进程树）；
  - **结构化文件读写**（目录浏览、按行读取、原子写入、高速上传下载）；
  - **远程 GUI 操控**（按需缩放截图、**Windows UI Automation 控件树**、**Set-of-Mark 编号标注**、帧稳定等待、原生 `KEYEVENTF_UNICODE` 中文输入、单窗口隔离操控）。
- **多机并发 + 密码绝对隔离**：本地 `machines.ini` 管理多台机器别名，VNC 密码与 `AgentToken` 全部存于 Windows 凭据管理器，**AI 全程碰不到明文密码**。
- **人在回路（Human-in-the-Loop）安全边界**：原生 RFB **VeNCrypt 0.2 TLS** 加密 + 可选 `AgentToken` HMAC-SHA256 二次鉴权 + 默认 `confirm_dangerous` 弹窗审批 + 托盘一键弹出画面围观（红色点击靶圈高亮）+ **人类动鼠标/按键瞬间抢占暂停**。

```mermaid
flowchart LR
    AI["本地 AI Agent<br/>Antigravity / Claude Code / Cursor"] -->|MCP stdio / CLI| AG["TachyonAgent.exe<br/>(~370 KB 纯 C++)"]
    AG -->|Named Pipe JSON-RPC 2.0<br/>仅当前用户 SID 可访问| HUB["TachyonViewer.exe /agentd<br/>托盘多机 Hub · 审批 · 围观接管"]
    HUB -->|单端口 VeNCrypt TLS<br/>直连 或 TachyonRepeater| S1["远程 Windows A<br/>TachyonServer.exe"]
    HUB -->|单端口 VeNCrypt TLS| S2["远程 Windows B<br/>TachyonServer.exe"]
```

<p align="center">
  <img src="docs/demo.gif" alt="TachyonDesk AI Agent Demo" width="840"><br>
  <sub>远程 Windows 11 实录（VeNCrypt 0.2 TLS）：零部署远程 PowerShell → Windows UIA Set-of-Mark 视觉定位 → 点击高亮 → 原生中文 Unicode 输入。</sub>
</p>

---

## 3 分钟快速上手（AI Agent 远程操控）

> 可直接前往 [Releases 页面](https://github.com/lizhaowu-79/TachyonDesk/releases/latest) 下载最新的 `TachyonDesk-*-win-x64.zip` 便携包，解压即用，无需编译。

### 1. 受控端（远程 Windows）
运行 `TachyonServer.exe`，打开属性设置 → **`Agent/TLS`** 选项卡：
- 勾选 **Enable RFB Port TLS**（以及按需勾选 **Require RFB TLS**）；
- 勾选 **Enable AI Agent Channel** 与 **Allow Remote Shell Execution**；
- （可选）填写 **AgentToken** 作为二次鉴权密钥，点击 **OK** 保存。

### 2. 控制端（本地 Windows，运行 AI 的机器）
将 `TachyonViewer.exe` 与 `TachyonAgent.exe` 放在同一目录下，登记远程机器并写入凭据（密码存于 Windows 凭据管理器，不会写入明文文件）：

```powershell
TachyonAgent.exe machine add gpu-01 --host 192.168.1.50 --port 5701 --encryption tls --desc "RTX 4090 测试机"
TachyonAgent.exe machine set-password gpu-01
TachyonAgent.exe machine set-token gpu-01
```

### 3. 接入 AI Agent（MCP 配置）
在 **Antigravity**（`~/.gemini/config/mcp_config.json`）、**Claude Code / Claude Desktop** 或 **Cursor** 的 MCP 配置中加入：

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

配置完成后即可直接对 AI 说：*“连上 `gpu-01` 检查一下磁盘和最新日志，并截一张带 Set-of-Mark 标注的桌面图看看”*。

---

## 核心特性与组件一览

**TachyonDesk** 基于 [UltraVNC](https://github.com/ultravnc/UltraVNC)（上游基线 `7bd294a`）深度二次开发，采用 **GPL-3.0-or-later** 协议开源。项目坚持 **单 TCP 端口** 与 **标准 RFB 协议向后兼容** 的设计原则：通过能力协商的双向扩展消息通道（`rfbExtMsg`）及四级优先级调度（音频 > 控制 > 视频 > 批量文件），在同一条加密连接中承载现代远控与 AI Agent 操控的全部能力；连接原版 VNC 客户端或服务端时自动回退为标准模式。

### 四大组件
- **服务端（`TachyonServer.exe`）**：支持应用模式、便携模式（`tachyon.portable`）与 Windows 系统服务模式（`TachyonDeskService`），配置与原版 UltraVNC 完全隔离；内置原生 RFB 端口 VeNCrypt TLS 加密与 `Agent/TLS` 图形化配置选项卡。
- **查看器（`TachyonViewer.exe`）**：原生 Win32 客户端，所有新增功能均内置简体中文、繁体中文与英文界面支持；支持 `/agentd` 托盘常驻多机 AI Agent Hub 模式。
- **中继器（`TachyonRepeater.exe`）**：独立中继服务，配合服务端 `[auto_reverse]` 实现内网穿透与断线自动重连。
- **AI Agent 前端（`TachyonAgent.exe`）**：极简纯 C++ 单文件控制台程序（零外部运行时依赖），集标准 **MCP Server（stdio）** 与 **CLI** 于一体，无需在远程受控机安装任何 Agent CLI。

### 单端口扩展功能一览
| 功能模块 | 说明 | 当前状态 |
|---|---|---|
| **AI Agent 远程计算机操控** | 远程零 Agent CLI 部署；多机并发管理（`machines.ini` + Windows 凭据管理器隔离密码）、`kChAgent` 远程流式 Shell（UTF-8 防乱码 + Job Object 进程树清理）、远程文件读写、GUI 按需截图 / Windows UIA 控件树 / Set-of-Mark 标注 / 帧稳定等待、原生 Unicode 中文输入、`AgentToken` HMAC-SHA256 二次鉴权、默认 `confirm_dangerous` 人工审批、可视围观点击高亮与人类抢占暂停。 | 稳定 |
| **原生 RFB 端口 TLS（VeNCrypt）** | 服务端在原生 RFB 端口支持可配置的 VeNCrypt 0.2 + Windows SChannel TLS 加密（`EnableRfbTLS` / `RequireRfbTLS`），自动生成自签名证书并保护全部 RFB 与 `rfbExtMsg` 通道；查看器支持 TOFU 证书指纹校验。 | 稳定 |
| **多路复用扩展通道** | 能力协商、64 KB 分片、四级优先级队列（音频/控制/视频/文件）、Ping/Pong 实时 RTT 测量。 | 稳定 |
| **双向文件复制粘贴** | 本地与远程资源管理器之间直接 `Ctrl+C` / `Ctrl+V` 文件和文件夹，基于 OLE 虚拟文件（`IStream`）粘贴时按需拉取，支持系统原生进度条与取消。 | 稳定 |
| **显卡视频模式（H.264 / HEVC / AV1）** | DXGI Desktop Duplication 零拷贝抓屏 + NVIDIA NVENC 硬件编码（并支持 Media Foundation H.264 编码），AIMD 自适应码率控制、远程光标形状同步、D3D11VA 硬件解码。 | H.264/HEVC 稳定；AV1 与 MF H.264 实验性 |
| **单窗口远控** | 仅捕获并控制远程单个窗口（WGC / `PrintWindow` + 弹出菜单/对话框合成 + 输入过滤），支持无损分块（zstd）与 NVENC 视频流两种传输模式。 | 稳定 |
| **远程声音** | WASAPI loopback 采集（支持远程本机静音）+ Media Foundation AAC-LC 编解码 + 自适应抖动缓冲播放。 | 稳定 |
| **现代文件管理器与纯文件模式** | 左右双栏本机/远程浏览、传输队列、断点续传（`~tachyon-*.part`）、直接从远程拖放虚拟文件到 Windows 资源管理器；支持 `/filemode` 仅文件连接模式（不传画面、不发键鼠输入）。 | 核心稳定；断点续传与拖放至资源管理器实验性 |
| **媒体设置与重连恢复** | 支持配置最大码率、帧率（30/60/120）、首选编码格式、声音码率，以及断线重连后自动恢复视频模式与远程声音。 | 实验性 |
| **自动反向中继** | 服务端支持通过 `tachyon.ini`（`[auto_reverse]`）或命令行自动连接 `TachyonRepeater` 并在断线后按间隔重连。 | 稳定 |

---

## 更多实用模式

### 1. 便携模式
在 `TachyonServer.exe` 同目录下新建空文件 `tachyon.portable`，服务端即可直接读写当前目录的 `tachyon.ini`。混合模式与系统服务模式的详细说明见 [PORTABLE_MODE.md](PORTABLE_MODE.md)。

### 2. 仅文件传输模式
使用命令行 `TachyonViewer.exe /filemode`，或在连接对话框勾选 **仅文件传输 / File transfer only**，连接后直接打开双栏文件传输窗口，不请求远程桌面画面。

### 3. 自动反向连接中继器
在服务端的 `tachyon.ini` 中加入：
```ini
[auto_reverse]
AutoReverseEnabled=1
AutoReverseRepeaterHost=your-repeater-host
AutoReverseRepeaterPort=5500
AutoReverseId=ID:123456
AutoReverseReconnectInterval=5
```
或以应用模式命令行启动：
```text
TachyonServer.exe -autoreverse -repeater your-repeater-host:5500 -id:123456 -reconnect 5 -run
```

## 从源码编译

需要 **Windows 10 / 11（x64）** 与 **Visual Studio 2022 或更新版本**（安装 C++ 桌面开发工作负载）：

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

默认输出至 `build\bin\x64\Release\`，完整说明请参考 [BUILDING.md](BUILDING.md)。

## 未来规划（Roadmap）

- [x] **AI Agent 远程计算机操控（高优先级）**：统一本地 Named Pipe API + 纯 C++ `TachyonAgent.exe` MCP/CLI 前端，支持多机并发管理、原生 RFB VeNCrypt TLS、远程 Shell、文件交互、Windows UIA 控件树与 Set-of-Mark 标注、人工确认与人类抢占暂停机制
- [ ] **完善非 NVIDIA 显卡硬件编码**：稳定 Media Foundation H.264 / HEVC，探索 AMD AMF / Intel QSV 支持
- [ ] **可选 UDP 视频通道**：复用同一端口号提供可选 UDP 传输与抗丢包优化，提升弱网游戏/视频体验
- [ ] **麦克风回传**：支持查看器 → 服务端的语音采集与播放
- [ ] **视频模式多显示器切换** 与高 DPI / HDR 体验优化
- [x] **CI/CD 与自动打包发布**：配置 GitHub Actions 自动编译校验及 x64 便携包发布
- [ ] **跨平台客户端探索**：面向 Linux / macOS 的 `rfbExtMsg` 无头 Agent 客户端与查看器

## 安全提示

如需在公网环境使用，**务必启用传输层加密**（原生 RFB VeNCrypt TLS / DSM 插件）或通过 VPN 访问。部署前请务必阅读 [SECURITY.md](SECURITY.md)。

## 开源协议与致谢

本项目基于 **GNU General Public License v3.0 or later** 协议开源（见 [LICENSE](LICENSE)）。

TachyonDesk 基于 [UltraVNC](https://github.com/ultravnc/UltraVNC) 二次开发（Copyright © 2002–2025 UltraVNC Team Members，以及 1999–2002 Vdacc-VNC & eSVNC Projects），源码中完整保留了上游版权与协议声明。
