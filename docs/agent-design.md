# TachyonDesk 面向 AI Agent 的远程操控设计文档

> 状态：**Phase 8a、8b、8c、原生 RFB VeNCrypt TLS 加密及服务端 `Agent/TLS` 属性配置页均已实现并在 Windows 实机测试通过。**  
> 衔接文档：[docs/design.md](design.md)（第 0–7 阶段）；本文档延续其协议与工程规范，记录第 8 阶段（AI Agent 远程控制）的设计与落地状态。

---

## 0. 定位与总体约束

### 0.1 核心定位
- **远程零 Agent 部署**：被控端 Windows 只需运行现有的 `TachyonServer.exe`（单文件 / 便携 / 系统服务模式，单 TCP 端口，支持 `TachyonRepeater.exe` 内网穿透），**不需要**在远程机器安装 Python、Node.js、OpenSSH 或任何 AI Agent CLI，也不需要把模型 API Key 放到远程机器。
- **本地 AI 统一接管多台主机**：运行在用户本地 Windows 电脑上的 AI Agent（Claude Code、Cursor、Antigravity、Codex 或自研 Agent），通过 TachyonDesk 提供的统一本地接口（MCP + CLI），即可一站式同时操控多台远程 Windows 主机的 **Shell 执行、文件读写与 GUI 观察操控**。

### 0.2 总体约束

| 项 | 决定 |
|---|---|
| 平台优先级 | **Windows 10 / 11（x64）优先**；`common/` 协议与数据层保持平台无关，为后续跨平台无头客户端预留边界 |
| 实现语言与依赖 | **纯 C++，零臃肿、零外部运行时**：不引入 Python/Node.js，不新增 vcpkg 依赖包，复用 [vcpkg.json](file:///F:/AABBCC/vcpkg.json) 已有库（`libjpeg-turbo`、`libyuv`、`libsodium`、`zstd`）与 [CredentialManager.h](file:///F:/AABBCC/viewer/CredentialManager.h) |
| 协议兼容性 | 通过 `rfbExtMsg`（[ExtChannel.h](file:///F:/AABBCC/common/ExtChannel.h)）能力协商接入 `kChAgent = 6`；未启用或对端不支持时自动关闭，不影响与原版 VNC 客户端/服务端的连接 |
| 多机与凭据隔离 | 支持多台远程主机并发连接；明文密码、MS-Logon 凭据及可选 `AgentToken` 均由 Windows 凭据管理器隔离存储，AI Agent 仅操作机器别名，全程接触不到明文凭据 |
| 默认安全 | 服务端默认 `AgentEnabled=0`、`AllowShell=0`、`RequireEncryption=1`；本地默认审批策略为 `confirm_dangerous` |
| 编译与测试 | 通过 [build.ps1](file:///F:/AABBCC/build.ps1)（Visual Studio MSBuild x64 Release）编译，协议/逻辑组件提供独立单元测试（`tests/`） |

---

## 1. 总体架构与组件划分

### 1.1 整体拓扑

```text
┌─────────────────────────────────────────────────────────────────────────┐
│ 本地 Windows 主机（用户电脑）                                            │
│                                                                         │
│   Claude Code / Cursor / Antigravity / Codex / 自研脚本                 │
│          │ (MCP stdio)                    │ (CLI 子命令)               │
│          └──────────────┬─────────────────┘                             │
│                         ▼                                               │
│                [ TachyonAgent.exe ]  （纯 C++ 极简二合一前端）           │
│                         │                                               │
│                         │  Named Pipe (\\.\pipe\TachyonDesk.Agent.<SID>)│
│                         │  4B 长度前缀 + UTF-8 JSON-RPC 2.0（多路并发）  │
│                         ▼                                               │
│         [ TachyonViewer.exe /agentd ] （托盘常驻多机 Hub，可按需拉起）    │
│           ├── MachineStore (machines.ini + Windows 凭据管理器)           │
│           ├── 审批策略引擎 (默认 confirm_dangerous) & 审计日志            │
│           └── 多会话池 (ClientConnection[0..N]: 后台无头 / 弹出可视窗口) │
└─────────────────────────┬───────────────────────┬───────────────────────┘
                          │ 单 TCP 端口（TLS / RSA-AES / DSM 加密）
                          │ 直连 或 经 TachyonRepeater.exe
         ┌────────────────┴──────────┐            └───────────────────────┐
         ▼                           ▼                                    ▼
┌─────────────────────┐    ┌─────────────────────┐              ┌─────────────────────┐
│ 远程主机 A (gpu-01) │    │ 远程主机 B (build)  │              │ 远程主机 C (office) │
│ TachyonServer.exe   │    │ TachyonServer.exe   │              │ TachyonServer.exe   │
│ (零 Agent 部署)     │    │ (零 Agent 部署)     │              │ (零 Agent 部署)     │
└─────────────────────┘    └─────────────────────┘              └─────────────────────┘
```

### 1.2 组件职责

| 组件 | 形态 | 职责 |
|---|---|---|
| **`TachyonServer.exe`** | 已有 | 新增 `kChAgent = 6` 服务端引擎（`vncAgentServer`）：可选二次鉴权、远程流式 Shell + Job Object 进程树管理、原生 Unicode 文本输入、窗口动作、远端文本剪贴板、Phase 8c UIA 控件树；新增 `[agent]` 配置开关与审计日志。 |
| **`TachyonViewer.exe`** | 已有 | 新增 `/agentd` 托盘常驻多机 Hub 模式（由 `TachyonAgent.exe` 按需自动拉起）：复用 [VNCviewerApp](file:///F:/AABBCC/viewer/VNCviewerApp.h) 的多 `ClientConnection` 连接管理、加密、Repeater 与自动重连；默认无头后台连接，支持按需截帧缩放、一键弹出/隐藏可视窗口围观、审批弹窗与人类抢占接管；对外暴露 Named Pipe 本地 API。 |
| **`TachyonAgent.exe`** | **仅新增 1 个极简控制台 exe** | 纯 C++ 薄前端：`TachyonAgent.exe mcp` 提供标准 MCP（stdio）服务；`TachyonAgent.exe <cmd> ...` 提供轻量 CLI。两者共享底层 `LocalIpc` 客户端逻辑，负责拉起 Hub 并转发 JSON-RPC 请求。 |
| **`common/` 共用模块** | 源码复用 | `MiniJson.*`（~400 行零依赖 JSON 解析/序列化）、`AgentProto.*`（`kChAgent` 线缆格式，平台无关）、`AgentClient.*`（会话状态、Shell 输出流/鉴权客户端）、`LocalIpc.*`（Named Pipe 帧传输与 JSON-RPC 2.0 封装）。 |

> **为什么先由 `TachyonViewer.exe /agentd` 承接连接层，而非直接重写独立无头客户端？**  
> 复用 `TachyonViewer.exe` 可直接继承完整的 RFB 状态机、TLS / RSA-AES / DSM 加密、MS-Logon、Repeater 握手、自动重连、帧缓冲、单窗口（`kChWindow`）和文件管理（`kChFiles`），并天然具备“人类随时弹出窗口围观并一键接管”的能力。同时，`AgentProto` 和 `AgentClient` 放在 `common/` 且不耦合 Win32 界面，未来扩展 Linux / macOS 无头客户端时只需替换外层 RFB 传输壳，服务端与上层工具语义完全不变。

---

## 2. 服务端扩展通道 `kChAgent = 6`

### 2.1 通道注册与能力协商

在 [ExtChannel.h](file:///F:/AABBCC/common/ExtChannel.h#L68-L76) 中新增：

```cpp
kChAgent = 6, // AI agent control (shell, unicode input, window actions, clipboard, UIA)
```

- **协商规则**：只有当服务端 `tachyon.ini` 中 `[agent]` 的 `AgentEnabled=1` 时，服务端才会在 `Caps.channelMask` 中置位 `ChannelBit(kChAgent)`。
- **与现有权限联动**：
  - 键鼠/窗口控制类能力受已有 `EnableRemoteInputs` 与连接级只读状态约束（只读连接不能发输入与 Shell）；
  - 文件读写不新造协议，直接复用现有 `kChFiles = 5`（受 `EnableFileTransfer` 与 `FTUserImpersonation` 约束）。

### 2.2 线缆格式与子类型（`common/AgentProto.h/.cpp`）

所有整数均采用**大端序**，字符串采用 **UTF-8**（长度字段为 `uint16_t` 或 `uint32_t` 字节数，不带结尾 `\0`）。发送优先级严格遵守同一 `(channel, subtype)` 固定优先级原则：

| subtype | 方向 | 优先级 | 用途与关键字段 |
|---|---|---|---|
| `kCaps` (1) | S→C | `kPrioControl` | 连接协商完成后服务端立即发送：`protoVer` (`u16`), `capMask` (`u32`), `authRequired` (`u8`), `nonce[32]`, `hostname` (`str`), `osVersion` (`str`), `arch` (`str`), `desktopUser` (`str`) |
| `kAuthReq` (2) | C→S | `kPrioControl` | 二次鉴权请求（Option B）：`hmac[32]` = `HMAC-SHA256(key = AgentToken, msg = nonce)`（使用 `libsodium` `crypto_auth_hmacsha256` 计算，避免 `AgentToken` 明文在协议上重复出现） |
| `kAuthResp` (3) | S→C | `kPrioControl` | 鉴权结果：`status` (`u32`), `effectiveCapMask` (`u32`), `message` (`str`)；服务端使用常量时间校验 |
| `kShellStart` (10) | C→S | `kPrioControl` | 启动远程 Shell：`reqId` (`u32`), `shellType` (`u8`: 0=powershell, 1=pwsh, 2=cmd, 3=raw), `flags` (`u8`: bit0=mergeStderr), `maxOutputBytes` (`u32`), `cwd` (`str`), `command` (`str`) |
| `kShellStarted` (11) | S→C | `kPrioControl` | 启动回执：`reqId` (`u32`), `jobId` (`u32`), `pid` (`u32`), `status` (`u32`), `message` (`str`) |
| `kShellOutput` (12) | S→C | **`kPrioBulk`** | 增量输出流：`jobId` (`u32`), `stream` (`u8`: 1=stdout, 2=stderr), `seq` (`u32`), `data` (`bytes`) |
| `kShellInput` (13) | C→S | `kPrioControl` | 向运行中任务的 stdin 写数据或发 EOF：`jobId` (`u32`), `eof` (`u8`), `data` (`bytes`) |
| `kShellKill` (14) | C→S | `kPrioControl` | 终止任务及整棵子进程树：`jobId` (`u32`) |
| `kShellExit` (15) | S→C | `kPrioControl` | 任务结束通知：`jobId` (`u32`), `exitCode` (`i32`), `reason` (`u8`: 0=normal, 1=killed, 2=timeout, 3=error, 4=disconnect), `truncated` (`u8`) |
| `kTypeUnicode` (20) | C→S | `kPrioControl` | 原生 Unicode 文本输入：`reqId` (`u32`), `flags` (`u8`: bit0=pressEnter), `text` (`str`) |
| `kWindowAction` (21) | C→S | `kPrioControl` | 窗口控制：`reqId` (`u32`), `hwnd` (`u64`), `action` (`u8`: 1=focus, 2=restore, 3=minimize, 4=maximize, 5=close) |
| `kClipboardGet` (22) | C→S | `kPrioControl` | 读取远端纯文本剪贴板：`reqId` (`u32`), `maxBytes` (`u32`) |
| `kClipboardData` (23) | S→C | `kPrioControl` | 返回剪贴板文本：`reqId` (`u32`), `status` (`u32`), `truncated` (`u8`), `text` (`str`) |
| `kClipboardSet` (24) | C→S | `kPrioControl` | 设置远端纯文本剪贴板：`reqId` (`u32`), `text` (`str`) |
| `kActionReply` (30) | S→C | `kPrioControl` | 通用动作回执（供 `kTypeUnicode` / `kWindowAction` / `kClipboardSet` 使用）：`reqId` (`u32`), `status` (`u32`), `message` (`str`) |
| `kUiTreeReq` (40) | C→S | `kPrioControl` | *(Phase 8c 预留)* 请求 UIA 控件树：`reqId` (`u32`), `hwnd` (`u64`, 0=前台窗口), `maxDepth` (`u16`), `maxNodes` (`u16`), `flags` (`u8`) |
| `kUiTreeResp` (41) | S→C | **`kPrioBulk`** | *(Phase 8c 预留)* 返回紧凑序列化控件树：`reqId` (`u32`), `status` (`u32`), `windowHwnd` (`u64`), `jsonOrBinaryTree` (`bytes`) |

> **说明**：`kShellOutput` 使用 `kPrioBulk`，大输出不会阻塞画面更新、音频和控制指令；由于 `kShellExit` 走 `kPrioControl` 且可能反超未排空的 `kShellOutput`，服务端在推送 `kShellExit` **之前**或由服务端侧确保同一 `jobId` 所有已读取的 `kShellOutput` 均已入队，并且只有当最后一段输出先入队、`kShellExit` 在所有输出读线程 `EOF` 后发出（或把 `kShellExit` 的最终确认与最后一个 `seq` 对齐，客户端收到 `kShellExit` 带的 `totalOutputChunks` 后等收齐对应 `seq` 再结算），避免最后几行 stdout 被截掉。  
> **修正保证**：为彻底杜绝优先级倒挂导致的尾部丢输出，在 `kShellExit` 中附带 `finalStdoutSeq` 与 `finalStderrSeq`（各已入队块数），客户端收到 `kShellExit` 时等待输出块收齐或统一将 `kShellExit` 置于同一输出末尾状态机中结算。

### 2.3 `capMask` 能力位定义

| 位 | 常量 | 含义 |
|---|---|---|
| `bit 0` | `kCapShell` | 允许远程 Shell（`kShellStart` 等） |
| `bit 1` | `kCapUnicodeInput` | 允许 `kTypeUnicode` |
| `bit 2` | `kCapWindowAction` | 允许 `kWindowAction` |
| `bit 3` | `kCapClipboard` | 允许 `kClipboardGet` / `kClipboardSet` |
| `bit 4` | `kCapUiTree` | *(Phase 8c)* 允许 `kUiTreeReq` |

### 2.4 可选二次鉴权（Option B）状态机

1. **未配置 `AgentToken`**（默认留空）：
   - `kCaps.authRequired = 0`，客户端收包后立即以 `capMask` 进入 `Authenticated` 状态，零额外往返。
2. **已配置 `AgentToken`**：
   - `kCaps.authRequired = 1`，服务端同时生成 32 字节密码学随机 `nonce`（`randombytes_buf`）。
   - 客户端在发送任何 `kShell*` / `kTypeUnicode` / `kWindowAction` / `kClipboard*` / `kUiTreeReq` 前，必须先发 `kAuthReq(HMAC-SHA256(token, nonce))`。
   - 未通过鉴权前收到任何操作请求一律返回错误 `kStatusAuthRequired`；连续失败 3 次后服务端记录审计日志、触发限速退避并断开该连接。

### 2.5 服务端关键工程细节（`server/server/vncAgentServer.*`）

1. **Shell 执行用户身份**：
   - 应用模式下：直接继承当前用户，使用 `CreateProcessW`。
   - 服务模式（`LocalSystem`）下：复用 [vncExtChannel.cpp](file:///F:/AABBCC/server/server/vncExtChannel.cpp#L154-L235) 中的 `DuplicateDesktopUserToken()` 取得当前桌面用户主令牌（`DuplicateTokenEx(..., TokenPrimary)`），配合 `CreateEnvironmentBlock` 与 `CreateProcessAsUserW(..., L"winsta0\\default")`，使命令运行在**真实登录用户会话**内（可访问用户盘符、环境变量，也可拉起桌面 GUI 程序）。
   - 若当前无人登录（如停在登录界面）：沿用现有 `FTUserImpersonation` 策略——默认拒绝并给出明确提示；显式关闭 `FTUserImpersonation` 时才允许以服务身份执行。
2. **加密强制校验（`RequireEncryption=1`）**：
   - 服务端初始化 `kChAgent` 能力前，检查当前 `vncClient` / `VSocket` 是否处于已启用加密的传输层（TLS / RSA-AES / DSM 插件）。
   - 若为明文连接且 `RequireEncryption=1`，`kCaps.capMask` 中**自动剥离 `kCapShell`**（并在日志与 `kShellStarted` 拒绝消息中明确返回 `encryption_required`）。
3. **进程树彻底清理（Windows Job Object）**：
   - 每个 `jobId` 创建独立匿名 Job Object，设置 `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`。
   - 进程以 `CREATE_SUSPENDED` 创建并 `AssignProcessToJobObject` 后再 `ResumeThread`。
   - 无论收到 `kShellKill`、到达服务端硬超时、或连接断开（`KillShellsOnDisconnect=1`），只需 `CloseHandle(hJob)` 即可由内核一次性杀掉主进程及所有派生子孙进程，不留孤儿进程。
4. **中文与 UTF-8 编码防乱码**：
   - `powershell` / `pwsh`：通过 `-NoLogo -NoProfile -NonInteractive -EncodedCommand`（Base64 UTF-16LE）启动，并在脚本前自动注入：
     ```powershell
     [Console]::InputEncoding = [System.Text.UTF8Encoding]::new($false)
     [Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)
     $OutputEncoding = [System.Text.UTF8Encoding]::new($false)
     ```
   - `cmd`：通过 `cmd.exe /d /s /c "chcp 65001>nul & <command>"` 执行，并做好管道按 UTF-8 边界缓冲切分，防止多字节中文字符在 64 KB 块边界被腰斩。
5. **输出截断与并发上限**：
   - 受 `MaxConcurrentShells`（默认 4）限制，超限立即返回 `busy`。
   - 单个任务累计发送字节超过 `maxOutputBytes`（由请求指定并受服务端上限封顶，如默认 2 MB、上限 16 MB）后停止继续回传数据、设置 `truncated=1`，但仍允许进程正常收尾（若为同步短任务也可配合提示重定向到文件再用 `file.read` 查看）。
6. **Unicode 文本输入与单窗口联动**：
   - `kTypeUnicode` 将 UTF-8 转 UTF-16 后按 `KEYEVENTF_UNICODE` 批量注入 `SendInput`（对 `\n`/`\r\n` 发送 `VK_RETURN`），对代理对（emoji）成对发送避免拆断。
   - 若当前客户端正处于单窗口会话（[vncExtChannel.h](file:///F:/AABBCC/server/server/vncExtChannel.h#L46-L48)），注入前调用 `BeforeWindowKey()` 将目标窗口切到前台。

---

## 3. 多机管理与托盘 Hub（`TachyonViewer.exe /agentd`）

### 3.1 机器清单（`machines.ini`）

- **存放位置**：
  - 便携模式（`TachyonViewer.exe` 同目录存在 `tachyon.portable`）：同目录 `machines.ini`；
  - 安装 / 普通模式：`%APPDATA%\TachyonDesk\machines.ini`。
- **格式示例**（不保存任何明文密码）：

```ini
[machine.gpu-01]
host=192.168.1.50
port=5701
encryption=tls
description=RTX 4090 编译与渲染测试机
tags=gpu,build,windows11
approval=confirm_dangerous
default_cwd=D:\Work

[machine.office-pc]
repeater=relay.example.com:5901
repeater_id=ID:123456
encryption=tls
description=公司内网办公机（经中继连接）
tags=office
approval=confirm_dangerous

[machine.sandbox-vm]
host=192.168.56.10
port=5701
encryption=tls
description=本地自动化测试虚拟机
tags=vm,test
approval=auto
```

### 3.2 凭据隔离

- 复用 [CredentialManager.h](file:///F:/AABBCC/viewer/CredentialManager.h) 保存每台机器的 VNC 密码（`ultravnc:vnc:<host>:<port>` 或按别名映射键 `tachyon:machine:<alias>:vnc`）及 MS-Logon 凭据。
- 在 `CredentialManager` 中新增 `AgentToken` 读写接口（Target 前缀 `tachyon:agenttoken:<host>:<port>` 或关联别名），通过 `TachyonAgent.exe machine set-secret <alias>` 或 Viewer UI 写入。
- **隔离原则**：`machine.list` 与 `session.status` 仅返回别名、描述、标签、主机地址、协商能力、审批策略与连接状态；**永远不向本地 API / MCP / CLI 返回任何密码或 Token**。

### 3.3 多会话连接池（`AgentHub`）与无头连接规范

`TachyonViewer.exe /agentd` 复用 [VNCviewerApp.h](file:///F:/AABBCC/viewer/VNCviewerApp.h) 的单进程多 `ClientConnection` 架构，维护 `session_id <-> ClientConnection` 注册表：

- **无头模式下的 `ClientConnection` 约束**（借鉴 [docs/design.md](file:///F:/AABBCC/docs/design.md#L303-L309) `/filemode` 经验）：
  1. 窗口初始隐藏（`WM_WINDOWPOSCHANGING` 在隐藏态时拦截 `SWP_SHOWWINDOW`）；
  2. 不注册全局 `LowLevelHook`，不开启本机自动文件剪贴板监听（`allowFileClipboard = false`），避免后台连接污染用户本地剪贴板；
  3. **禁止弹出阻塞性模态 `MessageBox`**（断线、密码错误、协议错均转为结构化连接状态和错误码返回给调用方）；
  4. **按需拉帧**：处于纯无头状态时平时不发增量帧请求（`0` 画面流量）；仅当收到 `gui.screenshot`（或处于 `session.show` 可视围观状态、或单窗口模式激活时）才请求更新；
  5. 支持 **会话按别名复用**（同一机器默认复用已连接会话，避免重复建连）和 **`session.show` / `session.hide` 随时弹出/隐藏画面窗口**；用户手工打开的普通 Viewer 会话也可一键绑定/共享到 Hub。

### 3.4 按需截图与坐标映射

- **截图来源**：
  - 整个桌面或指定矩形区域；
  - 当前锁定的单窗口（复用 `kChWindow` 帧缓冲，被其他窗口遮挡也能完整抓取）。
- **缩放与编码**：
  - 复用 `libyuv`（`ARGBScale`）将原始 BGRA 帧缓冲按 `max_long_edge`（默认 `1280`，可设为 `0` 取原图）等比缩放；
  - 复用 `libjpeg-turbo` 编码为 JPEG（默认质量 82）或无损 PNG；
  - 可选返回临时图片文件路径（写入 `%LOCALAPPDATA%\TachyonDesk\screenshots\` 并定期自动清理）或 Base64，供 MCP `image` 内容块或 CLI 读取。
- **坐标映射**：
  - `gui.screenshot` 返回元数据：`image_width`、`image_height`、`remote_width`、`remote_height`、`origin_x`、`origin_y`、`scale`。
  - 紧随其后的 `gui.click` / `gui.move` / `gui.drag` 可显式指定 `coord_space = "image" | "remote"`（默认 `"remote"`，或传 `screenshot_id` 自动按该次截图比例和裁剪原点反算为远程真实像素坐标），彻底解决高 DPI 缩放导致的点偏问题。

### 3.5 托盘常驻与按需拉起

- `TachyonViewer.exe /agentd` 使用单实例命名互斥体（`Local\TachyonDesk.AgentHub.<UserSID>`），启动后显示系统托盘图标与右键菜单：
  - 查看当前已连接机器列表（别名、状态、已用时长、审批模式）；
  - 针对某台机器：**弹出画面围观 / 隐藏到后台**、**暂停/恢复 AI 操作**、**断开会话**；
  - **全局紧急暂停（暂停所有 AI 操作）**；
  - **打开机器配置 / 查看审计日志 / 退出 Agent Hub**。
- **按需拉起**：当 `TachyonAgent.exe` 连接 Named Pipe 返回不存在时，自动启动同目录下的 `TachyonViewer.exe /agentd` 并轮询等待 Pipe 就绪（超时 5 秒），用户无需记忆手工先开守护进程。

---

## 4. 统一本地 API（Named Pipe + JSON-RPC 2.0）

### 4.1 传输与安全性

- **管道名称**：`\\.\pipe\TachyonDesk.Agent.<当前用户SID>`
- **访问控制**：创建 Named Pipe 时显式构造 `SECURITY_DESCRIPTOR`（DACL 仅授予 `当前用户 SID` 与 `SYSTEM` 读写权限），阻止同机其他用户会话、低完整性沙箱进程及浏览器/网页 SSRF 访问。
- **线缆报文**：`4 字节大端 uint32 长度 + UTF-8 JSON-RPC 2.0 报文`（单条上限 32 MB）。
- **多路并发**：Hub 的 Pipe 服务支持并发客户端连接（MCP Server 与多个 CLI 命令可同时连入），且单条连接上支持多路异步 `id` 复用，多台机器并行执行互不阻塞。
- **未来扩展**：保持传输层与 JSON-RPC 分发器解耦，后续如有外部语言直连需求，可低成本挂载 `127.0.0.1:<port>` + 随机 Bearer Token 的 HTTP 适配层。

### 4.2 API 方法总表

> 约定：所有远程操作方法均接收 `session` 参数（可传 `session_id`，或直接传机器 `alias`——若该机器尚未连接且已配置在 `machines.ini` 中，按需自动建立或复用会话）。

| 分组 | 方法 | 主要参数 | 返回值摘要 |
|---|---|---|---|
| **机器清单** | `machine.list` | — | 所有已配置机器（别名、描述、标签、主机/中继、审批模式、在线/会话状态） |
| | `machine.add` / `machine.remove` | `alias`, `host`/`repeater`, `port`, `encryption`, `description`, `tags`, `approval` | 更新后的机器条目（密码通过 CLI 交互写入凭据库，不走此 JSON 参数） |
| **会话管理** | `session.open` | `target`（别名或 `host:port`）, `headless` (默认 true) | `session_id`, `alias`, `negotiated_caps`, `desktop_size`, `approval_policy` |
| | `session.close` | `session` | `closed: true` |
| | `session.list` / `session.status` | `[session]` | 活跃会话列表或单会话详情（连接态、RTT、单窗口状态、运行中 Shell 数、是否暂停） |
| | `session.show` / `session.hide` | `session` | 弹出 / 隐藏对应远程桌面可视窗口 |
| | `session.pause` / `session.resume` | `[session]`（空=全局） | 暂停 / 恢复 AI 操作队列 |
| **远程 Shell** | `shell.exec` | `session`, `command`, `shell`, `cwd`, `timeout_ms`, `max_output_bytes` | `exit_code`, `stdout`, `stderr`, `timed_out`, `truncated`, `duration_ms` |
| | `shell.start` | `session`, `command`, `shell`, `cwd`, `max_output_bytes` | `job_id`, `pid` |
| | `shell.poll` | `session`, `job_id`, `wait_ms` | `running`, `exit_code`, `reason`, `stdout_delta`, `stderr_delta`, `truncated` |
| | `shell.write` | `session`, `job_id`, `data`, `eof` | `ok` |
| | `shell.kill` / `shell.list` | `session`, `[job_id]` | 终止状态 / 运行中任务清单 |
| **远程文件**<br>（复用 `kChFiles`） | `file.roots` / `file.list` / `file.stat` | `session`, `path` | 盘符+常用目录 / 文件列表 / 单项属性 |
| | `file.read` | `session`, `path`, `start_line`, `max_lines`, `offset`, `max_bytes` | `content` (UTF-8 文本或 base64), `total_size`, `eof`, `encoding` |
| | `file.write` | `session`, `path`, `content`, `overwrite` | `bytes_written`（服务端临时文件 + 原子重命名） |
| | `file.mkdir` / `file.rename` / `file.delete` | `session`, `path`, `[new_path]` | `ok` |
| | `file.upload` / `file.download` | `session`, `local_path`, `remote_path`, `overwrite` | `bytes_transferred`, `duration_ms` |
| **远程 GUI**<br>（RFB + `kChWindow` + `kChAgent`） | `gui.screenshot` | `session`, `target` (`desktop`\|`window`\|`region`), `rect`, `max_long_edge`, `format` (`jpeg`\|`png`), `return_base64` | `screenshot_id`, `image_path`, `[base64]`, `image_width`, `image_height`, `remote_width`, `remote_height`, `origin_x`, `origin_y`, `scale` |
| | `gui.windows` | `session` | 顶层窗口列表（`hwnd`, `pid`, `program`, `title`, `minimized`） |
| | `gui.lock_window` / `gui.unlock_window` | `session`, `hwnd` | 开启/退出单窗口隔离捕获与输入过滤 |
| | `gui.window_action` | `session`, `hwnd`, `action` (`focus`\|`restore`\|`minimize`\|`maximize`\|`close`) | `ok` |
| | `gui.click` | `session`, `x`, `y`, `button` (`left`\|`right`\|`middle`), `clicks` (1\|2), `coord_space`, `[screenshot_id]` | `ok` |
| | `gui.move` / `gui.drag` | `session`, `x`, `y`, `[to_x, to_y]`, `coord_space`, `[screenshot_id]` | `ok` |
| | `gui.scroll` | `session`, `x`, `y`, `delta_x`, `delta_y`, `coord_space`, `[screenshot_id]` | `ok` |
| | `gui.hotkey` | `session`, `keys`（如 `["ctrl", "shift", "s"]`） | `ok` |
| | `gui.type` | `session`, `text`, `press_enter` | `ok`（走 `kTypeUnicode`） |
| | `clipboard.get` / `clipboard.set` | `session`, `[text]` | 远端文本内容 / `ok` |
| **Phase 8c** | `gui.wait` / `gui.ui_tree` | `session`, `mode` (`change`\|`idle`), `timeout_ms` / `hwnd` | `changed`, `duration_ms` / UIA 控件树 |

### 4.3 统一错误码

| 错误码（JSON-RPC `error.data.code`） | 触发场景 |
|---|---|
| `machine_not_found` | 未在 `machines.ini` 中找到目标别名 |
| `auth_credentials_missing` | Windows 凭据管理器中未配置该机器密码或 Token |
| `not_connected` / `disconnected` | 会话未连接或执行过程中断线 |
| `capability_disabled` | 服务端 `[agent]` 或远端设置未开启对应能力（如 `AllowShell=0`、`EnableFileTransfer=0`） |
| `encryption_required` | 服务端开启 `RequireEncryption=1` 但当前连接未加密，拒绝执行 Shell |
| `auth_failed` | `kChAgent` 二次鉴权 `AgentToken` 校验失败 |
| `denied_by_user` | 本地审批弹窗中被人类点击拒绝 |
| `approval_timeout` | 本地审批弹窗超时未响应，自动按拒绝处理 |
| `paused_by_human` | 会话被托盘急停或人类在可视窗口中动鼠标/按热键抢占暂停 |
| `timeout` | Shell 执行、文件传输或截图等待超时 |
| `invalid_argument` / `path_error` | 非法坐标、不支持的参数或不安全的路径 |

---

## 5. 前端入口：`TachyonAgent.exe`（MCP Server + CLI 合一）

`TachyonAgent.exe` 为纯 C++ 控制台程序（独立轻量子项目，不链接 MFC/D3D11/FFmpeg/NVENC，只链接 `common` 中的 `MiniJson` 与 `LocalIpc`），兼具两种入口形态：

### 5.1 MCP Server 模式（`TachyonAgent.exe mcp`）

- 协议：**MCP over stdio**（换行分隔 JSON-RPC 2.0：`initialize`、`tools/list`、`tools/call`、`notifications/initialized`），日志严格输出到 `stderr`，确保不污染 `stdout`。
- 可直接填入 Claude Code / Cursor / Antigravity / Claude Desktop 配置：
  ```json
  {
    "mcpServers": {
      "tachyondesk": {
        "command": "C:\\Program Files\\TachyonDesk\\TachyonAgent.exe",
        "args": ["mcp"]
      }
    }
  }
  ```
- **MCP 工具集**：直接映射第 4 节方法（如 `tachyon_machine_list`、`tachyon_session_open`、`tachyon_shell_exec`、`tachyon_shell_start`/`poll`/`write`/`kill`、`tachyon_file_list`/`read`/`write`/`upload`/`download`/`delete`、`tachyon_gui_screenshot`、`tachyon_gui_windows`/`lock_window`/`window_action`/`click`/`drag`/`scroll`/`hotkey`/`type`、`tachyon_clipboard_get`/`set`）。其中 `tachyon_gui_screenshot` 直接返回 MCP 标准 `image`（base64）+ 坐标元信息文本块。

### 5.2 CLI 模式（`TachyonAgent.exe <command> ...`）

既供终端型 AI Agent 直接调用（配合 Skill 时可节省工具定义上下文），也供用户自己管理机器列表与凭据：

```text
TachyonAgent.exe machine list
TachyonAgent.exe machine add gpu-01 --host 192.168.1.50 --port 5701 --encryption tls --desc "4090 测试机"
TachyonAgent.exe machine set-password gpu-01        # 交互式安全输入并写入 Windows 凭据管理器
TachyonAgent.exe machine set-token gpu-01           # 设置可选二次鉴权 AgentToken

TachyonAgent.exe hub start | stop | status
TachyonAgent.exe session list
TachyonAgent.exe session open gpu-01
TachyonAgent.exe session show gpu-01                # 弹出画面窗口实时围观
TachyonAgent.exe session hide gpu-01                # 切回后台无头

TachyonAgent.exe exec gpu-01 "git status" --cwd D:\repo --shell pwsh
TachyonAgent.exe file read gpu-01 C:\logs\app.log --lines 1:120
TachyonAgent.exe file upload gpu-01 .\build.zip D:\temp\build.zip
TachyonAgent.exe gui screenshot gpu-01 --out shot.jpg --max-edge 1280
TachyonAgent.exe gui type gpu-01 "你好 TachyonDesk" --enter
```

支持 `--json` 输出结构化 JSON 供脚本解析。

---

## 6. 安全边界、审批策略与审计

### 6.1 服务端硬边界（`tachyon.ini` `[agent]` 段）

```ini
[agent]
AgentEnabled=0               ; 总开关：默认关闭，显式设为 1 才在 Caps 中广播 kChAgent
AllowShell=0                 ; 远程命令执行独立高危开关，默认关闭
AllowUnicodeInput=1          ; 原生文本输入（同时受 EnableRemoteInputs 制约）
AllowWindowAction=1          ; 窗口置前/缩放/关闭
AllowClipboard=1             ; 远端纯文本剪贴板读写
AllowUiTree=1                ; Phase 8c 控件树读取
RequireEncryption=1          ; 1=未启用 TLS/RSA-AES/DSM 的连接禁止开放 Shell
AgentToken=                  ; 可选二次鉴权密钥（Option B）：留空=不启用，填写=客户端需通过 HMAC-SHA256 校验（配置界面掩码显示）
MaxConcurrentShells=4        ; 单连接最大并发 Shell 任务数
MaxShellOutputBytes=4194304  ; 单任务输出总上限（默认 4 MB）
KillShellsOnDisconnect=1     ; 客户端断线时自动终止由其启动的全部 Shell Job
AuditLog=1                   ; 独立审计日志开关
```

- **被控端可视提示**：当有经过 `kChAgent` 的活跃会话（尤其是有 Shell 正在运行）时，服务端托盘图标与提示文案给出明确状态显示，用户可随时从服务端托盘断开该客户端并同时杀掉关联 Job。

### 6.2 本地审批策略（默认 `confirm_dangerous`）

在 Hub 侧统一拦截所有待执行工具调用，默认策略为 **`confirm_dangerous`**（可在 `machines.ini` 中按机器覆盖为 `auto` / `confirm_dangerous` / `step_by_step`）：

| 策略 | 行为 |
|---|---|
| `auto` | 全自动放行（适用于隔离测试虚拟机 / 本地靶机） |
| **`confirm_dangerous`（默认）** | 观察与低风险操作直接放行；命中高危清单时暂停该次调用并弹出非阻塞审批框 |
| `step_by_step` | 除 `machine.*`、`session.list/status`、`gui.screenshot`、`gui.windows`、`file.list/stat/read` 外，每次变更/执行操作均需人工确认 |

**`confirm_dangerous` 判定为高危的操作清单**：
1. 所有 `shell.exec`、`shell.start`（可按需允许用户在当前会话一键勾选“本次会话内免确认执行 Shell”或“仅放行只读白名单命令”）；
2. `file.delete`（删除远程文件/目录）；
3. 覆盖已有远程文件的 `file.write` / `file.upload`（新建不存在的文件直接放行）；
4. `gui.window_action` 的 `close` 动作；
5. 敏感热键 `gui.hotkey`（如 `Alt+F4`、`Ctrl+Alt+Del`、`Win+R`、`Win+X`）。

**审批弹窗交互与抢占机制**：
- 弹窗置于前景但不卡死 Hub 主循环和其他机器会话的并发执行；
- 提供 3 个操作：**允许一次**、**本次会话允许同类操作**、**拒绝**；
- 弹窗超时（默认 60 秒）自动拒绝并返回 `approval_timeout`；
- **人类优先抢占（Human Override）**：在 `session.show` 可视窗口状态下，一旦人类移动鼠标（超过微小阈值）、点击或按下全局急停热键（如 `Ctrl+Shift+Pause`），Hub 立即将该会话置为 `paused`，后续 AI 调用返回 `paused_by_human`，直到人类在托盘或窗口点击恢复。

### 6.3 审计日志

- **本地 Hub 审计日志**（`%APPDATA%\TachyonDesk\logs\agent-audit-YYYYMMDD.jsonl`，便携模式存同目录 `logs/`）：记录 `timestamp`、`session_id`、`alias`、`caller`（mcp/cli）、`method`、脱敏参数摘要（命令原文、路径、窗口 hwnd）、`approval_result`、`status`、`duration_ms`。
- **服务端审计日志**：记录 `timestamp`、`client_ip`、`desktop_user`、`auth_result`、`job_id`、`shell_type`、`cwd`、`command`、`exit_code`、文件写/删/重命名路径。

---

## 7. 分阶段实施与验收计划

延续 [docs/design.md](file:///F:/AABBCC/docs/design.md)“每阶段独立提交、先单元测试再 Windows 实机验证”的节奏：

### Phase 8a：公共协议 + 服务端 `kChAgent` 引擎
- **产出文件**：
  - `common/MiniJson.h/.cpp`
  - `common/AgentProto.h/.cpp`（扩展 [ExtChannel.h](file:///F:/AABBCC/common/ExtChannel.h) `kChAgent = 6`）
  - `server/server/vncAgentServer.h/.cpp`、`SettingsManager` 新增 `[agent]` 字段、接入 [vncExtChannel.h](file:///F:/AABBCC/server/server/vncExtChannel.h)/`.cpp` 与服务模式用户令牌启动
  - 单元测试：`tests/mini_json`、`tests/agent_proto`、`tests/agent_shell`（覆盖 Job Object 杀整棵进程树、UTF-8 中文输出、输出上限截断、超时、`AgentToken` HMAC 校验）
- **验收**：
  - 单元测试全通过，[build.ps1](file:///F:/AABBCC/build.ps1) 编译通过；
  - `AgentEnabled=0` 时与旧版行为 100% 一致；未加密连接请求 `kShellStart` 被正确拒绝；正确/错误 `AgentToken` 行为符合预期。

### Phase 8b：多机 Hub + 本地 API + `TachyonAgent.exe`（端到端闭环）
- **产出文件**：
  - `common/AgentClient.h/.cpp`、`common/LocalIpc.h/.cpp`
  - `viewer/MachineStore.h/.cpp`、`viewer/CredentialManager` 扩展 `AgentToken`
  - `viewer/AgentHub.h/.cpp`（`TachyonViewer.exe /agentd` 托盘常驻多机池、按需拉帧 + `libyuv`/`libjpeg-turbo` 缩放编码、坐标映射、`session.show/hide`）
  - `agent/` 子项目（`TachyonAgent.vcxproj`：`mcp` stdio + CLI），并在 [build.ps1](file:///F:/AABBCC/build.ps1) 中纳入构建
  - 单元测试：`tests/local_ipc`（Named Pipe 帧收发与并发路由）
- **验收**：
  - 本地运行 `Claude Code` / `Cursor` / `Antigravity`，通过 `TachyonAgent.exe mcp` 同时连接 **2 台以上远程 Windows**（含 1 台经 `TachyonRepeater` 中继）；
  - 不在远程安装任何 Agent CLI，顺利完成：远程 PowerShell（含中文输出与交互任务杀进程树）、远程文件列表/按行读写/原子修改/上传下载、按需截图与点击输入中文、托盘一键弹出窗口围观。

### Phase 8c：安全审批完善 + GUI 语义增强（UIA）
- **产出文件**：
  - `confirm_dangerous` / `step_by_step` 非阻塞审批弹窗、会话级免确认记忆、人类动鼠标/热键即时抢占暂停；
  - Viewer 可视窗口点击位置/操作框短暂高亮叠加层；
  - 服务端 `kUiTreeReq` / `kUiTreeResp`（基于 Windows UI Automation 提取可交互控件名称、类型、状态与 `bbox`）；
  - 客户端 `gui.wait`（基于帧差分检测变化/稳定）与可选 Set-of-Mark（SoM）编号图标注。
- **验收**：
  - 高危命令与删文件在默认策略下准确弹窗拦截，拒绝后立即中止执行；
  - 复杂桌面应用 / 浏览器弹窗通过 `gui.ui_tree` + `gui.wait` 完成多步精准操控。
