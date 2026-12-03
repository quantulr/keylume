/*
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "theme.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <string>
#include <utility>

#include <fcitx-utils/dbus/bus.h>
#include <fcitx-utils/dbus/matchrule.h>
#include <fcitx-utils/dbus/message.h>
#include <fcitx-utils/dbus/variant.h>
#include <fcitx-utils/log.h>
#include <gio/gio.h>

namespace keylume {

namespace {

Rgba hexToRgba(const std::string &value, const Rgba &fallback) {
    if (value.size() < 7 || value[0] != '#') {
        return fallback;
    }
    auto hex = [&](size_t pos) -> int {
        int result = 0;
        for (size_t i = pos; i < pos + 2; ++i) {
            char c = value[i];
            result <<= 4;
            if (c >= '0' && c <= '9') {
                result += c - '0';
            } else if (c >= 'a' && c <= 'f') {
                result += c - 'a' + 10;
            } else if (c >= 'A' && c <= 'F') {
                result += c - 'A' + 10;
            } else {
                return -1;
            }
        }
        return result;
    };
    int r = hex(1);
    int g = hex(3);
    int b = hex(5);
    if (r < 0 || g < 0 || b < 0) {
        return fallback;
    }
    Rgba out{r / 255.0, g / 255.0, b / 255.0, fallback.a};
    if (value.size() >= 9) {
        int a = hex(7);
        if (a >= 0) {
            out.a = a / 255.0;
        }
    }
    return out;
}

int positionFromString(const std::string &value) {
    if (value == "top-left") {
        return 0;
    }
    if (value == "top-right") {
        return 1;
    }
    if (value == "bottom-left") {
        return 2;
    }
    return 3;
}

} // namespace

bool systemPrefersDark() {
    GError *error = nullptr;
    GDBusConnection *connection =
        g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
    if (!connection) {
        if (error) {
            g_error_free(error);
        }
        return true;
    }

    GVariant *reply = g_dbus_connection_call_sync(
        connection, "org.freedesktop.portal.Desktop",
        "/org/freedesktop/portal/desktop", "org.freedesktop.portal.Settings",
        "Read", g_variant_new("(ss)", "org.freedesktop.appearance",
                              "color-scheme"),
        G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 500, nullptr, &error);

    bool dark = true;
    if (reply) {
        GVariant *variant = g_variant_get_child_value(reply, 0);
        GVariant *inner = g_variant_get_variant(variant);
        // xdg-desktop-portal 的 Read 返回 (v)，有些实现会再包一层 v。
        int depth = 0;
        while (g_variant_is_of_type(inner, G_VARIANT_TYPE_VARIANT) &&
               depth < 4) {
            GVariant *next = g_variant_get_variant(inner);
            g_variant_unref(inner);
            inner = next;
            ++depth;
        }
        if (g_variant_is_of_type(inner, G_VARIANT_TYPE_UINT32)) {
            // 0 = no preference, 1 = prefer dark, 2 = prefer light
            dark = g_variant_get_uint32(inner) != 2;
        }
        g_variant_unref(inner);
        g_variant_unref(variant);
        g_variant_unref(reply);
    }
    if (error) {
        g_error_free(error);
    }
    g_object_unref(connection);
    return dark;
}

Theme buildTheme(const Config &config, std::optional<bool> darkOverride) {
    Theme theme;

    theme.skin = config.style == "wechat"   ? Skin::WeChat
                 : config.style == "bocchi" ? Skin::Bocchi
                                            : Skin::MacOS;

    bool dark = true;
    if (config.theme == "dark") {
        dark = true;
    } else if (config.theme == "light") {
        dark = false;
    } else {
        dark = darkOverride.value_or(systemPrefersDark());
    }
    // 波奇酱主题只有浅色一套配色。
    if (theme.skin == Skin::Bocchi) {
        dark = false;
    }
    theme.dark = dark;
    theme.verticalCandidates = config.orientation == "vertical";

    // macOS/微信使用纯色不透明背景与 1px 描边；波奇酱使用奶油渐变、
    // 粉色外层与双层描边。
    if (theme.skin == Skin::Bocchi) {
        // 这些字段的默认 alpha 为 0，表示「未启用渐变/边框」；显式用
        // 不透明 fallback 解析颜色，否则实际绘制时会变成全透明。
        const Rgba opaque{0, 0, 0, 1};
        theme.bg = hexToRgba("#fffbf5", theme.bg);
        theme.bgEnd = hexToRgba("#fff0e8", theme.bg);
        theme.fg = hexToRgba("#302632", theme.fg);
        theme.sub = hexToRgba("#8c6d7a", theme.sub);
        theme.accent = hexToRgba("#ef85a2", theme.accent);
        theme.highlightStart = hexToRgba("#fbc5d1", opaque);
        theme.highlightEnd = hexToRgba("#f8b8c9", opaque);
        theme.selectedFg = theme.fg;
        theme.selectedSub = theme.sub;
        theme.border = hexToRgba("#d98d9e", theme.border);
        theme.outerBg = hexToRgba("#f5b8c5", opaque);
        theme.outerBorder = hexToRgba("#754d56", opaque);
        theme.innerBorder = hexToRgba("#ffe2e3", opaque);
    } else if (theme.skin == Skin::WeChat) {
        // 微信输入法：白/灰/绿配色，选中项使用微信绿胶囊。
        theme.selectedFg = Rgba{1.0, 1.0, 1.0, 1.0};
        theme.selectedSub = Rgba{1.0, 1.0, 1.0, 0.86};
        if (dark) {
            theme.bg = Rgba{0.122, 0.122, 0.129, 1.0};
            theme.fg = Rgba{0.929, 0.929, 0.937, 1.0};
            theme.sub = Rgba{0.561, 0.561, 0.580, 1.0};
            theme.accent = Rgba{0.027, 0.757, 0.376, 1.0};
            theme.border = Rgba{0.231, 0.231, 0.243, 1.0};
        } else {
            theme.bg = Rgba{1.0, 1.0, 1.0, 1.0};
            theme.fg = Rgba{0.102, 0.102, 0.102, 1.0};
            theme.sub = Rgba{0.557, 0.557, 0.557, 1.0};
            theme.accent = Rgba{0.027, 0.757, 0.376, 1.0};
            theme.border = Rgba{0.898, 0.898, 0.898, 1.0};
        }
    } else if (dark) {
        theme.selectedFg = Rgba{1.0, 1.0, 1.0, 1.0};
        theme.selectedSub = Rgba{1.0, 1.0, 1.0, 0.86};
        theme.bg = Rgba{0.110, 0.110, 0.118, 1.0};
        theme.fg = Rgba{0.961, 0.961, 0.969, 1.0};
        theme.sub = Rgba{0.596, 0.596, 0.616, 1.0};
        theme.accent = Rgba{0.039, 0.518, 1.000, 1.0};
        theme.border = Rgba{0.235, 0.235, 0.255, 1.0};
    } else {
        theme.selectedFg = Rgba{1.0, 1.0, 1.0, 1.0};
        theme.selectedSub = Rgba{1.0, 1.0, 1.0, 0.86};
        theme.bg = Rgba{0.961, 0.961, 0.969, 1.0};
        theme.fg = Rgba{0.114, 0.114, 0.122, 1.0};
        theme.sub = Rgba{0.431, 0.431, 0.451, 1.0};
        theme.accent = Rgba{0.039, 0.518, 1.000, 1.0};
        theme.border = Rgba{0.865, 0.865, 0.871, 1.0};
    }

    if (!config.accentColor.empty()) {
        theme.accent = hexToRgba(config.accentColor, theme.accent);
        if (theme.skin == Skin::Bocchi) {
            theme.highlightStart = theme.accent;
            theme.highlightEnd = theme.accent;
        }
    }

    theme.font = config.font;
    theme.statusFont = config.statusFont;
    theme.cornerRadius = config.cornerRadius;
    theme.statusWidth = config.statusWidth;
    theme.statusHeight = config.statusHeight;
    theme.statusMargin = config.statusMargin;
    theme.statusPosition = positionFromString(config.statusPosition);
    return theme;
}

namespace {

void ensurePortalVariantTypes() {
    static const bool registered = [] {
        fcitx::dbus::registerVariantType<uint32_t>();
        fcitx::dbus::registerVariantType<fcitx::dbus::Variant>();
        return true;
    }();
    (void)registered;
}

bool parseColorSchemeSignal(fcitx::dbus::Message &message, bool *dark) {
    std::string nameSpace;
    std::string key;
    fcitx::dbus::Variant value;
    try {
        message >> nameSpace >> key >> value;
    } catch (const std::exception &e) {
        FCITX_WARN() << "keylume: cannot parse portal signal: " << e.what();
        return false;
    }
    if (!message) {
        return false;
    }

    int depth = 0;
    while (value.signature() == "v" && depth < 4) {
        value = value.dataAs<fcitx::dbus::Variant>();
        ++depth;
    }
    if (nameSpace != "org.freedesktop.appearance" ||
        key != "color-scheme" || value.signature() != "u") {
        return false;
    }
    uint32_t scheme = value.dataAs<uint32_t>();
    if (scheme > 2) {
        return false;
    }
    *dark = scheme != 2;
    return true;
}

} // namespace

struct PortalThemeWatcher::Impl {
    Impl(fcitx::EventLoop *eventLoop, std::function<void(bool)> callback)
        : callback_(std::move(callback)) {
        ensurePortalVariantTypes();
        try {
            bus_ = std::make_unique<fcitx::dbus::Bus>(
                fcitx::dbus::BusType::Session);
            if (!bus_->isOpen()) {
                FCITX_WARN()
                    << "keylume: session bus is not available, system "
                       "light/dark changes will not be followed";
                bus_.reset();
                return;
            }
            bus_->attachEventLoop(eventLoop);

            fcitx::dbus::MatchRule rule(
                fcitx::dbus::MessageType::Signal, "", "", "",
                "org.freedesktop.portal.Settings", "SettingChanged");
            slot_ = bus_->addMatch(
                rule, [this](fcitx::dbus::Message &message) {
                    bool dark = true;
                    if (!parseColorSchemeSignal(message, &dark)) {
                        return true;
                    }
                    FCITX_INFO() << "keylume: system color scheme is now "
                                 << (dark ? "dark" : "light");
                    if (callback_) {
                        callback_(dark);
                    }
                    return true;
                });
            if (!slot_) {
                FCITX_WARN()
                    << "keylume: cannot subscribe to portal color-scheme";
                bus_->detachEventLoop();
                bus_.reset();
            }
        } catch (const std::exception &e) {
            FCITX_WARN() << "keylume: portal theme watcher failed: "
                         << e.what();
            slot_.reset();
            if (bus_) {
                bus_->detachEventLoop();
                bus_.reset();
            }
        }
    }

    ~Impl() {
        slot_.reset();
        if (bus_) {
            bus_->detachEventLoop();
        }
        bus_.reset();
    }

    std::unique_ptr<fcitx::dbus::Bus> bus_;
    std::unique_ptr<fcitx::dbus::Slot> slot_;
    std::function<void(bool)> callback_;
};

PortalThemeWatcher::PortalThemeWatcher(
    fcitx::EventLoop *eventLoop,
    std::function<void(bool dark)> onColorSchemeChanged)
    : d_(std::make_unique<Impl>(eventLoop, std::move(onColorSchemeChanged))) {}

PortalThemeWatcher::~PortalThemeWatcher() = default;

} // namespace keylume
