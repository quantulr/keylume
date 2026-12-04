# keylume 技术方案

## 1. 目标与范围

### MVP（当前代码）

- fcitx5 UI addon，`UserInterface` 同时处理：
  - `InputPanel`：预编辑、候选、aux、overlay message；
  - `StatusArea`：当前输入法标签与激活状态。
- 候选窗：`zwp_input_popup_surface_v2`（niri 负责定位）。
- 状态指示器：`zwlr_layer_shell_v1`，固定锚点。
- Cairo + Pango + shm 渲染；鼠标点击选词、滚轮翻页、点击状态指示器切换输入法。
- 深/浅色外观，`auto` 读取 portal `color-scheme`。
- `wp_fractional_scale_v1` + `wp_viewporter`：按 1.5x 等分数缩放直接渲染，
  buffer 与物理像素 1:1。

### 非目标（M2/M3）

- X11 / XWayland / XIM 候选窗（需要 xcb 后端）。
- 多输出精细定位。
- 动画、毛玻璃、完整主题编辑器。
- fcitx5-configtool 配置页（设置通过独立的 `keylume-settings` 提供）。

## 2. 架构

```
 GTK4 / Qt6 应用
      │ text-input-v3（客户端 side）
      ▼
    niri ──input-method-v2──▶ fcitx5 进程
                                ├─ waylandim（持有 zwp_input_method_v2）
                                └─ keylume（UserInterface）
                                     ├─ PopupSurface   → zwp_input_popup_surface_v2
                                     └─ StatusSurface  → wlr-layer-shell
```

### 2.1 UI addon 选择

- `data/keylume.conf`：`Category=UI`、`UIPriority=100`。
- `UserInterfaceManager::load()` 按 UIPriority 降序选择第一个
  `available()` 为 true 的 UI（见 fcitx5 `src/lib/fcitx/userinterfacemanager.cpp`）。
- `available()` 返回配置中的 `Enabled`：关闭时 `UserInterfaceManager`
  会跳过 keylume 并回退到下一个可用 UI（通常是 classicui），重新开启时
  切回 keylume；两种切换都无需重启 fcitx5。回退依赖 UI 自动选择；如果
  启动时用 `-u keylume` 强制指定，候选列表里只有 keylume，停用后不会自动
  出现其他 UI。Wayland 连接晚到时 UI 仍可被选中，连接建立后由 `onReady`
  刷新；未连接时所有操作安全地 no-op。

### 2.2 候选窗

1. 通过 `wayland` addon 的
   `addConnectionCreatedCallback` 取得 fcitx5 的 `wl_display*`（该回调会立即
   对已有连接触发，见 `src/modules/wayland/waylandmodule.cpp`）。
2. 在同一个 display 上创建自己的 registry，绑定 `wl_compositor` / `wl_shm` /
   `wl_seat` / `zwlr_layer_shell_v1`。不自行 dispatch，事件由 fcitx5 的
   wayland 模块事件循环派发。
3. 对每个 `wayland_v2` 输入上下文：
   - 通过 `waylandim` addon 的公共 addon 接口
     `IWaylandIMModule::getInputMethodV2(InputContext*)`
     取得 `zwp_input_method_v2*`；
   - 创建 `wl_surface`，调用
     `zwp_input_method_v2_get_input_popup_surface(im, surface)` 赋角色；
   - 渲染到 `wl_shm` ARGB buffer，attach/commit。位置、翻转、裁剪由
     compositor 处理。
4. 输入上下文变化（指针或 fabric）时销毁并重建 popup surface；隐藏时先销毁
   `zwp_input_popup_surface_v2` 再销毁 `wl_surface`（协议要求）。
5. 布局在创建 popup surface 之前完成。面板只渲染候选栏与 overlay；
   仅含 preedit/aux 的输入面板直接隐藏，预编辑交给 compositor 的
   `text-input` 内联渲染。

### 2.3 状态指示器

- 同一 `wl_display` 上创建 layer surface：
  - layer：`overlay`；
  - anchor：按配置四角之一；
  - `exclusive_zone = 0`，不挤占工作区；
  - `keyboard_interactivity = none`，不抢键盘焦点；
  - buffer scale：2（整数超采样）。
- configure 后绘制；文本/激活状态变化时重绘。
- 点击切换当前输入法组内的下一个输入法：
  `InputMethodManager::setDefaultInputMethod()`。
- 无焦点时保留最后一次状态；启动时回退到当前组的默认输入法标签
  （`InputMethodEntry::label()`）。

### 2.4 渲染

- `cairo_image_surface_create_for_data` + `CAIRO_FORMAT_ARGB32`；
  `cairo_surface_set_device_scale(sx, sy)` 后按逻辑坐标绘制。
- 分数缩放：每个 surface 创建 `wp_fractional_scale_v1` 与 `wp_viewport`。
  收到 `preferred_scale`（1/120 单位）后，buffer 像素 = 逻辑尺寸 × scale，
  `wl_surface` buffer scale 固定为 1，`wp_viewport.set_destination()` 设为
  逻辑尺寸。compositor 因此按 1:1 物理像素采样，Pango 文字不再被拉伸。
- 无 `viewporter` / `fractional-scale` 时回退到整数 buffer scale。
- 状态指示器与候选窗分别跟踪 preferred scale；surface 重建时先用最近一次
  已知 scale 绘制，避免首帧模糊。
- Pango 负责字体与中文回退。默认字体 `Noto Sans CJK SC 10`。
- Buffer 池：每个 surface 最多 4 个 shm buffer，`wl_buffer.release` 事件
  标记空闲；全部忙时跳帧。
- `Style=macos / wechat / bocchi` 映射为 `Skin`；前两种主题共享布局与绘制
  代码，只通过 `PanelMetrics` 切换间距、编号字号、胶囊内边距和调色板。
  `bocchi` 使用独立布局与绘制分支：
  - surface 比候选窗口更大，四周留出装饰区；音频线、音箱、人物、星星、
    拨片和音符从 `data/themes/bocchi/images/` 的 PNG 绘制。
  - 窗口使用粉色外层、奶油渐变内层与双层描边；候选编号在左，候选词与
    注释分两行显示。没有候选注释时按单行高度排版，不预留第二行空间。
  - 横排固定单行；竖排人物位于窗口左侧，装饰散在四周。
  - 页面几何仍由 `computePanelLayout()` 计算；候选矩形包含装饰偏移，
    点击命中沿用同一组 `candRects`。
- 候选栏为圆角矩形。`Orientation=horizontal` 时单行横排，`vertical` 时
  纵向列表；`macos`/`wechat` 的选中项为强调色圆角矩形 + 白字，未选中候选
  的数字使用次级色；编号字号 macOS 为 0.76 倍、微信风格为 0.86 倍；候选
  注释（如青简译文）用 0.82 倍字号显示在候选词右侧。`bocchi` 的注释显示在
  候选词下方，选中项使用玫瑰色渐变和深色文字。候选栏不绘制展开或翻页
  按钮，翻页由引擎的翻页键或滚轮完成。
- 输入法切换时 fcitx5 通过 `InputPanel::overlayMessage` 下发当前输入法信息。
  keylume 查询当前输入法 `InputMethodEntry::icon()`，用 `fcitx::IconTheme`
  解析成 PNG 后只绘制图标。图标浮层不绘制主题背景或 `bocchi` 装饰，surface
  只保留图标和四周少量透明边距；没有可用图标时回退绘制原始文字。
- 候选方向的优先级与 classicui 一致：`CandidateList::layoutHint()` 为
  `Vertical` / `Horizontal` 时覆盖 `Orientation`，`NotSet` 时才用配置值。
  `buildView()` 把 hint 复制到 `PanelView::layoutHint`，布局函数据此解析；
  青简的 `layout` 配置由其 fcitx5 引擎转换成该 hint，因此无需读取青简的
  `~/.config/qingjian/config.toml`。
- 横排候选窗最大宽度为 `xdg-output` 报告的输出逻辑宽度减 8px；多输出时
  取最窄输出，拿不到 `xdg-output` 时回退 900px。`bocchi` 横排固定单行；
  超出上限的候选会被裁剪到候选栏圆角以内，不会画到候选窗外面。
- `macos`/`wechat` 使用纯色不透明背景与 1px 描边；`bocchi` 使用不透明
  渐变与双层描边。所有主题都不做背景模糊。

### 2.5 输入与交互

- 候选窗是普通 `wl_surface`，接收 `wl_pointer` enter/motion/button/axis。
- 左键命中候选矩形 → 遍历 `CandidateList`（跳过 placeholder）→
  `CandidateWord::select(ic)`。
- 滚轮：累计 `wl_fixed` 值，±10 触发一次 `PageableCandidateList::next/prev`；
  `WheelForPaging=false` 时忽略滚轮事件。
- 键盘导航仍由应用 → fcitx5 处理，面板不抓键盘。

### 2.6 外观

- `Theme=auto`：GDBus 同步调用
  `org.freedesktop.portal.Settings.Read("org.freedesktop.appearance",
  "color-scheme")`；0/1 视为深色，2 为浅色；失败回退深色。
- 启动/`reloadConfig` 时读取一次；同时 `PortalThemeWatcher` 通过
  `fcitx::dbus::Bus` 订阅 `SettingChanged`，系统切换深浅色时立即重建调色板并
  重绘，无需重启。portal 返回的嵌套 variant 会循环解包。
- `AccentColor` 可覆盖三种主题的强调色；`bocchi` 下会同时替换选中项渐变。
- `buildTheme()` 根据 `Style`（主题）与 `Theme`（外观）选择调色板：
  macOS 深色使用 `#1C1C1E` 基底、浅色使用 `#F5F5F7` 基底，强调色
  `#0A84FF`；微信输入法风格深色使用 `#1F1F21` 基底、浅色使用纯白基底，
  强调色 `#07C160`；`bocchi` 固定浅色，使用奶油渐变、粉色外层和
  玫瑰色 `#EF85A2` 强调色。

### 2.7 系统托盘

- 不自行实现 StatusNotifierItem，复用 fcitx5 的 `notificationitem`，菜单、
  点击切换、滚轮切换输入法的行为与 classicui 一致。
- 延续 classicui 的约定：`resume()` 调用 `INotificationItem::enable()`，
  `suspend()` 与析构调用 `disable()`。
- 不能在 addon 构造函数中调用 `addonManager().addon(name, true)` 加载尚未
  加载的 addon；AddonManager 会抛出 “loadAddons is not reentrant”。初始
  addon 加载完成后的 `resume()` 是安全时机。
- 托盘图标使用输入法元数据里的 `Icon=`（qingjian）；文字标签图标依赖
  classicui 的 `labelIcon()`，keylume 模式下不可用，因此托盘显示图标而不是
  “青”字。

### 2.8 设置窗口与热重载

- `src/settings.cpp` 编译为独立的 `keylume-settings`，使用 GTK4 + libadwaita，
  链接 `src/config.cpp`；addon 本身不链接 GTK。
- 窗口使用 `AdwNavigationSplitView` + `AdwSidebar`（libadwaita ≥ 1.9）
  的侧边栏布局，每个分区对应一个 `AdwPreferencesPage`；`AdwBreakpoint`
  在窗口宽度低于 640sp 时折叠为导航页，并把侧边栏切换为 page 模式。
- 「通用」页提供 `Enabled` 总开关。保存后 addon 通过 inotify 重载配置；
  开关状态变化时调用 `UserInterfaceManager::updateAvailability()`，
  停用时自动回退到 classicui，重新启用时切回 keylume。
- 设置项覆盖 `Config` 的全部字段：启用开关、主题、排布、外观、字体、强调色、
  圆角、状态指示器开关/位置/尺寸/边距、滚轮翻页。强调色关闭时写入空值，由
  主题与外观决定。
- `saveConfig()` 逐行解析现有文件，只替换已知键（大小写不敏感，兼容
  `Layout` 别名），保留注释、未知键和其余格式；缺失键追加到文件末尾。写入
  同目录临时文件后 `rename()`，并尽量保留原文件权限，避免 addon 读到半截
  配置。
- addon 构造时在配置目录上建立 inotify watch（`IN_CLOSE_WRITE |
  IN_MOVED_TO | IN_CREATE | IN_DELETE | IN_MOVED_FROM`），通过
  `EventLoopInterface::addIOEvent()` 注册到 fcitx5 事件循环。只处理文件名为
  `keylume.conf` 的事件；命中后调用 `reloadConfig()` 重建调色板并刷新状态
  指示器与当前候选面板。
- 不使用 `fcitx5-remote -r`：全局 reload 会重新加载 UI addon，且此前在焦点
  切换期间触发过 fcitx5 断言崩溃。inotify 只影响 keylume 自身配置。

## 3. 关键内部依赖与风险

### 3.1 `waylandim` 内部接口

`getInputMethodV2` 由 fcitx5 的 `waylandim_public.h` 声明，**未安装**到
`/usr/include`。本项目复制了该头文件和 `zwp_input_method_v2.h`（fcitx5 的
wayland 生成代码头文件），以便：

- 通过 `AddonInstance::call<IWaylandIMModule::getInputMethodV2>` 调用；
- 通过复制头文件中的 `operator zwp_input_method_v2*()` 取得裸指针。

这依赖 `fcitx::wayland::ZwpInputMethodV2` 的**类布局**与 fcitx5 一致。
当前锁定 fcitx5 5.1.24；升级 fcitx5 时必须重新核对
`src/frontend/waylandim/waylandim_public.h` 与
`src/lib/fcitx-wayland/input-method-v2/zwp_input_method_v2.h`，并重新编译。

长期方案：向 fcitx5 提交 PR，在公开头文件中提供一个只返回
`zwp_input_method_v2*` 的 UI 接口。

### 3.2 合成器行为

`zwp_input_popup_surface_v2` 的放置、边界翻转与裁剪由 compositor 决定。
在 niri 26.04 上已确认 popup surface 能创建并成功提交 buffer；以下行为仍需
在真实输入时手动确认：

- 弹出位置是否跟随光标；
- 靠近屏幕底部时是否翻转；
- pointer 事件是否可达 popup surface；
- 面板尺寸变化时的重定位行为。

若 pointer 不可达，退路是只保留键盘选词，并把状态指示器作为唯一的鼠标交互面。

### 3.3 XWayland / XIM

这类输入上下文没有 `zwp_input_method_v2`，MVP 直接隐藏候选窗。M2 需要
xcb override-redirect 窗口后端，并把颜色/字体复用。

### 3.4 崩溃隔离

addon 跑在 fcitx5 进程内，任何崩溃会带走整个输入法。代码中所有 Wayland
对象创建都判空，buffer 获取失败时跳帧，不抛异常。新增功能需保持这一约束。

## 4. 数据流

```
按键
 → fcitx5 engine 更新 InputPanel
 → UserInterfaceManager::update(InputPanel, ic)
 → KeylumeUI::update
 → buildView(ic)：preedit / aux / candidates（outputFilter 后）
 → WaylandBackend::showPanel
 → Cairo 绘制到 shm buffer → wl_surface_commit
```

状态指示器：

```
focus / IM 切换
 → update(StatusArea) 或 FocusGroupFocusChanged
 → statusInfo()：StatusArea actions 的 shortText，回退到
   InputMethodEntry::label()
 → WaylandBackend::setStatus → 重绘 layer surface
```

## 5. 构建与调试

- `scripts/build-dev.sh`：直接调用 g++，无需 CMake；同时构建 addon 与
  `build/keylume-settings`（GTK4/libadwaita）。
- `CMakeLists.txt`：addon 安装到 `lib/fcitx5` + `share/fcitx5/addon`；设置
  程序安装到 `bin`，并安装 desktop 入口与 hicolor 图标。
- 托盘接口来自 `Fcitx5ModuleNotificationItem`：dev 脚本加入对应
  `-I`，CMake 链接 `Fcitx5::Module::NotificationItem`。
- 本地测试：`scripts/stage-dev.sh` +
  `FCITX_ADDON_DIRS` / `FCITX_DATA_DIRS`。
- 日志：`FCITX_INFO/ERROR`，`fcitx5 -D` 前台输出。
- 构建时从系统 `wayland-protocols` 额外生成 `xdg-shell`、`viewporter`、
  `fractional-scale-v1` 和 `xdg-output`。候选窗宽度上限来自
  `zxdg_output_v1.logical_size`。layer-shell 的 `get_popup` 在 `wl_interface` 中引用
  `xdg_popup_interface`；即使不调用该请求，不提供该符号也会导致 `dlopen`
  失败。
- 为 Wayland 代理注册的 listener 必须填满当前绑定版本可能收到的所有事件。
  已为 `wl_seat.name` 和 `wl_pointer` 的 `frame` / `axis_*` / `warp` 补空
  回调；否则 libwayland 遇到 NULL 回调会直接 `abort()`。

## 6. 里程碑

| 阶段 | 内容 | 状态 |
|---|---|---|
| M0 | 接口调研、编译通过、addon 可被 dlopen | 完成 |
| M1 | 候选窗 + 状态指示器 + 系统托盘 + 点击/滚轮 + auto 外观 + 圆角候选栏 | 运行验证通过（niri 26.04）；候选窗鼠标交互待手动确认 |
| M2 | 多输出精细定位、aux 排版、实时外观、X11 后端 | 计划 |
| M3 | 设置界面（基础版完成）、Noctalia/Quickshell 集成、AUR 打包 | 进行中 |

## 7. 参考源码（fcitx5 5.1.24）

- `src/lib/fcitx/userinterface.h`
- `src/lib/fcitx/userinterfacemanager.cpp`
- `src/modules/wayland/waylandmodule.cpp`（连接回调与事件循环）
- `src/frontend/waylandim/waylandim.cpp`（`getInputMethodV2`）
- `src/ui/classic/waylandui.cpp`、`waylandinputwindow.cpp`（popup surface 用法）
- `src/ui/classic/waylandwindow.cpp`（buffer / 缩放 / pointer 参考）
- `src/ui/classic/inputwindow.cpp`（候选布局与交互参考）
