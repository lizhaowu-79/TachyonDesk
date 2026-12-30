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
  - Full-display capture (`XGetImage`) and input injection (`XTest`).
  - Automatic fallback to `HeadlessBackend` when no X11 display is present.
- **Future macOS Backend**:
  - Implement `IScreenCapture` (`ScreenCaptureKit`), `IInputInjector` (`CGEvent`), `IClipboard` (`NSPasteboard`), and `IUiTreeProvider` (`AXUIElement`) in `src/Platform.h`.

## Build (Ubuntu / Debian)

```bash
sudo apt-get update
sudo apt-get install -y build-essential cmake ninja-build pkg-config \
    libvncserver-dev libsodium-dev libx11-dev libxtst-dev libxext-dev

cmake -S server-unix -B build-unix -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-unix
```

## Run

```bash
# Headless mode (file manager + AI agent shell)
./build-unix/tachyon-server-unix --port 5900 --headless --enable-shell

# Against an existing X11 / Xvfb display
./build-unix/tachyon-server-unix --port 5900 --display :0 --enable-shell --agent-token "your-secret"
```
