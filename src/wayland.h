/*
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * Wayland 后端：在 fcitx5 已有的 wl_display 上创建
 *  - 候选窗：zwp_input_popup_surface_v2（由 compositor 定位）
 *  - 状态指示器：zwlr_layer_shell_v1（固定锚点）
 * 事件由 fcitx5 的 wayland 模块事件循环派发，本模块不自行 dispatch。
 */
#ifndef KEYLUME_WAYLAND_H
#define KEYLUME_WAYLAND_H

#include <functional>
#include <memory>
#include <string>

#include "panelview.h"

struct wl_display;
struct zwp_input_method_v2;

namespace keylume {

class WaylandBackend {
public:
    // 实现细节；公开仅为了让翻译单元内的 Wayland 回调访问。
    struct Impl;

    struct Callbacks {
        // 候选词被点击（参数为显示序号，跳过 placeholder 后的顺序）。
        std::function<void(int)> candidateClicked;
        // 滚轮翻页，up=true 表示向上。
        std::function<void(bool up)> wheel;
        // 状态指示器被点击。
        std::function<void()> statusClicked;
        // Wayland globals 就绪，可以开始显示面板。
        std::function<void()> onReady;
    };

    WaylandBackend();
    ~WaylandBackend();

    // display 由 fcitx5 的 wayland 模块持有，本类不负责断开。
    bool attach(wl_display *display, Callbacks callbacks);
    void detach();
    bool ready() const;

    void setTheme(const Theme &theme);
    void setWheelPaging(bool enabled);

    void showPanel(const PanelView &view, double scaleFactor,
                   zwp_input_method_v2 *im, const void *icKey);
    void hidePanel();

    void setStatus(const std::string &text, bool active);
    void setStatusVisible(bool visible);

private:
    std::unique_ptr<Impl> d_;
};

} // namespace keylume

#endif // KEYLUME_WAYLAND_H
