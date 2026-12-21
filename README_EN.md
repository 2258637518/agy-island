<div align="center">

# Agy Island

**Always-on-Top Interactive Dynamic Island & Floating Chat HUD Plugin for Google Antigravity on Windows**

![version](https://img.shields.io/badge/version-1.0.0-blue)
![platform](https://img.shields.io/badge/platform-Windows%20x64-lightgrey)
![license](https://img.shields.io/badge/license-MIT-green)

[简体中文](README.md) | **English**

</div>

An always-on-top, zero-focus-stealing Windows Dynamic Island HUD and floating chat panel for Google Antigravity. It rests unobtrusively along your screen edge or taskbar empty space (with optional always-on fullscreen monitoring and automatic urgent alert pop-ups over fullscreen apps). Click or press a global hotkey (default `Alt+Q`, customizable via recorder) to open a bidirectionally synced chat window — **type and send new messages, read full Markdown AI replies, approve gated commands without stealing focus, and track concurrent multi-island sessions without ever Alt-Tabbing back to the main window**.

## Preview

### Floating Chat Panel & Multi-Island Taskbar Dock

![Agy Island Floating Chat Panel and Taskbar Multi-Island Dock](docs/screenshots/hero-panel.png)

### Top-Edge Floating Island (Concurrent Multi-Island Pills + Live Step Progress)

![Top-Edge Floating Island](docs/screenshots/top-edge-dock.png)

### Settings & Theme / Wallpaper Studio

| General & Multi-Island Concurrency | 6 Color Themes, Custom Accents & Wallpaper Studio |
| :---: | :---: |
| ![General and Multi-Island Settings](docs/screenshots/settings-general.png) | ![Appearance Themes and Wallpaper Studio](docs/screenshots/settings-appearance.png) |

## Key Features

- **Always-on-Top Zero-Focus Monitoring & Fullscreen Alerts**: Native Win32 non-activating overlay that docks cleanly to top/left/right screen edges or taskbar empty space. Supports fullscreen auto-hide or always-visible fullscreen monitoring, while urgent command approvals and AI questions automatically surface above fullscreen apps without stealing focus.
- **Floating Mini-Chat & Full Markdown AI Replies**: Press the global hotkey (default `Alt+Q`) to expand a floating chat panel synced with Antigravity — type and send new messages, switch/create sessions, attach screenshots, or snap to a full-height side dock to read complete AI replies with GFM tables, syntax highlighting, collapsible code blocks, and reply navigation shortcuts.
- **Primary / Satellite Multi-Island Architecture**: 1 primary island + up to 4 concurrent satellite islands (`AUTO` ephemeral / `PIN` persistent, max 5 total) with automatic non-overlapping layout, drag-and-drop positioning, queue snap-back, and layered `Esc` exit that seamlessly restores focus to your previous foreground window.
- **Non-Intrusive Command Approval & AI Question Cards**: Defaults to `host_default` (delegates to Antigravity's native permission policy), with optional `custom_rules` regex gating to approve or deny terminal `CommandLine` calls directly from top-edge cards without stealing focus (including ReDoS safety checks & caching). AI clarification prompts always appear as dedicated alert cards.
- **100% Official APIs & High-Refresh Theme Studio**: Built strictly on official Antigravity local APIs (`ConversationService`, `agentapi send-message --as-user`, `hooks.json`, and byte-offset incremental `transcript.jsonl` streaming) with zero third-party plugin dependencies, 6 built-in themes, custom accents/wallpapers, Acrylic backdrop, and 30–120 FPS spring physics.

## System Requirements

| Requirement | Details |
| --- | --- |
| OS | Windows 10 1809+ / Windows 11 (x64) |
| Host | Google Antigravity (with plugin sidecar & hooks support) |
| Node.js | ≥ 20 (available on `PATH`; the installer can install official LTS via `winget`) |
| WebView2 Runtime | Pre-installed on Windows 11; on Windows 10, install [Evergreen Runtime](https://developer.microsoft.com/microsoft-edge/webview2/) if missing |

> **Zero Third-Party Plugin Dependencies**: Installs directly into Antigravity's official per-user plugin folder (`%USERPROFILE%\.gemini\config\plugins\agy-island`) without bundling any third-party plugin or manager.

## Quick Install (30-Second Setup)

### Option 1: One-Line Install / Update (Recommended)

Run in PowerShell:

```powershell
irm https://github.com/2258637518/agy-island/releases/latest/download/install.ps1 | iex
```

The installer automatically:
1. Verifies Windows x64, Node.js ≥ 20 (offering one-click `winget` installation of official LTS if missing), and WebView2 Runtime.
2. Downloads the latest `agy-island-win-x64.zip` and verifies its `.sha256` checksum.
3. Installs or performs a seamless in-place upgrade into `%USERPROFILE%\.gemini\config\plugins\agy-island` and unblocks `agy-island.exe`.

### Option 2: Offline Double-Click Install

1. Download `agy-island-win-x64.zip` from [Releases](https://github.com/2258637518/agy-island/releases) and extract it.
2. Double-click `install.cmd` inside the extracted folder and follow the prompts.

### Option 3: Manual Install

Download `agy-island-win-x64.zip` from [Releases](https://github.com/2258637518/agy-island/releases) and copy the extracted `agy-island` folder into `%USERPROFILE%\.gemini\config\plugins\`.

### Enable & Launch

1. Restart Antigravity if it is currently running.
2. Open **Settings → Plugins** and confirm **Agy Island** is enabled.
3. Once the island appears on your screen edge or taskbar, press `Alt+Q` to open the chat panel.

> [!NOTE]
> `agy-island.exe` is currently unsigned, so Windows SmartScreen may show an "Unknown publisher" prompt on first launch — click **More info → Run anyway**, or build directly from source below.

### Uninstall

```powershell
powershell -ExecutionPolicy Bypass -File "$env:USERPROFILE\.gemini\config\plugins\agy-island\install.ps1" -Uninstall
```

Append `-Purge` to also remove settings and runtime cache under `%LOCALAPPDATA%\agy-island`, or simply delete the plugin folder.

## Build from Source (Developers)

Prerequisites: Visual Studio 2022+ ("Desktop development with C++" workload) and Node.js ≥ 20.

```powershell
# 1. Build C++20 native shell & run C++ unit tests (auto-downloads WebView2 SDK into native/win32/.deps)
npm run build:native

# 2. Run full Node.js unit & regression tests
npm test

# 3. Package release artifacts into dist/ (agy-island-win-x64.zip, .sha256, and install.ps1)
npm run package

# 4. Hot-deploy to the official per-user plugin folder (override with -TargetDir or $env:AGY_ISLAND_DEPLOY_DIR)
npm run deploy
# Roll back to previous snapshot:
npm run rollback
```

## Project Structure

- `plugin.json` / `hooks.json` — Plugin manifest and root lifecycle hooks
- `install.ps1` / `install.cmd` — One-click installer, updater, and uninstaller
- `sidecars/island/` — Node.js ESM background service (`127.0.0.1` HTTP/SSE + Bearer Token auth)
- `hooks/` — `report-event.mjs` (non-blocking reporter) and `pre-tool-gate.mjs` (command gate)
- `ui/` — Framework-free chat UI, Theme/Wallpaper Studio, and shortcut settings
- `skills/agy-island/` — Antigravity diagnostics and configuration skill
- `native/win32/` — C++20 Win32 + Direct2D + WebView2 statically-linked native floating shell
- `scripts/` — Deployment, rollback, and release packaging scripts
- `tests/` — Node.js unit and regression test suite
- `docs/screenshots/` — README feature preview screenshots (excluded from runtime release zip)

## License

[MIT](LICENSE) © 2026 GloomyBunny
