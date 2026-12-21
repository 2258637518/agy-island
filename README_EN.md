<div align="center">

# Agy Island

**Minimalist Interactive Floating Island Plugin for Google Antigravity on Windows**

![version](https://img.shields.io/badge/version-1.0.0-blue)
![platform](https://img.shields.io/badge/platform-Windows%20x64-lightgrey)
![license](https://img.shields.io/badge/license-MIT-green)

[简体中文](README.md) | **English**

</div>

A minimalist, focus-free floating primary & satellite island plugin for Google Antigravity on Windows. It rests quietly along your screen edge or taskbar empty space as a live status island, and expands on click or global hotkey (default `Alt+Q`, customizable via recorder) into a real-time chat panel synced bidirectionally with Antigravity — complete with concurrent multi-island tracking, non-intrusive notification cards, one-click host focus, and regex command gating.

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

- **Primary / Satellite Multi-Island Architecture**: 1 primary island + up to 4 concurrent satellite islands (`AUTO` ephemeral / `PIN` persistent, max 5 total). Capsules in the same dock zone automatically spread out without overlapping, and support independent dragging and queue snap-back.
- **Flexible Docking & Layered `Esc` Exit**: Magnetically docks to top/left/right screen edges, left/right taskbar empty space, or full-height side-dock reading mode. Pressing `Esc` exits cleanly layer by layer (close overlays → exit side-dock → collapse panel and restore focus).
- **100% Official APIs & Real-Time Bidirectional Sync**: Built strictly on official Antigravity local APIs (`ConversationService`, `agentapi send-message --as-user`, `hooks.json`, and byte-offset incremental `transcript.jsonl` streaming) with zero third-party plugin dependencies.
- **Decoupled Command Gate & AI Question Alerts**: Defaults to `host_default` (delegates to Antigravity's native permission policy), with optional `custom_rules` regex gating on terminal `CommandLine` (including ReDoS safety validation & caching). AI clarification prompts always surface as dedicated alert cards.
- **Themes, Wallpaper Studio & High-Refresh Spring Motion**: 6 built-in themes (Obsidian / Titanium / Warm / Daylight / System / Custom), 8 quick accent colors, custom panel wallpaper, Acrylic frosted-glass backdrop, and 30–120 FPS critically-damped spring physics.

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
