# tachyon-server-unix

Cross-platform Unix server for **TachyonDesk** built on top of **LibVNCServer** (Plan A), reusing the platform-independent `common/` extension protocol layers (`rfbExtMsg = 101`, `rfbEncodingExtCaps = 0xFFFF8100`).

## Features (MVP)

- **Standard RFB + Extension Channel Bridge** (`ExtBridge`): compatible with existing Windows `TachyonViewer.exe` and `TachyonAgent.exe`.
- **AI Agent Channel (`kChAgent`, ch 6)**:
  - `Caps` negotiation and optional `AgentToken` HMAC-SHA256 authentication (`libsodium`).
  - Streaming POSIX shell (`fork/exec` + `setpgid` process-group cleanup).
  - Unicode typing, window action, clipboard, and UI tree dispatch via clean platform interfaces (`Platform.h`).
- **File Manager Channel (`kChFiles`, ch 5)**:
  - `Roots`, `List`, `Stat`, `MkDir`, `Rename`, `Delete`, `OpenRead`, `Read`, `Close`, `OpenWrite`, `Write`, `CloseWrite` (including resumable temp files).
- **Linux X11 Backend** (`LinuxX11Backend`):
  - Full-display capture via MIT-SHM (`XShmGetImage`) with automatic fallback to `XGetImage`, 64x64 dirty-tile diffing, input injection (`XTest`), and EWMH `WindowAction`.
  - Automatic fallback to `HeadlessBackend` when no X11 display is present.
- **Linux Wayland Backend** (`WaylandPortalBackend`):
  - Uses `xdg-desktop-portal` (`RemoteDesktop` + `ScreenCast` over GIO D-Bus) and `libpipewire-0.3` for compositor-agnostic capture (`BGRx`/`BGRA`/`RGBx`/`RGBA`) and input injection (GNOME, KDE, Hyprland, Sway, etc.). Use `--wayland` or run in a pure Wayland session.
- **Linux AT-SPI2 UI Tree** (`LinuxAtSpiUiTree`):
  - Implements `IUiTreeProvider` emitting the exact same JSON schema as Windows UIA so `tachyon_gui_ui_tree` and Set-of-Mark (`som=true`) work across both OSes.
- **VeNCrypt 0.2 TLS** (`OpenSslTls`):
  - Optional OpenSSL wrapper matching Windows `TachyonServer` (`type 19`, `0x0002`, `260 X509None` / `261 X509Vnc`). Auto-generates a self-signed 2048-bit RSA cert and prints its SHA-256 fingerprint if no cert/key is supplied.
- **Future macOS Backend**:
  - Implement `IScreenCapture` (`ScreenCaptureKit`), `IInputInjector` (`CGEvent`), `IClipboard` (`NSPasteboard`), and `IUiTreeProvider` (`AXUIElement`) in `src/Platform.h`.

## Build (Ubuntu / Debian)

```bash
sudo apt-get update
sudo apt-get install -y build-essential cmake ninja-build pkg-config \
    libvncserver-dev libsodium-dev libssl-dev libx11-dev libxtst-dev libxext-dev \
    libatspi2.0-dev libglib2.0-dev libpipewire-0.3-dev

cmake -S server-unix -B build-unix -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-unix
```

## Run

```bash
# Headless mode (file manager + AI agent shell)
./build-unix/tachyon-server-unix --port 5900 --headless --enable-shell

# Against an existing X11 / Xvfb display with VeNCrypt TLS
./build-unix/tachyon-server-unix --port 5900 --display :0 --tls --require-tls --enable-shell --agent-token "your-secret"
```
