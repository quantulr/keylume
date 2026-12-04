# CLAUDE.md

本文件为在此仓库工作的 Claude Code 提供项目上下文和操作约定。

## 项目概览

keylume 是 fcitx5 的 **Wayland 原生 UI addon**（进程内共享库），提供：

- 候选窗：`zwp_input_popup_surface_v2`，由 compositor（主要验证环境为 niri）
  负责定位；
- 状态指示器：`zwlr_layer_shell_v1`；
- 系统托盘：复用 fcitx5 的 `notificationitem`；
- 独立设置窗口 `keylume-settings`：GTK4 + libadwaita。

addon 本身使用 C++20、Cairo、Pango、`wl_shm`，不链接 Qt/GTK。主题有
`macos`、`wechat`、`bocchi`（素材位于 `data/themes/bocchi/`，有单独的
授权说明）。

## 代码地图

- `src/keylume.cpp`：`UserInterface` 实现，负责 `InputPanel` → `PanelView`、
  状态提取、点击/翻页、配置监听。
- `src/wayland.cpp`：Wayland surface、shm buffer、布局与 Cairo 绘制。
- `src/panelview.h`：渲染层纯数据模型。
- `src/theme.cpp`：调色板、主题与 portal 深浅色。
- `src/config.cpp`：配置读取与保留注释的原子写入。
- `src/settings.cpp`：GTK4 设置窗口，只链接到独立可执行文件。
- `docs/architecture.md`：完整技术方案、内部依赖和里程碑。

## 构建与验证

优先使用无 CMake 的开发脚本：

```bash
./scripts/build-dev.sh
```

产物：

- `build/libkeylume.so`
- `build/keylume-settings`

CMake 是可选路径；当前环境未必安装 cmake，不要假设它可用。若需要暂存并
手动运行：

```bash
./scripts/stage-dev.sh
```

验证约定：

- 可以离线用 Cairo 渲染 PNG 检查布局、颜色和裁剪；
- **不要截图**，也**不要模拟键盘输入**；
- **不要自行重启 fcitx5**，需要重启或在真实会话中验证时先征得用户同意；
- 不要修改用户的 fcitx5/输入法配置，除非用户明确要求。

## 打包（Arch）

`packaging/arch/PKGBUILD` 使用 `keylume-$pkgver.tar.gz` 作为源码包。

流程：

1. 递增 `pkgrel`；
2. 生成 `packaging/arch/keylume-0.2.0.tar.gz`；
3. `cd packaging/arch && updpkgsums`；
4. `makepkg -f -c`。

注意 `packaging/arch/make-source.sh` 只从 `git HEAD` 打包。如果工作区有未提交
改动，需要先用临时 treeish（例如 `git stash create`）再 `git archive`，否则
源码包会缺少当前改动。包产物被 `.gitignore` 忽略，不提交进仓库。

## 关键行为与约束

- **UI addon 不能阻止键入。** fcitx5 先处理按键再生成 `InputPanel`，
  `UserInterface` 没有按键否决 API。屏幕宽度上限只影响绘制；“超过宽度就不
  能继续输入”必须改青简或 fcitx5 引擎，不能在 keylume 里伪装实现。
- 横排候选窗宽度上限来自 `xdg-output` 的逻辑宽度：取最窄输出减 8px，
  回退 900px。候选矩形仍按完整内容布局，绘制时裁剪到候选栏圆角或
  `bocchi` 内层边框以内。
- `bocchi` 横排固定单行，不做自动换行；竖排有独立的紧凑行距。无候选注释
  时不预留第二行高度。
- 输入法切换提示由 `InputPanel::overlayMessage` 下发。keylume 解析当前输入法
  `InputMethodEntry::icon()` 后只绘制图标；图标浮层不套用主题皮肤或 `bocchi`
  装饰，surface 只保留图标和 4px 透明边距。图标不可用时回退绘制文字。
- 所有 Wayland 对象创建都要判空；获取 buffer 失败时跳帧，不能抛异常。
  addon 崩溃会带走整个 fcitx5 进程。
- `wlr-layer-shell` 的 `get_popup` 在 `wl_interface` 中引用
  `xdg_popup_interface`，即使不调用也必须生成 xdg-shell 协议代码。
- 为 Wayland 代理注册 listener 时必须填满当前绑定版本可能收到的所有事件，
  否则 libwayland 遇到 NULL 回调会 abort。

## 协作约定

- 始终用中文回复；技术术语和代码标识符保留原文。
- 只有用户明确要求时才 `git commit` / `git push`。
- 提交信息使用 Conventional Commits；提交信息末尾加：
  `Co-Authored-By: Claude Code <noreply@anthropic.com>`
- 不要回滚或覆盖用户已有的未提交改动；打包相关的 `pkgrel` 和校验和变化
  通常是刻意修改。
