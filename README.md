# Codex Usage Card V3

Windows 10/11 x64 原生 Codex 用量悬浮卡片。使用 C++、Win32 与 GDI+，不依赖 Electron、WebView 或 .NET，也不需要管理员权限。

[下载最新便携版](https://github.com/Ezj-Amon/codex-usage-card/releases/latest/download/CodexUsageCard-portable.zip)

## 数据来源

1. 优先通过本机 Codex CLI 的 `codex app-server` 读取当前账户套餐、额度、Credits 与重置额度。
2. 同时只读 `%USERPROFILE%\.codex\sessions`，汇总最近 30 天实际 token 用量、每日柱状图和最常用模型。
3. 今日与 30 日费用是根据会话 token 分类和对应模型的 OpenAI 标准 API 单价计算的估算值，不是订阅账单。
4. Spark 区块始终保留；只有 Codex 返回 Spark 限额时才显示百分比，否则明确显示“暂无数据”，不会伪造额度。

程序不会读取 `auth.json`、认证 token、账户邮箱或 Codex 数据库。额度、套餐和 Credits 不使用演示值。

## 使用

1. 下载便携版并运行 `CodexUsageCard.exe`。
2. 将卡片拖到屏幕左侧、右侧或顶部，离开后会缓动收起为 8 DIP 操作条。
3. 悬停操作条展开；单击展开后的卡片可固定。
4. 右键卡片或托盘图标可刷新数据、查看来源、设置统一透明度、缩放、置顶、鼠标穿透、自动收起和开机启动。
5. 鼠标穿透或隐藏后可按 `Ctrl+Alt+C`，也可从托盘恢复。

右键菜单可按 `Esc` 或点击菜单外部直接取消，不会误执行功能。透明度在默认、悬停、拖动和菜单状态下保持一致。贴边动画按桌面合成帧推进，缩放和操作条使用缓存画面，移动期间不重复重绘整张卡片。

## 构建

```powershell
pwsh -NoProfile -File .\build.ps1
```

首次构建会将便携 LLVM-MinGW 下载到被忽略的 `.tools` 目录。发布文件位于 `dist`。

交互回归测试会移动鼠标并临时启动测试实例，请先退出正在运行的卡片：

```powershell
pwsh -NoProfile -File .\scripts\test-interactions.ps1
```

## 设置

设置保存在 `%LOCALAPPDATA%\CodexUsageCard\settings.json`，包括位置、缩放、透明度、置顶、穿透、自动收起、贴边方向和可选 `codexCliPath`。
