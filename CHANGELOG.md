# Changelog

本项目遵循 [语义化版本](https://semver.org/lang/zh-CN/)。

## [1.0.0] - 2026-12-21

首个正式版本。

### 新增
- **主岛 / 子岛并发架构**：1 个主岛 + 最多 4 个子岛（`AUTO` 自动派生 / `PIN` 常驻固定），同停靠区自动排开避让、独立拖拽与队列归位。
- **停靠与分层退出**：屏幕顶/左/右边缘磁吸、任务栏空白区靠左/靠右、侧边全高停靠栏；`Esc` 分层退出。
- **实时双向对话面板**：基于 `ConversationService`、`agentapi send-message --as-user`、`hooks.json` 与 `transcript.jsonl` 字节偏移增量流同步宿主对话。
- **非抢焦通知卡片**：命令审批、AI 提问提醒、回合完成卡片按优先级调度。
- **命令门控**：默认委托宿主权限策略（`host_default`），可选 `custom_rules` 正则拦截终端命令（含 ReDoS 校验）。
- **全局唤醒键**：默认 `Alt+Q`，支持录制自定义与冲突检测；应用内快捷键可配置。
- **Markdown 渲染**：GFM 表格、任务列表、代码高亮、长代码块折叠、`file:///` 链接转文件标签、流式未闭合代码块容错。
- **安全**：Sidecar 仅绑定 `127.0.0.1`，Bearer Token 鉴权，Origin/Host 校验，命令白名单。
- **原生外壳**：C++20 Win32 + Direct2D + WebView2 静态链接单文件，弹簧物理动画与统一帧调度器。

[1.0.0]: https://github.com/GloomyBunny/agy-island/releases/tag/v1.0.0
