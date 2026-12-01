/*
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef KEYLUME_THEME_H
#define KEYLUME_THEME_H

#include <functional>
#include <memory>
#include <optional>

#include "config.h"
#include "panelview.h"

namespace fcitx {
class EventLoop;
}

namespace keylume {

Theme buildTheme(const Config &config,
                 std::optional<bool> darkOverride = std::nullopt);

// 监听 org.freedesktop.portal.Settings 的 color-scheme 变化。
// 必须通过 fcitx 自己的 D-Bus 事件循环派发，避免额外的 GLib 主循环线程。
class PortalThemeWatcher {
public:
    PortalThemeWatcher(fcitx::EventLoop *eventLoop,
                       std::function<void(bool dark)> onColorSchemeChanged);
    ~PortalThemeWatcher();

    PortalThemeWatcher(const PortalThemeWatcher &) = delete;
    PortalThemeWatcher &operator=(const PortalThemeWatcher &) = delete;

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

// 通过 org.freedesktop.portal.Settings 读取系统深浅色偏好。
// 失败时按深色处理。
bool systemPrefersDark();

} // namespace keylume

#endif // KEYLUME_THEME_H
