# keylume

一个 **Wayland 原生**的 fcitx5 输入法面板：候选词窗口 + 常驻输入法状态指示器。

keylume 是 fcitx5 的 **UI addon**（进程内共享库），直接复用 fcitx5 持有的
Wayland 连接：

- **候选窗**：通过 `zwp_input_popup_surface_v2` 显示，由 niri 等 compositor
  负责跟随光标定位与屏幕边界翻转。
- **状态指示器**：通过 `zwlr_layer_shell_v1` 常驻屏幕角落，显示当前输入法标签，
  点击循环切换输入法。
- **切换提示**：输入法切换时只显示当前输入法图标，不绘制主题皮肤；缺少可用
  图标时回退显示文字。
- **系统托盘**：复用 fcitx5 的 `notificationitem` addon，由 keylume 在 `resume()`
  时启用，显示当前输入法图标、菜单与滚轮切换。
- **渲染**：Cairo + Pango + `wl_shm`，addon 不引入 Qt/GTK 运行时。
- **主题**：内置 `macos`、`wechat` 与 `bocchi`（波奇酱）三种主题；`bocchi`
  使用粉色双层边框、奶油渐变和角色装饰，仅提供浅色外观。
- **设置窗口**：独立的 `keylume-settings`（GTK4 + libadwaita），保存后
  addon 通过 inotify 自动重载配置，无需重启 fcitx5。

> 当前是 **MVP 骨架**：已在 niri 26.04 + fcitx5 5.1.24 上验证 addon 加载、UI
> 切换、状态指示器、候选 popup surface 创建与 shm 提交；候选行绘制由同一套代码
> 的离线渲染测试覆盖。真实输入时的候选窗观感仍需手动输入确认，见文末
> 「验证状态」与「已知限制」。

## 为什么不是 kimpanel 独立进程？

niri 不向客户端暴露全局窗口/光标坐标，第三方进程无法可靠地把候选窗放在光标
下方。`zwp_input_popup_surface_v2` 是唯一由 compositor 负责定位的机制，而它
只能由 fcitx5 进程内的 UI addon 通过 waylandim 取得。

## 依赖

运行时：

- fcitx5（本 MVP 针对 5.1.24 开发）
- cairo、pango、wayland、glib2（GIO，用于读取系统深浅色）
- gtk4、libadwaita ≥ 1.9（仅 `keylume-settings` 需要；侧边栏使用 `AdwSidebar`）

构建时：

- gcc / g++（C++20）、pkg-config
- `wayland-scanner`（`wayland` 包）
- `wayland-protocols`（提供系统 `xdg-shell.xml`、`xdg-output.xml` 等，见下方说明）
- fcitx5 开发头文件，包含 `Fcitx5ModuleWayland` 与
  `Fcitx5ModuleNotificationItem`（Arch: `fcitx5` 包已包含）
- 可选：cmake + ninja

Arch 安装示例：

```bash
sudo pacman -S --needed base-devel pkgconf wayland wayland-protocols \
  cairo pango glib2 gtk4 libadwaita
# 可选：sudo pacman -S --needed cmake ninja
```

构建时会额外生成 `xdg-shell`、`viewporter`、`fractional-scale-v1` 与
`xdg-output` 协议代码。keylume 不使用 xdg-shell；生成它是因为
`wlr-layer-shell` 的 `get_popup` 消息在 `wl_interface` 中引用了
`xdg_popup_interface`，即使不调用该请求，动态加载时也必须解析这个符号。
`viewporter` 与 `fractional-scale-v1` 用于 1.5x 等分数缩放下的 1:1 物理像素
渲染，`xdg-output` 用于取得输出逻辑宽度并限制候选窗最大宽度。

## 构建

### 方式一：开发脚本（无需 CMake）

```bash
./scripts/build-dev.sh
```

产物：`build/libkeylume.so` 与 `build/keylume-settings`。

### 方式二：CMake

```bash
cmake -B build -G Ninja
cmake --build build
```

## 本地测试（不安装到 /usr）

```bash
./scripts/stage-dev.sh
```

然后在一个新终端中启动（**会替换当前 fcitx5 实例**）：

```bash
FCITX_ADDON_DIRS="$PWD/build/stage/lib/fcitx5:/usr/lib/fcitx5" \
FCITX_DATA_DIRS="$PWD/build/stage/share/fcitx5:/usr/share/fcitx5" \
fcitx5 -r -u keylume -D
```

回滚：

```bash
fcitx5 -r -u classicui -D
```

如果输入法被切到别的条目，可以显式恢复（示例为 qingjian）：

```bash
busctl --user call org.fcitx.Fcitx5 /controller \
  org.fcitx.Fcitx.Controller1 SetCurrentIM s qingjian
```

## 验证状态（2026-12-04）

环境：Arch Linux、niri 26.04、fcitx5 5.1.24、eDP-1 2560x1600 @ 1.5x。

已确认：

- addon 出现在 `GetAddons`，`CurrentUI` 切换为 `keylume`。
- 日志依次出现 `attached to wayland display`、`wayland globals ready`、
  `status layer surface created`、`status layer configured 64x28`、
  `status preferred scale 1.5`、`input popup surface created`、
  `panel preferred scale 1.5`、`panel committed ... buffer=... scale=...`、
  `notification item enabled`。
- 状态指示器与候选窗都按 1.5x 渲染：例如 39x36 逻辑面板对应 59x54
  buffer（`wp_viewport` destination 为 39x36，buffer scale 1）。
- 系统托盘注册成功：Noctalia 的 StatusNotifierWatcher 中出现 fcitx 的
  `/StatusNotifierItem`，`IconName=qingjian`、tooltip 标题为“青简”。
- 进程在测试期间保持存活，SIGTERM 后正常卸载 addon。
- 测试结束后恢复 `classicui`，输入法恢复为 `qingjian`。
- 候选行布局、选中高亮、标签/注音颜色由同一套 `computePanelLayout` /
  `paintPanel` 代码离线渲染为 PNG 检查（不是屏幕截图）；深色、浅色、
  overlay + 候选栏组合均已离线检查。
- 候选窗宽度上限与超出部分的裁剪由离线渲染覆盖：`macos` 横排/竖排和
  `bocchi` 横排/竖排均检查了候选栏边界，文字与高亮不会画到候选窗外面。
- 输入法切换浮层检查了 `macos` 与 `bocchi`：图标单独绘制在透明背景上，
  不出现主题面板或装饰；无图标时的文字回退也已离线检查。
- `keylume-settings` 可在 niri 会话中启动，窗口构建无 GTK-CRITICAL。
  `saveConfig()` 的注释/未知键保留、`Layout` 别名和原子写入由离线测试覆盖。

未做的验证：没有模拟键盘输入，因此「真实输入时 compositor 是否把 popup
放在正确位置、点击候选是否可达」需要手动输入确认；设置窗口的控件交互与
inotify 热重载需要在部署新 addon 后手动确认。

## 安装（系统级）

```bash
cmake -B build -G Ninja
cmake --build build
sudo cmake --install build --prefix /usr
```

`keylume.conf` 中 `UIPriority=100`，高于 classicui（0）和 kimpanel（50），
下次启动 fcitx5 时会自动选用 keylume。也可以显式指定：

```bash
fcitx5 -r -u keylume -D
```

安装内容还包括 `/usr/bin/keylume-settings`、桌面入口和图标。完全卸载：删除
`/usr/lib/fcitx5/libkeylume.so`、`/usr/share/fcitx5/addon/keylume.conf`、
`/usr/bin/keylume-settings`、`/usr/share/applications/io.github.quantulr.Keylume.Settings.desktop`、
`/usr/share/icons/hicolor/scalable/apps/keylume.svg` 与
`/usr/share/keylume/themes`，然后用 `fcitx5 -r -u classicui -D` 回滚。

## 配置

### 图形界面

运行 `keylume-settings`（或从桌面环境的设置菜单打开 “keylume 设置”）。窗口包含：

窗口使用侧边栏布局，窄窗口下自动折叠为「列表 → 内容」的导航页：

- 通用：启用/停用 keylume 面板（停用后自动回退到 classicui）；
- 候选栏：主题、候选排布、外观、候选字体、圆角半径、自定义强调色；
- 状态指示器：显示开关、位置、宽度、高度、边距、状态字体；
- 交互：滚轮翻页；
- 配置文件：配置路径。

点「保存」后，`saveConfig()` 只更新已知键，保留文件中的注释和未知键，并通过
同目录临时文件 + rename 原子写入。addon 监听配置目录，检测到
`keylume.conf` 变化后立即调用 `reloadConfig()`，候选栏和状态指示器会实时
更新；不需要 `fcitx5-remote -r` 或重启 fcitx5。

### 配置文件

路径：`~/.config/fcitx5/conf/keylume.conf`（不存在时使用默认值）。也可以直接
手工编辑；保存后同样会被自动重载。

```ini
# 是否启用 keylume 面板；false 时自动回退到 classicui
Enabled=true
# 主题：macos（默认，中性圆角候选栏） / wechat（微信输入法风格） /
#       bocchi（波奇酱，仅浅色）
Style=macos
# horizontal（默认，单行横排） / vertical（纵向列表）
# 引擎通过 CandidateLayoutHint 指定排布时以引擎为准（青简的 layout 就是这样），
# 这里只是引擎未指定时的默认值。
Orientation=horizontal
# 外观：auto / light / dark
Theme=auto
Font=Noto Sans CJK SC 10
StatusFont=Noto Sans CJK SC Bold 9
# 可选；留空时使用当前主题的默认强调色（macOS 蓝 / 微信绿 / 波奇酱玫瑰粉）
# AccentColor=#0A84FF
CornerRadius=8

ShowStatus=true
# top-left / top-right / bottom-left / bottom-right
StatusPosition=bottom-right
StatusWidth=64
StatusHeight=28
StatusMargin=12

WheelForPaging=true
```

候选栏使用圆角矩形：`Orientation=horizontal` 时单行横排，`vertical` 时
纵向列表。候选栏不绘制展开或翻页按钮；翻页使用引擎的翻页键，或在候选栏上
滚动滚轮（`WheelForPaging=true`）。排布优先级与 classicui 相同：引擎通过
`CandidateList::layoutHint()`（`CandidateLayoutHint`）指定方向时覆盖
`Orientation`，只有 `NotSet` 才使用配置值；青简的横排/竖排设置由此生效。
三种主题共享候选方向与交互：

- `Style=macos`（默认）：中性配色，选中项为系统蓝圆角矩形、白字白数字，
  未选中候选使用小号灰数字。
- `Style=wechat`：微信输入法风格。浅色外观为纯白背景，深色外观为深灰背景，
  强调色默认微信绿 `#07C160`；选中项为绿色胶囊、白字白数字，候选编号字号
  略大、候选间距更宽。
- `Style=bocchi`：波奇酱主题。粉色双层边框、奶油渐变背景与玫瑰色强调色，
  候选译文显示在候选词下方；没有译文时按单行高度排版，横排固定单行。
  窗口周围绘制音箱、人物、音频线、星星和音符，竖排时人物位于窗口左侧。
  该主题只有浅色外观，
  `Theme=dark/auto` 会被忽略。素材来自青简，授权信息见
  `data/themes/bocchi/README.md`。

候选注释（如青简的译文）在 `macos`/`wechat` 中以更小字号显示在候选词右侧，
在 `bocchi` 中显示在候选词下方。`macos`/`wechat` 使用纯色不透明背景，
`bocchi` 使用不透明渐变和双层描边；面板不做背景模糊。`AccentColor`
可覆盖三种主题的强调色。aux 不显示，预编辑交给 compositor 内联渲染。

输入法切换时 fcitx5 下发的 overlay 提示改为显示当前输入法的图标；图标
单独绘制，不套用候选窗的皮肤或背景。找不到图标（`Icon=` 缺失或没有可用
的 PNG）时回退显示文字。

`Theme=auto`（外观跟随系统）通过 `org.freedesktop.portal.Settings` 读取
`org.freedesktop.appearance color-scheme`；读取失败时回退深色。同时监听 portal
的 `SettingChanged` 信号，系统切换外观后立即生效，无需重启。

keylume 使用 inotify 监听配置目录；保存配置后自动重载，候选栏会立即更新。
引擎给出的候选方向（如青简切换横竖排）不走配置文件，会在下一次候选列表
更新时自动跟随，也无需重启。

## 调试

```bash
# 前台日志
FCITX_ADDON_DIRS=... FCITX_DATA_DIRS=... fcitx5 -r -u keylume -D

# Wayland 协议
WAYLAND_DEBUG=1 fcitx5 -r -u keylume -D 2>&1 | grep -i input_popup

# 当前 UI / 输入法
busctl --user call org.fcitx.Fcitx5 /controller \
  org.fcitx.Fcitx.Controller1 CurrentUI
```

## 已知限制（MVP）

- 只处理 `frontendName() == "wayland_v2"` 的输入上下文。XWayland / XIM
  应用不显示候选窗（状态指示器仍工作）。
- 分数缩放通过 `wp_fractional_scale_v1` + `wp_viewporter` 实现；compositor
  不提供这两个全局时回退到整数 buffer scale。
- 多输出不同缩放：面板在重建 surface 时使用最近一次 `preferred_scale`，
  随后由新 output 的事件纠正，首次绘制可能有极短过渡。
- 无动画。`macos`/`wechat` 使用纯色不透明背景与统一圆角的 1px 描边；
  `bocchi` 使用奶油渐变、双层描边和静态装饰图。三种主题都不做毛玻璃或
  背景模糊。
- 候选窗支持横排（默认）与竖排；候选栏不绘制展开/翻页按钮，翻页使用
  引擎的翻页键或候选栏上的滚轮。候选窗不是键盘焦点，不拦截键盘。
- 面板不渲染 aux 和面板内预编辑（preedit 由 compositor 内联显示）；
  候选注释会以较小字号显示。横排候选窗最大宽度为当前输出逻辑宽度减 8px；
  多输出时取最窄输出，拿不到输出尺寸时回退 900px。超出上限的候选会被裁剪
  到候选窗圆角以内，不会画到窗口外面。
- 输入法切换浮层固定显示当前输入法的图标；青简的中英切换提示也不再显示
  “中/英”文字。没有可用图标时才会回退显示原始文字。
- 宽度上限和裁剪只影响显示。keylume 是 UI addon，不能阻止引擎继续接收输入，
  也不能让引擎重新分页；需要限制键入本身时必须修改青简或 fcitx5 引擎。
- 提供独立的 `keylume-settings`；尚未集成到 fcitx5-configtool。
- 候选窗的鼠标点击依赖 compositor 向 `zwp_input_popup_surface_v2` 发送
  指针事件；若不支持，仍可用键盘选词，滚轮翻页也可能不可用。
- 状态指示器是 `overlay` layer surface，会占据所配置角落的一小块区域并截获
  该区域的点击；不需要时可设 `ShowStatus=false`。
- 托盘图标复用 fcitx5 的 `notificationitem`，显示输入法元数据中的
  `Icon`（qingjian），不是状态指示器里的“青”字；文字图标渲染原本依赖 classicui。
  桌面环境需要提供 StatusNotifierWatcher/tray host，否则托盘不可见。
- `notificationitem` 不可用时 keylume 仍正常加载，只会少一个托盘图标。
- 依赖 fcitx5 内部接口（`waylandim` 的 `getInputMethodV2`），升级 fcitx5
  后需要重新核对并重新编译；详见 `docs/architecture.md`。

## 目录

```
src/
  addon.cpp         AddonFactory 注册
  keylume.cpp/.h    UserInterface 调度、面板模型、状态提取、交互、配置监听
  wayland.cpp/.h    Wayland surface、shm buffer、Cairo 渲染
  settings.cpp      GTK4 + libadwaita 设置窗口
  config.cpp/.h     配置文件读取、保留注释的原子写入
  theme.cpp/.h      调色板与 portal 深浅色
  panelview.h       纯数据模型
  waylandim_public.h       （来自 fcitx5，LGPL-2.1-or-later）
  zwp_input_method_v2.h    （来自 fcitx5，LGPL-2.1-or-later）
protocols/          input-method-unstable-v2、wlr-layer-shell-unstable-v1
                    （xdg-shell、viewporter、fractional-scale-v1 与
                    xdg-output 在构建时从系统的 wayland-protocols 生成）
data/
  keylume.conf      addon 元数据
  keylume-user.conf.example
  io.github.quantulr.Keylume.Settings.desktop
  keylume.svg       设置窗口图标
  themes/bocchi/    波奇酱主题素材与授权说明
scripts/            构建与暂存脚本
docs/architecture.md
CLAUDE.md           仓库开发约定与常用命令
```

## 许可证与第三方代码

本项目以 **LGPL-2.1-or-later** 发布。

- `src/waylandim_public.h` 与 `src/zwp_input_method_v2.h` 复制自
  fcitx5 5.1.24（LGPL-2.1-or-later），仅用于与 fcitx5 内部接口/ABI 对齐。
- `protocols/input-method-unstable-v2.xml` 来自 fcitx5 / wayland-protocols。
- `protocols/wlr-layer-shell-unstable-v1.xml` 来自 wlr-protocols（MIT）。
- `data/themes/bocchi/` 的配色、布局与素材来自青简
  `qingjian-themes/examples/bocchi`；`theme.json` 与 SVG 为
  GPL-3.0-or-later，人物形象权利归原作者与 Aniplex，不随 GPL 授出。
  详见该目录下的 `README.md` 与 `source/README.md`。
- 为兼容 C++，`namespace` 参数已重命名为 `namespace_`，不影响线协议。
