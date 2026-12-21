# Agy Island（Antigravity 交互式灵动岛）

![version](https://img.shields.io/badge/version-1.0.0-blue) ![platform](https://img.shields.io/badge/platform-Windows%20x64-lightgrey) ![license](https://img.shields.io/badge/license-MIT-green)

Windows 桌面极简交互式悬浮主/子岛插件：平时作为无焦点状态岛停驻在屏幕边缘或任务栏空白区，通过单击或全局唤醒键（默认 `Alt+Q`，支持录制自定义）随时展开与 Antigravity 主窗口双向同步的对话面板，并支持多子岛并发追踪、非抢焦通知卡片、一键切回宿主窗口与命令门控。

## 核心特性

- **主岛 / 子岛并发架构**：1 个主岛 + 最多 4 个并发子岛（`AUTO` 临时自动派生 / `PIN` 常驻手动固定，总上限 5），同停靠区自动排开避让，支持独立拖拽与队列归位。
- **灵活停靠与分层退出**：支持屏幕顶/左/右边缘磁吸、任务栏空白区靠左/靠右、侧边停靠栏全高阅读；`Esc` 分层退出（关闭浮层 → 退出侧栏 → 收起面板并归还焦点）。
- **100% 官方接口与实时双向同步**：对接 `ConversationService`、`agentapi send-message --as-user`、`hooks.json` 与 `transcript.jsonl` 字节偏移增量流。
- **命令门控与提问提醒解耦**：默认 `host_default`（委托宿主权限策略），支持 `custom_rules` 正则拦截终端 `CommandLine`（含 ReDoS 校验与缓存）；AI 主动提问始终弹出独立提醒卡片。

## 系统要求

| 项目 | 要求 |
| --- | --- |
| 操作系统 | Windows 10 1809+ / Windows 11（x64） |
| 宿主 | Google Antigravity（支持插件 sidecar 与 hooks） |
| Node.js | ≥ 20（需在 `PATH` 中可用） |
| WebView2 Runtime | Windows 11 已内置；Windows 10 如缺失请安装 [Evergreen Runtime](https://developer.microsoft.com/microsoft-edge/webview2/) |

## 安装（普通用户）

1. 从 [Releases](https://github.com/GloomyBunny/agy-island/releases) 下载 `agy-island-v1.0.0-win-x64.zip`（可用同名 `.sha256` 文件校验）。
2. 解压，将其中的 `agy-island` 文件夹整体放入 Antigravity 插件目录，例如：
   ```
   %USERPROFILE%\.gemini\config\plugins\agy-island
   ```
3. 重启 Antigravity，在 **Customizations / Plugins** 中启用 **Agy Island**。
4. 灵动岛出现在屏幕顶部后，按 `Alt+Q` 展开对话面板。

> [!NOTE]
> `agy-island.exe` 暂未进行代码签名，首次运行时 Windows SmartScreen 可能提示“未知发布者”，选择“仍要运行”即可。也可以按下文从源码自行编译。

### 卸载

在 Antigravity 中禁用插件后删除 `agy-island` 文件夹即可。运行时设置保存在 `%LOCALAPPDATA%` 下的 agy-island 目录中，可一并删除。

## 从源码构建（开发者）

前置条件：Visual Studio 2022+（含“使用 C++ 的桌面开发”工作负载）、Node.js ≥ 20。

```powershell
# 1. 编译 C++20 原生外壳并运行 C++ 单测（首次会自动下载 WebView2 SDK 到 native/win32/.deps）
npm run build:native

# 2. 运行 Node.js 全量单测
npm test

# 3. 打包发布 zip（输出到 dist/）
npm run package
```

本地开发部署（作者个人工作流，默认目标为 `G:\agy-plugins\agy-island`，可用 `-TargetDir` 覆盖）：

```powershell
powershell -ExecutionPolicy Bypass -File scripts/deploy-plugin.ps1 -Deploy -TargetDir "$env:USERPROFILE\.gemini\config\plugins\agy-island"
# 回退到上一版本
powershell -ExecutionPolicy Bypass -File scripts/deploy-plugin.ps1 -Rollback -TargetDir "$env:USERPROFILE\.gemini\config\plugins\agy-island"
```

## 目录结构

- `plugin.json` / `hooks.json`：插件清单与根目录生命周期钩子
- `sidecars/island/`：Node.js ESM 后台服务（127.0.0.1 HTTP/SSE + Bearer Token 鉴权）
- `hooks/`：`report-event.mjs`（非阻塞上报）与 `pre-tool-gate.mjs`（命令守卫）
- `ui/`：零框架对话界面与设置面板
- `skills/agy-island/`：Antigravity 诊断与配置技能
- `native/win32/`：C++20 Win32 + Direct2D + WebView2 静态单文件原生悬浮外壳
- `scripts/`：部署 / 回退 / 发布打包脚本
- `tests/`：Node.js 单元与回归测试

## 许可证

[MIT](LICENSE) © 2026 GloomyBunny

---

## English Summary

**Agy Island** is a minimalist obsidian-dark interactive floating island plugin for Google Antigravity on Windows. It combines a native C++20 Win32/Direct2D/WebView2 shell with a Node.js ESM sidecar using official Antigravity local APIs (`ConversationService`, `agentapi --as-user`, `hooks.json`, and `transcript.jsonl`).

**Install:** download `agy-island-v1.0.0-win-x64.zip` from Releases, extract the `agy-island` folder into `%USERPROFILE%\.gemini\config\plugins\`, restart Antigravity and enable the plugin. Requires Windows 10/11 x64, Node.js ≥ 20 and the WebView2 Runtime.

**Build from source:** `npm run build:native && npm test && npm run package` (requires Visual Studio 2022+ with C++ workload).

Licensed under the [MIT License](LICENSE).
