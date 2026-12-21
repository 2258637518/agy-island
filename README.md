# Agy Island（Antigravity 交互式灵动岛）

![version](https://img.shields.io/badge/version-1.0.0-blue) ![platform](https://img.shields.io/badge/platform-Windows%20x64-lightgrey) ![license](https://img.shields.io/badge/license-MIT-green)

Windows 桌面极简交互式悬浮主/子岛插件：平时作为无焦点状态岛停驻在屏幕边缘或任务栏空白区，通过单击或全局唤醒键（默认 `Alt+Q`，支持录制自定义）随时展开与 Antigravity 主窗口双向同步的对话面板，并支持多子岛并发追踪、非抢焦通知卡片、一键切回宿主窗口与命令门控。

## 功能预览

### 悬浮对话面板 & 任务栏多岛停靠

![Agy Island 悬浮对话面板与任务栏多岛停靠](docs/screenshots/hero-panel.png)

### 屏幕顶边灵动岛形态（多子岛并发排开 + 实时步骤进度）

![屏幕顶边灵动岛形态](docs/screenshots/top-edge-dock.png)

### 偏好设置与主题壁纸工作室

| 常规与多子岛并发策略 | 6 套色彩主题、自定义强调色与壁纸工作室 |
| :---: | :---: |
| ![常规与多子岛并发设置](docs/screenshots/settings-general.png) | ![外观主题与壁纸工作室](docs/screenshots/settings-appearance.png) |

## 核心特性

- **主岛 / 子岛并发架构**：1 个主岛 + 最多 4 个并发子岛（`AUTO` 临时自动派生 / `PIN` 常驻手动固定，总上限 5），同停靠区自动排开避让，支持独立拖拽与队列归位。
- **灵活停靠与分层退出**：支持屏幕顶/左/右边缘磁吸、任务栏空白区靠左/靠右、侧边停靠栏全高阅读；`Esc` 分层退出（关闭浮层 → 退出侧栏 → 收起面板并归还焦点）。
- **100% 官方接口与实时双向同步**：对接 `ConversationService`、`agentapi send-message --as-user`、`hooks.json` 与 `transcript.jsonl` 字节偏移增量流，零第三方插件依赖。
- **命令门控与提问提醒解耦**：默认 `host_default`（委托宿主权限策略），支持 `custom_rules` 正则拦截终端 `CommandLine`（含 ReDoS 校验与缓存）；AI 主动提问始终弹出独立提醒卡片。
- **主题壁纸与高刷弹簧动效**：内置 Obsidian / Titanium / Warm / Daylight / System / Custom 6 套主题、8 色快捷强调色与面板壁纸，支持 30–120 FPS 二阶阻尼弹簧动画与 Acrylic 毛玻璃底板。

## 系统要求

| 项目 | 要求 |
| --- | --- |
| 操作系统 | Windows 10 1809+ / Windows 11（x64） |
| 宿主 | Google Antigravity（支持插件 sidecar 与 hooks） |
| Node.js | ≥ 20（需在 `PATH` 中可用；安装脚本支持通过 `winget` 自动安装） |
| WebView2 Runtime | Windows 11 已内置；Windows 10 如缺失请安装 [Evergreen Runtime](https://developer.microsoft.com/microsoft-edge/webview2/) |

> **零第三方插件依赖**：直接安装到 Antigravity 官方用户插件目录 `%USERPROFILE%\.gemini\config\plugins\agy-island`，不捆绑任何第三方插件或管理器。

## 快速安装（30 秒部署）

### 方式一：一行命令安装 / 升级（推荐）

在 PowerShell 中运行：

```powershell
irm https://github.com/GloomyBunny/agy-island/releases/latest/download/install.ps1 | iex
```

脚本会自动完成以下全部步骤：
1. 检查 Windows x64、Node.js ≥ 20（缺失时可选择通过 `winget` 一键安装官方 LTS）与 WebView2 Runtime。
2. 下载最新 `agy-island-win-x64.zip` 并校验 `.sha256` 哈希。
3. 安装或无感热升级到 `%USERPROFILE%\.gemini\config\plugins\agy-island`，自动解除 `agy-island.exe` 标记锁定。

### 方式二：离线包双击安装

1. 从 [Releases](https://github.com/GloomyBunny/agy-island/releases) 下载 `agy-island-win-x64.zip` 并解压。
2. 双击解压目录内的 `install.cmd`，按提示完成环境检查与安装。

### 方式三：手动解压安装

从 [Releases](https://github.com/GloomyBunny/agy-island/releases) 下载 `agy-island-win-x64.zip`，将其中的 `agy-island` 文件夹放入 `%USERPROFILE%\.gemini\config\plugins\`。

### 启用与使用

1. 重启 Antigravity（如果正在运行）。
2. 打开 **设置 → 插件**，确认 **Agy Island** 已启用。
3. 灵动岛出现在屏幕边缘或任务栏后，按 `Alt+Q` 展开对话面板。

> [!NOTE]
> `agy-island.exe` 暂未进行代码签名，首次运行时 Windows SmartScreen 可能提示“未知发布者”，选择“仍要运行”即可。也可以按下文从源码自行编译。

### 卸载

```powershell
powershell -ExecutionPolicy Bypass -File "$env:USERPROFILE\.gemini\config\plugins\agy-island\install.ps1" -Uninstall
```

如需一并清除 `%LOCALAPPDATA%\agy-island` 下的设置与缓存，附加 `-Purge` 参数即可；也可以直接删除上述插件目录。

## 从源码构建（开发者）

前置条件：Visual Studio 2022+（含“使用 C++ 的桌面开发”工作负载）、Node.js ≥ 20。

```powershell
# 1. 编译 C++20 原生外壳并运行 C++ 单测（首次会自动下载 WebView2 SDK 到 native/win32/.deps）
npm run build:native

# 2. 运行 Node.js 全量单测
npm test

# 3. 打包发布产物到 dist/（生成 agy-island-win-x64.zip、.sha256 与 install.ps1）
npm run package

# 4. 本地热部署到官方用户插件目录（支持 -TargetDir 或环境变量 AGY_ISLAND_DEPLOY_DIR 覆盖）
npm run deploy
# 回退到上一版本：
npm run rollback
```

## 目录结构

- `plugin.json` / `hooks.json`：插件清单与根目录生命周期钩子
- `install.ps1` / `install.cmd`：一键安装、热升级与卸载脚本
- `sidecars/island/`：Node.js ESM 后台服务（127.0.0.1 HTTP/SSE + Bearer Token 鉴权）
- `hooks/`：`report-event.mjs`（非阻塞上报）与 `pre-tool-gate.mjs`（命令守卫）
- `ui/`：零框架对话界面、主题壁纸工作室与快捷键设置
- `skills/agy-island/`：Antigravity 诊断与配置技能
- `native/win32/`：C++20 Win32 + Direct2D + WebView2 静态单文件原生悬浮外壳
- `scripts/`：部署 / 回退 / 发布打包脚本
- `tests/`：Node.js 单元与回归测试
- `docs/screenshots/`：README 功能预览截图（不打入运行时发布包）

## 许可证

[MIT](LICENSE) © 2026 GloomyBunny

---

## English Summary

**Agy Island** is a minimalist interactive floating island plugin for Google Antigravity on Windows. It combines a native C++20 Win32/Direct2D/WebView2 shell with a Node.js ESM sidecar using official Antigravity local APIs (`ConversationService`, `agentapi --as-user`, `hooks.json`, and `transcript.jsonl`) — with zero third-party plugin dependencies.

**One-line install / update (PowerShell):**
```powershell
irm https://github.com/GloomyBunny/agy-island/releases/latest/download/install.ps1 | iex
```
Or download `agy-island-win-x64.zip` from [Releases](https://github.com/GloomyBunny/agy-island/releases), extract it, and double-click `install.cmd`. Requires Windows 10 1809+ / 11 x64, Node.js ≥ 20, and the WebView2 Runtime.

**Build from source:** `npm run build:native && npm test && npm run package` (requires Visual Studio 2022+ with C++ workload).

Licensed under the [MIT License](LICENSE).
