---
name: agy-island
description: 诊断、配置和管理 Agy Island（Antigravity 桌面交互式灵动岛）的 Sidecar 服务、全局快捷键、窗口定位与命令审批策略。当用户询问灵动岛运行状态、排查热键冲突、需要修改设置或部署更新时使用。
---

# Agy Island 灵动岛运维指南

## 1. 运行状态与日志路径

- 运行时元数据：`%LOCALAPPDATA%\agy-island\runtime.json`（包含当前 Sidecar 监听的 `127.0.0.1` 端口、`pid`、`nativePid` 与状态）
- 持久化配置：`%LOCALAPPDATA%\agy-island\settings.json`
- 原生外壳 WebView2 缓存：`%LOCALAPPDATA%\agy-island\webview2`

## 2. 常用诊断命令（Windows PowerShell）

读取运行时信息并检查 `/api/health`：

```powershell
$rtPath = Join-Path $env:LOCALAPPDATA "agy-island\runtime.json"
if (Test-Path $rtPath) {
  $rt = Get-Content $rtPath -Raw | ConvertFrom-Json
  Invoke-RestMethod -Uri "http://127.0.0.1:$($rt.port)/api/health"
} else {
  Write-Host "runtime.json 不存在，Agy Island Sidecar 尚未启动"
}
```

检查当前配置：

```powershell
$cfgPath = Join-Path $env:LOCALAPPDATA "agy-island\settings.json"
if (Test-Path $cfgPath) { Get-Content $cfgPath -Raw }
```

## 3. 核心配置说明

- `hotkey`：全局呼出快捷键（默认 `Alt+Q`，严禁设置单独的 `Esc`）。
- `expandMode`：`top_drop`（紧贴顶边下拉）或 `spotlight`（屏幕中上方弹出）。
- `monitorMode`：`active`（跟随当前活跃窗口所在显示器）或 `primary`（固定主显示器）。
- `approvalMode`：
  - `host_default`（默认）：跟随 Antigravity 原生权限设定，Antigravity 不停就不报；原生阻塞时提示 `[去主窗确认]`。
  - `custom_rules`：命中 `approvalRules` 正则的 `run_command` 在灵动岛顶边零抢焦审批。
  - `off`：关闭命令审批卡片。
