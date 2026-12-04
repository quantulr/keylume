/*
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE 1
#include "wayland.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fcntl.h>
#include <memory>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>
#include <wayland-client.h>

#include "fcitx-utils/log.h"

#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "wayland-input-method-unstable-v2-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"

#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001U
#endif

#ifndef BTN_LEFT
#define BTN_LEFT 0x110
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace keylume {

namespace {

constexpr int kStatusBufferScale = 2;
// 拿不到输出逻辑尺寸时的候选窗宽度上限。
constexpr int kMaxPanelWidth = 900;
// 横排候选窗与屏幕边缘之间保留的逻辑像素。
constexpr int kScreenEdgeMargin = 8;

#ifndef KEYLUME_THEME_DIR
#define KEYLUME_THEME_DIR "/usr/share/keylume/themes"
#endif

struct PanelMetrics {
    int barPad;
    int itemPad;
    int itemGap;
    int labelGap;
    int commentGap;
    int barMinHeight;
    int barExtraHeight;
    int pillInset;
    int rowGap;
    int overlayPadX;
    int overlayPadY;
    double labelScale;
    double commentScale;
};

constexpr PanelMetrics kMacMetrics{
    .barPad = 6,
    .itemPad = 8,
    .itemGap = 6,
    .labelGap = 5,
    .commentGap = 6,
    .barMinHeight = 36,
    .barExtraHeight = 14,
    .pillInset = 6,
    .rowGap = 6,
    .overlayPadX = 12,
    .overlayPadY = 8,
    .labelScale = 0.76,
    .commentScale = 0.82,
};

constexpr PanelMetrics kWeChatMetrics{
    .barPad = 6,
    .itemPad = 8,
    .itemGap = 10,
    .labelGap = 4,
    .commentGap = 6,
    .barMinHeight = 36,
    .barExtraHeight = 14,
    .pillInset = 4,
    .rowGap = 6,
    .overlayPadX = 12,
    .overlayPadY = 8,
    .labelScale = 0.86,
    .commentScale = 0.82,
};

constexpr PanelMetrics kBocchiMetrics{
    .barPad = 18,
    .itemPad = 10,
    .itemGap = 8,
    .labelGap = 7,
    .commentGap = 2,
    .barMinHeight = 54,
    .barExtraHeight = 18,
    .pillInset = 4,
    .rowGap = 8,
    .overlayPadX = 18,
    .overlayPadY = 10,
    .labelScale = 0.82,
    .commentScale = 0.72,
};

// 竖排候选使用原主题更紧凑的行距。
constexpr int kBocchiVerticalItemGap = 2;
constexpr int kBocchiVerticalItemPadY = 5;

const PanelMetrics &panelMetrics(Skin skin) {
    switch (skin) {
    case Skin::WeChat:
        return kWeChatMetrics;
    case Skin::Bocchi:
        return kBocchiMetrics;
    case Skin::MacOS:
        break;
    }
    return kMacMetrics;
}

int overlayIconSize(const PanelMetrics &metrics) {
    return std::clamp(metrics.barMinHeight - metrics.overlayPadY * 2, 20, 32);
}

// 只有输入法图标、没有候选或文字时，浮层不套用主题皮肤。
constexpr int kOverlayIconMargin = 4;

bool isBareOverlayIcon(const PanelView &view) {
    return !view.overlayIcon.empty() && view.overlay.empty() &&
           view.candidates.empty();
}

struct TextSize {
    int w = 0;
    int h = 0;
};

void setColor(cairo_t *cr, const Rgba &c) {
    cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
}

void roundedRect(cairo_t *cr, double x, double y, double w, double h,
                 double radius) {
    radius = std::max(0.0, std::min({radius, w / 2.0, h / 2.0}));
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - radius, y + radius, radius, -M_PI / 2.0, 0);
    cairo_arc(cr, x + w - radius, y + h - radius, radius, 0, M_PI / 2.0);
    cairo_arc(cr, x + radius, y + h - radius, radius, M_PI / 2.0, M_PI);
    cairo_arc(cr, x + radius, y + radius, radius, M_PI, 3.0 * M_PI / 2.0);
    cairo_close_path(cr);
}

PangoFontDescription *makeFont(const std::string &name) {
    auto *desc = pango_font_description_from_string(name.c_str());
    if (!desc) {
        desc = pango_font_description_from_string("Sans 10");
    }
    return desc;
}

PangoFontDescription *makeScaledFont(const std::string &name, double factor) {
    auto *desc = makeFont(name);
    const int size = pango_font_description_get_size(desc);
    if (size > 0) {
        pango_font_description_set_size(
            desc, std::max(1, static_cast<int>(std::lround(size * factor))));
    }
    return desc;
}

TextSize measureText(cairo_t *cr, PangoFontDescription *desc,
                     const std::string &text) {
    if (text.empty()) {
        return {};
    }
    PangoLayout *layout = pango_cairo_create_layout(cr);
    pango_layout_set_font_description(layout, desc);
    pango_layout_set_text(layout, text.c_str(), -1);
    pango_layout_set_single_paragraph_mode(layout, true);
    PangoRectangle ink{};
    PangoRectangle logical{};
    pango_layout_get_pixel_extents(layout, &ink, &logical);
    TextSize size{logical.width, logical.height};
    g_object_unref(layout);
    return size;
}

TextSize measureText(cairo_t *cr, const std::string &font,
                     const std::string &text) {
    auto *desc = makeFont(font);
    auto size = measureText(cr, desc, text);
    pango_font_description_free(desc);
    return size;
}

void drawText(cairo_t *cr, PangoFontDescription *desc,
              const std::string &text, double x, double y, const Rgba &color,
              int maxWidth = -1, bool ellipsize = false) {
    if (text.empty()) {
        return;
    }
    PangoLayout *layout = pango_cairo_create_layout(cr);
    pango_layout_set_font_description(layout, desc);
    pango_layout_set_text(layout, text.c_str(), -1);
    pango_layout_set_single_paragraph_mode(layout, true);
    if (maxWidth > 0) {
        pango_layout_set_width(layout, maxWidth * PANGO_SCALE);
        pango_layout_set_ellipsize(
            layout, ellipsize ? PANGO_ELLIPSIZE_END : PANGO_ELLIPSIZE_NONE);
    }
    cairo_set_source_rgba(cr, color.r, color.g, color.b, color.a);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, layout);
    g_object_unref(layout);
}

void drawText(cairo_t *cr, const std::string &font, const std::string &text,
              double x, double y, const Rgba &color, int maxWidth = -1,
              bool ellipsize = false) {
    auto *desc = makeFont(font);
    drawText(cr, desc, text, x, y, color, maxWidth, ellipsize);
    pango_font_description_free(desc);
}

// 以中心点为基准等比绘制图标。图标缺失或解码失败时返回 false，调用方
// 回退到文字 overlay。
bool drawImageIcon(cairo_t *cr, const std::string &path, double centerX,
                   double centerY, double maxSize) {
    if (path.empty() || maxSize <= 0) {
        return false;
    }
    cairo_surface_t *icon = cairo_image_surface_create_from_png(path.c_str());
    if (!icon) {
        return false;
    }
    if (cairo_surface_status(icon) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(icon);
        return false;
    }
    const int width = cairo_image_surface_get_width(icon);
    const int height = cairo_image_surface_get_height(icon);
    if (width <= 0 || height <= 0) {
        cairo_surface_destroy(icon);
        return false;
    }
    const double scale =
        std::min(maxSize / width, maxSize / height);
    const double drawWidth = width * scale;
    const double drawHeight = height * scale;

    cairo_save(cr);
    cairo_translate(cr, centerX - drawWidth / 2.0,
                    centerY - drawHeight / 2.0);
    cairo_scale(cr, scale, scale);
    cairo_set_source_surface(cr, icon, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
    cairo_paint(cr);
    cairo_restore(cr);
    cairo_surface_destroy(icon);
    return true;
}

struct PanelLayout {
    int width = 0;
    int height = 0;
    int candY = -1;
    int candH = 0;
    int overlayY = -1;
    int overlayH = 0;
    std::vector<int> candX;
    std::vector<RectI> candRects;
    // 候选栏与 overlay 的宽度。
    int candBarWidth = 0;
    int overlayWidth = 0;
    // 主题窗口在 surface 内的位置；波奇酱主题周围需要留出装饰空间。
    int panelX = 0;
    int panelY = 0;
    int panelW = 0;
    int panelH = 0;
};

PanelLayout computeBocchiPanelLayout(cairo_t *cr, const PanelView &view,
                                     const Theme &theme, int maxSurfaceWidth);
void paintBocchiPanel(cairo_t *cr, const PanelView &view, const Theme &theme,
                      const PanelLayout &layout);

// 与 classicui 相同的优先级：引擎的 layoutHint 覆盖配置默认值。
bool resolveVerticalCandidates(const PanelView &view, const Theme &theme) {
    switch (view.layoutHint) {
    case LayoutHint::Vertical:
        return true;
    case LayoutHint::Horizontal:
        return false;
    case LayoutHint::NotSet:
        break;
    }
    return theme.verticalCandidates;
}

PanelLayout computePanelLayout(cairo_t *cr, const PanelView &view,
                               const Theme &theme,
                               int maxSurfaceWidth = kMaxPanelWidth) {
    const int widthCap = std::max(1, maxSurfaceWidth);
    if (isBareOverlayIcon(view)) {
        const int iconSize = overlayIconSize(panelMetrics(theme.skin));
        PanelLayout layout;
        layout.width = iconSize + kOverlayIconMargin * 2;
        layout.height = iconSize + kOverlayIconMargin * 2;
        layout.overlayY = kOverlayIconMargin;
        layout.overlayH = iconSize;
        layout.overlayWidth = iconSize;
        layout.panelX = kOverlayIconMargin;
        layout.panelY = kOverlayIconMargin;
        layout.panelW = iconSize;
        layout.panelH = iconSize;
        return layout;
    }
    if (theme.skin == Skin::Bocchi) {
        return computeBocchiPanelLayout(cr, view, theme, widthCap);
    }
    const auto &m = panelMetrics(theme.skin);
    PanelLayout layout;
    PangoFontDescription *labelDesc =
        makeScaledFont(theme.font, m.labelScale);
    PangoFontDescription *commentDesc =
        makeScaledFont(theme.font, m.commentScale);
    const bool verticalCandidates = resolveVerticalCandidates(view, theme);
    int contentWidth = 0;
    int y = 0;

    if (!view.overlay.empty() || !view.overlayIcon.empty()) {
        int overlayContentWidth = 0;
        int overlayContentHeight = 0;
        if (!view.overlayIcon.empty()) {
            overlayContentWidth = overlayIconSize(m);
            overlayContentHeight = overlayContentWidth;
        } else {
            auto overlay = measureText(cr, theme.font, view.overlay);
            overlayContentWidth = overlay.w;
            overlayContentHeight = overlay.h;
        }
        layout.overlayY = 0;
        layout.overlayH = std::max(m.barMinHeight,
                                   overlayContentHeight + m.overlayPadY * 2);
        layout.overlayWidth = std::min(
            widthCap, overlayContentWidth + m.overlayPadX * 2);
        contentWidth = std::max(contentWidth, layout.overlayWidth);
        y = layout.overlayH + m.rowGap;
    }

    if (!view.candidates.empty()) {
        if (verticalCandidates) {
            int textHeight = 0;
            int maxItemWidth = 0;
            for (const auto &candidate : view.candidates) {
                auto label = measureText(cr, labelDesc, candidate.label);
                auto text = measureText(cr, theme.font, candidate.text);
                auto comment =
                    measureText(cr, commentDesc, candidate.comment);
                int itemWidth = label.w +
                                (candidate.label.empty() ? 0 : m.labelGap) +
                                text.w +
                                (candidate.comment.empty()
                                     ? 0
                                     : m.commentGap + comment.w);
                textHeight = std::max(
                    {textHeight, label.h, text.h, comment.h});
                maxItemWidth = std::max(maxItemWidth, itemWidth);
            }

            int rowHeight = std::max(m.barMinHeight - m.pillInset * 2,
                                     textHeight + m.barExtraHeight -
                                         m.pillInset * 2);
            int barWidth =
                maxItemWidth + m.itemPad * 2 + m.barPad * 2;
            int rowY = y + m.barPad;
            for (size_t i = 0; i < view.candidates.size(); ++i) {
                layout.candX.push_back(m.barPad + m.itemPad);
                layout.candRects.push_back(
                    RectI{m.barPad, rowY, barWidth - m.barPad * 2,
                          rowHeight});
                rowY += rowHeight + m.itemGap;
            }

            int barHeight = rowY - m.itemGap - y + m.barPad;

            layout.candY = y;
            layout.candH = barHeight;
            layout.candBarWidth = barWidth;
            contentWidth = std::max(contentWidth, barWidth);
        } else {
            int textHeight = 0;
            int x = m.barPad;
            for (const auto &candidate : view.candidates) {
                auto label = measureText(cr, labelDesc, candidate.label);
                auto text = measureText(cr, theme.font, candidate.text);
                auto comment =
                    measureText(cr, commentDesc, candidate.comment);
                int itemWidth = label.w +
                                (candidate.label.empty() ? 0 : m.labelGap) +
                                text.w +
                                (candidate.comment.empty()
                                     ? 0
                                     : m.commentGap + comment.w);
                textHeight = std::max(
                    {textHeight, label.h, text.h, comment.h});
                layout.candX.push_back(x + m.itemPad);
                layout.candRects.push_back(
                    RectI{x, 0, itemWidth + m.itemPad * 2, 0});
                x += itemWidth + m.itemPad * 2 + m.itemGap;
            }

            int barHeight =
                std::max(m.barMinHeight, textHeight + m.barExtraHeight);
            int barWidth = x - m.itemGap + m.barPad;

            for (auto &rect : layout.candRects) {
                rect.y = y + m.pillInset;
                rect.h = barHeight - m.pillInset * 2;
            }

            layout.candY = y;
            layout.candH = barHeight;
            layout.candBarWidth = barWidth;
            contentWidth = std::max(contentWidth, barWidth);
        }
    }

    layout.width = std::min(widthCap, contentWidth);
    if (layout.candY >= 0) {
        layout.height = layout.candY + layout.candH;
        layout.candBarWidth = std::min(layout.candBarWidth, layout.width);
    } else if (layout.overlayY >= 0) {
        layout.height = layout.overlayY + layout.overlayH;
    }
    layout.panelW = layout.width;
    layout.panelH = layout.height;

    pango_font_description_free(commentDesc);
    pango_font_description_free(labelDesc);
    return layout;
}

std::string themeDir() {
    static const std::string dir = [] {
        if (const char *env = std::getenv("KEYLUME_THEME_DIR");
            env && *env) {
            return std::string(env);
        }
        const char *candidates[] = {
            KEYLUME_THEME_DIR,
            "/usr/local/share/keylume/themes",
            "/usr/share/keylume/themes",
            "data/themes",
        };
        std::error_code ec;
        for (const char *candidate : candidates) {
            if (std::filesystem::exists(
                    std::filesystem::path(candidate) / "bocchi" / "images",
                    ec)) {
                return std::string(candidate);
            }
        }
        return std::string(KEYLUME_THEME_DIR);
    }();
    return dir;
}

struct ImageCache {
    ~ImageCache() {
        for (auto &[name, surface] : images) {
            if (surface) {
                cairo_surface_destroy(surface);
            }
        }
    }

    cairo_surface_t *get(const char *name) {
        auto iter = images.find(name);
        if (iter != images.end()) {
            return iter->second;
        }
        const std::string path = themeDir() + "/bocchi/images/" + name + ".png";
        cairo_surface_t *surface =
            cairo_image_surface_create_from_png(path.c_str());
        if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
            cairo_surface_destroy(surface);
            surface = nullptr;
        }
        images.emplace(name, surface);
        return surface;
    }

    std::unordered_map<std::string, cairo_surface_t *> images;
};

ImageCache &imageCache() {
    static ImageCache cache;
    return cache;
}

void drawImage(cairo_t *cr, const char *name, double x, double y, double w,
               double h) {
    if (w <= 0 || h <= 0) {
        return;
    }
    cairo_surface_t *surface = imageCache().get(name);
    if (!surface) {
        return;
    }
    const int iw = cairo_image_surface_get_width(surface);
    const int ih = cairo_image_surface_get_height(surface);
    if (iw <= 0 || ih <= 0) {
        return;
    }
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, w / iw, h / ih);
    cairo_set_source_surface(cr, surface, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);
}

void fillRoundedGradient(cairo_t *cr, double x, double y, double w, double h,
                         double radius, const Rgba &from, const Rgba &to) {
    if (w <= 0 || h <= 0) {
        return;
    }
    roundedRect(cr, x, y, w, h, radius);
    // 与原主题的 135° 渐变方向一致：左上为起点，右下为终点。
    cairo_pattern_t *pattern =
        cairo_pattern_create_linear(x, y, x + w, y + h);
    cairo_pattern_add_color_stop_rgba(pattern, 0, from.r, from.g, from.b,
                                      from.a);
    cairo_pattern_add_color_stop_rgba(pattern, 1, to.r, to.g, to.b, to.a);
    cairo_set_source(cr, pattern);
    cairo_fill(cr);
    cairo_pattern_destroy(pattern);
}

struct PanelInsets {
    int left;
    int top;
    int right;
    int bottom;
};

PanelInsets bocchiInsets(bool vertical) {
    // 横排：音频线四周 + 上方的波奇酱和音箱；竖排：左侧人物。
    return vertical ? PanelInsets{100, 18, 22, 18}
                    : PanelInsets{34, 120, 34, 34};
}

PanelLayout computeBocchiPanelLayout(cairo_t *cr, const PanelView &view,
                                     const Theme &theme, int maxSurfaceWidth) {
    const auto &m = panelMetrics(theme.skin);
    PanelLayout layout;
    PangoFontDescription *labelDesc =
        makeScaledFont(theme.font, m.labelScale);
    PangoFontDescription *commentDesc =
        makeScaledFont(theme.font, m.commentScale);
    const bool vertical = resolveVerticalCandidates(view, theme);
    const PanelInsets insets = bocchiInsets(vertical);
    const int widthCap =
        std::max(1, maxSurfaceWidth - insets.left - insets.right);
    const int itemGap = vertical ? kBocchiVerticalItemGap : m.itemGap;
    const int itemPadY = vertical ? kBocchiVerticalItemPadY : m.itemPad;

    struct ItemMeasure {
        int width = 0;
        int height = 0;
    };
    // 没有候选注释时按单行高度排版，不为不存在的第二行预留空间。
    const bool hasComments =
        std::any_of(view.candidates.begin(), view.candidates.end(),
                    [](const CandidateView &candidate) {
                        return !candidate.comment.empty();
                    });
    std::vector<ItemMeasure> items;
    items.reserve(view.candidates.size());
    int maxItemWidth = 0;
    int maxItemHeight = 0;
    for (const auto &candidate : view.candidates) {
        auto label = measureText(cr, labelDesc, candidate.label);
        auto text = measureText(cr, theme.font, candidate.text);
        auto comment = measureText(cr, commentDesc, candidate.comment);
        int wordHeight = text.h;
        if (!candidate.comment.empty()) {
            wordHeight += m.commentGap + comment.h;
        }
        ItemMeasure item;
        item.width = label.w + (candidate.label.empty() ? 0 : m.labelGap) +
                     std::max(text.w, comment.w) + m.itemPad * 2;
        // 竖排不套用横排的两行最小高度，否则每个候选项之间会出现大片空白。
        item.height =
            std::max({label.h, wordHeight,
                      (hasComments && !vertical) ? m.barMinHeight : 0}) +
            itemPadY * 2;
        maxItemWidth = std::max(maxItemWidth, item.width);
        maxItemHeight = std::max(maxItemHeight, item.height);
        items.push_back(item);
    }

    int overlayHeight = 0;
    int overlayWidth = 0;
    int y = 0;
    if (!view.overlay.empty() || !view.overlayIcon.empty()) {
        int overlayContentWidth = 0;
        int overlayContentHeight = 0;
        if (!view.overlayIcon.empty()) {
            overlayContentWidth = overlayIconSize(m);
            overlayContentHeight = overlayContentWidth;
        } else {
            auto overlay = measureText(cr, theme.font, view.overlay);
            overlayContentWidth = overlay.w;
            overlayContentHeight = overlay.h;
        }
        overlayHeight =
            std::max(m.barMinHeight, overlayContentHeight + m.overlayPadY * 2);
        overlayWidth = overlayContentWidth + m.overlayPadX * 2;
        layout.overlayY = 0;
        layout.overlayH = overlayHeight;
        y = overlayHeight;
    }

    int candHeight = 0;
    int candWidth = 0;
    if (!view.candidates.empty()) {
        if (y > 0) {
            y += m.rowGap;
        }
        if (vertical) {
            candWidth = maxItemWidth + m.barPad * 2;
            candHeight = m.barPad * 2 + items.size() * maxItemHeight +
                         (items.size() - 1) * itemGap;
        } else {
            // 横排固定单行，不做自动换行；超宽部分由屏幕宽度上限裁剪。
            candWidth = m.barPad * 2 +
                        (items.size() - 1) * itemGap;
            for (const auto &item : items) {
                candWidth += item.width;
            }
            candHeight = m.barPad * 2 + maxItemHeight;
        }
        layout.candY = y;
        layout.candH = candHeight;
    }

    const int minContentWidth = vertical ? 180 : 440;
    int contentWidth = std::max({overlayWidth, candWidth, minContentWidth});
    contentWidth = std::min(widthCap, contentWidth);
    int contentHeight = 0;
    if (!view.candidates.empty()) {
        contentHeight = layout.candY + layout.candH;
    } else if (!view.overlay.empty() || !view.overlayIcon.empty()) {
        contentHeight = overlayHeight;
    }
    if (contentWidth <= 0 || contentHeight <= 0) {
        pango_font_description_free(commentDesc);
        pango_font_description_free(labelDesc);
        return layout;
    }

    layout.panelX = insets.left;
    layout.panelY = insets.top;
    layout.panelW = contentWidth;
    layout.panelH = contentHeight;
    layout.width = contentWidth + insets.left + insets.right;
    layout.height = contentHeight + insets.top + insets.bottom;
    layout.candBarWidth = contentWidth;
    layout.overlayWidth = contentWidth;
    if (!view.overlay.empty() || !view.overlayIcon.empty()) {
        layout.overlayY = insets.top;
    }

    if (!view.candidates.empty()) {
        layout.candY = insets.top + layout.candY;
        if (vertical) {
            int rectX = insets.left + m.barPad;
            int rectY = layout.candY + m.barPad;
            // 竖排高亮应铺满候选栏内部宽度，而不是只包住文字。
            const int rectW = std::max(1, contentWidth - m.barPad * 2);
            for (size_t i = 0; i < items.size(); ++i) {
                layout.candRects.push_back(
                    RectI{rectX, rectY, rectW, maxItemHeight});
                layout.candX.push_back(rectX + m.itemPad);
                rectY += maxItemHeight + itemGap;
            }
        } else {
            int rectX = insets.left + m.barPad;
            const int rectY = layout.candY + m.barPad;
            for (size_t i = 0; i < items.size(); ++i) {
                layout.candRects.push_back(
                    RectI{rectX, rectY, items[i].width, maxItemHeight});
                layout.candX.push_back(rectX + m.itemPad);
                rectX += items[i].width + m.itemGap;
            }
        }
    }

    pango_font_description_free(commentDesc);
    pango_font_description_free(labelDesc);
    return layout;
}

void drawRoundedPanel(cairo_t *cr, double x, double y, double w, double h,
                      double radius, const Theme &theme) {
    if (w <= 0 || h <= 0) {
        return;
    }
    roundedRect(cr, x, y, w, h, radius);
    setColor(cr, theme.bg);
    cairo_fill_preserve(cr);
    setColor(cr, theme.border);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
}

void paintPanel(cairo_t *cr, const PanelView &view, const Theme &theme,
                const PanelLayout &layout) {
    const auto &m = panelMetrics(theme.skin);
    if (isBareOverlayIcon(view)) {
        cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
        cairo_set_source_rgba(cr, 0, 0, 0, 0);
        cairo_paint(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
        drawImageIcon(cr, view.overlayIcon, layout.width / 2.0,
                      layout.height / 2.0, overlayIconSize(m));
        return;
    }
    if (theme.skin == Skin::Bocchi) {
        paintBocchiPanel(cr, view, theme, layout);
        return;
    }
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    if (layout.overlayY >= 0) {
        drawRoundedPanel(
            cr, 0.5, layout.overlayY + 0.5, layout.overlayWidth - 1.0,
            layout.overlayH - 1.0,
            std::min<double>(theme.cornerRadius, layout.overlayH / 2.0),
            theme);
        const bool drewIcon =
            !view.overlayIcon.empty() &&
            drawImageIcon(cr, view.overlayIcon,
                          layout.overlayWidth / 2.0,
                          layout.overlayY + layout.overlayH / 2.0,
                          overlayIconSize(m));
        if (!drewIcon) {
            auto size = measureText(cr, theme.font, view.overlay);
            drawText(cr, theme.font, view.overlay, m.overlayPadX,
                     layout.overlayY + (layout.overlayH - size.h) / 2.0,
                     theme.fg, layout.overlayWidth - m.overlayPadX * 2, true);
        }
    }

    if (layout.candY < 0) {
        return;
    }

    const double panelRadius = std::min<double>(
        theme.cornerRadius, (layout.candH - m.pillInset * 2) / 2.0);
    drawRoundedPanel(cr, 0.5, layout.candY + 0.5,
                     layout.candBarWidth - 1.0, layout.candH - 1.0,
                     panelRadius, theme);

    // 候选栏宽度可能被屏幕宽度上限截短，但候选矩形和文字仍按完整内容
    // 计算。绘制前裁剪到候选栏圆角内，避免选项画到候选窗外面。
    cairo_save(cr);
    cairo_new_path(cr);
    roundedRect(cr, 0.5, layout.candY + 0.5,
                layout.candBarWidth - 1.0, layout.candH - 1.0,
                panelRadius);
    cairo_clip(cr);

    PangoFontDescription *labelDesc =
        makeScaledFont(theme.font, m.labelScale);
    PangoFontDescription *commentDesc =
        makeScaledFont(theme.font, m.commentScale);
    for (size_t i = 0;
         i < view.candidates.size() && i < layout.candRects.size(); ++i) {
        const auto &candidate = view.candidates[i];
        const auto &rect = layout.candRects[i];
        if (candidate.selected) {
            roundedRect(cr, rect.x, rect.y, rect.w, rect.h, panelRadius);
            setColor(cr, theme.accent);
            cairo_fill(cr);
        }

        auto label = measureText(cr, labelDesc, candidate.label);
        auto text = measureText(cr, theme.font, candidate.text);
        int x = layout.candX[i];
        Rgba labelColor =
            candidate.selected ? Rgba{1.0, 1.0, 1.0, 0.86} : theme.sub;
        Rgba textColor =
            candidate.selected ? Rgba{1.0, 1.0, 1.0, 1.0} : theme.fg;
        if (!candidate.label.empty()) {
            drawText(cr, labelDesc, candidate.label, x,
                     rect.y + (rect.h - label.h) / 2.0, labelColor);
            x += label.w + m.labelGap;
        }
        drawText(cr, theme.font, candidate.text, x,
                 rect.y + (rect.h - text.h) / 2.0, textColor);
        x += text.w;
        if (!candidate.comment.empty()) {
            auto comment =
                measureText(cr, commentDesc, candidate.comment);
            Rgba commentColor =
                candidate.selected ? Rgba{1.0, 1.0, 1.0, 0.82} : theme.sub;
            drawText(cr, commentDesc, candidate.comment,
                     x + m.commentGap,
                     rect.y + (rect.h - comment.h) / 2.0, commentColor);
        }
    }
    cairo_restore(cr);
    pango_font_description_free(commentDesc);
    pango_font_description_free(labelDesc);
}

void paintBocchiPanel(cairo_t *cr, const PanelView &view, const Theme &theme,
                      const PanelLayout &layout) {
    const auto &m = panelMetrics(theme.skin);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    if (layout.panelW <= 0 || layout.panelH <= 0) {
        return;
    }

    const double px = layout.panelX;
    const double py = layout.panelY;
    const double pw = layout.panelW;
    const double ph = layout.panelH;
    const bool vertical = resolveVerticalCandidates(view, theme);

    if (!vertical) {
        drawImage(cr, "audio-cable", px - 30, py - 22.5, pw + 60, ph + 45);
    }

    const double outerRadius = std::min<double>(20.0, ph / 2.0);
    roundedRect(cr, px + 0.5, py + 0.5, pw - 1.0, ph - 1.0, outerRadius);
    setColor(cr, theme.outerBg);
    cairo_fill_preserve(cr);
    setColor(cr, theme.outerBorder);
    cairo_set_line_width(cr, 1.25);
    cairo_stroke(cr);

    const double ix = px + 3.0;
    const double iy = py + 3.0;
    const double iw = pw - 6.0;
    const double ih = ph - 6.0;
    const double innerRadius = std::min<double>(17.5, ih / 2.0);
    fillRoundedGradient(cr, ix, iy, iw, ih, innerRadius, theme.bg,
                        theme.bgEnd);
    roundedRect(cr, ix, iy, iw, ih, innerRadius);
    setColor(cr, theme.border);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    const double bx = px + 6.5;
    const double by = py + 6.5;
    const double bw = pw - 13.0;
    const double bh = ph - 13.0;
    roundedRect(cr, bx, by, bw, bh, std::min<double>(14.0, bh / 2.0));
    setColor(cr, theme.innerBorder);
    cairo_set_line_width(cr, 1.5);
    cairo_stroke(cr);

    PangoFontDescription *labelDesc =
        makeScaledFont(theme.font, m.labelScale);
    PangoFontDescription *commentDesc =
        makeScaledFont(theme.font, m.commentScale);

    // 面板宽度上限只截短窗口内容宽度，横排候选矩形仍可能伸进四周的
    // 装饰区域。把 overlay 和候选裁剪到内层边框以内，保证文字、序号和
    // 高亮都不会画到候选窗外面。
    cairo_save(cr);
    cairo_new_path(cr);
    roundedRect(cr, bx, by, bw, bh, std::min<double>(14.0, bh / 2.0));
    cairo_clip(cr);

    if (layout.overlayY >= 0) {
        const bool drewIcon =
            !view.overlayIcon.empty() &&
            drawImageIcon(cr, view.overlayIcon,
                          layout.panelX + layout.overlayWidth / 2.0,
                          layout.overlayY + layout.overlayH / 2.0,
                          overlayIconSize(m));
        if (!drewIcon) {
            auto size = measureText(cr, theme.font, view.overlay);
            drawText(cr, theme.font, view.overlay, px + m.overlayPadX,
                     layout.overlayY + (layout.overlayH - size.h) / 2.0,
                     theme.fg, static_cast<int>(pw) - m.overlayPadX * 2,
                     true);
        }
    }

    for (size_t i = 0;
         i < view.candidates.size() && i < layout.candRects.size(); ++i) {
        const auto &candidate = view.candidates[i];
        const auto &rect = layout.candRects[i];
        if (candidate.selected) {
            const double radius = std::min<double>(12.0, rect.h / 2.0);
            if (theme.highlightStart.a > 0.0) {
                fillRoundedGradient(cr, rect.x, rect.y, rect.w, rect.h,
                                    radius, theme.highlightStart,
                                    theme.highlightEnd);
            } else {
                roundedRect(cr, rect.x, rect.y, rect.w, rect.h, radius);
                setColor(cr, theme.accent);
                cairo_fill(cr);
            }
        }

        auto label = measureText(cr, labelDesc, candidate.label);
        auto text = measureText(cr, theme.font, candidate.text);
        const int labelX = rect.x + m.itemPad;
        const int textX =
            labelX + label.w + (candidate.label.empty() ? 0 : m.labelGap);
        const int textY =
            rect.y + (vertical ? kBocchiVerticalItemPadY : m.itemPad);
        // 序号与第一行主文本垂直居中对齐，而不是相对整个两行候选居中。
        const int labelY = textY + (text.h - label.h) / 2;
        const int textWidth =
            std::max(1, rect.x + rect.w - textX - m.itemPad);
        Rgba labelColor = candidate.selected ? theme.selectedSub : theme.sub;
        Rgba textColor = candidate.selected ? theme.selectedFg : theme.fg;
        Rgba commentColor =
            candidate.selected ? theme.selectedSub : theme.sub;
        if (!candidate.label.empty()) {
            drawText(cr, labelDesc, candidate.label, labelX, labelY,
                     labelColor);
        }
        drawText(cr, theme.font, candidate.text, textX, textY, textColor,
                 textWidth, true);
        if (!candidate.comment.empty()) {
            drawText(cr, commentDesc, candidate.comment, textX,
                     textY + text.h + m.commentGap, commentColor, textWidth,
                     true);
        }
    }
    cairo_restore(cr);
    pango_font_description_free(commentDesc);
    pango_font_description_free(labelDesc);

    if (vertical) {
        drawImage(cr, "girl-side", px - 95, py + 24, 100, 255);
        drawImage(cr, "pick", px + pw - 12, py - 12, 28, 32);
        drawImage(cr, "star-pink", px + 14, py + 32, 9, 9);
        drawImage(cr, "note", px + 12, py + 64, 12, 12);
        drawImage(cr, "note-gold", px + pw - 57, py + ph - 3, 13, 13);
    } else {
        drawImage(cr, "amp", px + 44, py - 58, 62, 53);
        drawImage(cr, "girl-top", px + pw - 306, py - 115, 266, 125);
        drawImage(cr, "star", px + 92, py - 8, 18, 18);
        drawImage(cr, "pick", px - 15, py + 28, 28, 32);
        drawImage(cr, "star", px + pw - 20, py + ph - 9, 18, 18);
        drawImage(cr, "note", px + pw - 135, py + 12, 15, 15);
        drawImage(cr, "star-pink", px + pw - 169, py + 10, 9, 9);
    }
}

void paintStatus(cairo_t *cr, const std::string &text, bool active,
                 const Theme &theme, int width, int height) {
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    if (theme.skin == Skin::Bocchi) {
        roundedRect(cr, 0.5, 0.5, width - 1.0, height - 1.0,
                    std::min<double>(20.0, height / 2.0));
        setColor(cr, theme.outerBg);
        cairo_fill_preserve(cr);
        setColor(cr, theme.outerBorder);
        cairo_set_line_width(cr, 1.25);
        cairo_stroke(cr);

        fillRoundedGradient(cr, 3, 3, width - 6.0, height - 6.0,
                            std::min<double>(17.0, (height - 6.0) / 2.0),
                            theme.bg, theme.bgEnd);
        roundedRect(cr, 3, 3, width - 6.0, height - 6.0,
                    std::min<double>(17.0, (height - 6.0) / 2.0));
        setColor(cr, theme.border);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        Rgba dot = active ? theme.accent : theme.sub;
        setColor(cr, dot);
        cairo_arc(cr, 14.0, height / 2.0, 3.2, 0, 2 * M_PI);
        cairo_fill(cr);

        const int textX = 24;
        int available = width - textX - 8;
        if (available < 4) {
            available = 4;
        }
        auto size = measureText(cr, theme.statusFont, text);
        drawText(cr, theme.statusFont, text, textX,
                 (height - size.h) / 2.0, theme.fg, available, true);
        return;
    }

    drawRoundedPanel(cr, 0.5, 0.5, width - 1.0, height - 1.0,
                     std::min<double>(theme.cornerRadius, height / 2.0), theme);

    Rgba dot = active ? theme.accent : theme.sub;
    if (!active) {
        dot.a = 0.45;
    }
    setColor(cr, dot);
    cairo_arc(cr, 14.0, height / 2.0, 3.2, 0, 2 * M_PI);
    cairo_fill(cr);

    const int textX = 24;
    int available = width - textX - 8;
    if (available < 4) {
        available = 4;
    }
    auto size = measureText(cr, theme.statusFont, text);
    drawText(cr, theme.statusFont, text, textX,
             (height - size.h) / 2.0, theme.fg, available, true);
}

} // namespace

struct ShmBuffer {
    wl_buffer *buffer = nullptr;
    void *data = nullptr;
    size_t size = 0;
    int width = 0;
    int height = 0;
    int stride = 0;
    bool busy = false;

    ~ShmBuffer() {
        if (buffer) {
            wl_buffer_destroy(buffer);
        }
        if (data && data != MAP_FAILED) {
            munmap(data, size);
        }
    }
};

struct WaylandBackend::Impl {
    struct OutputInfo {
        uint32_t name = 0;
        wl_output *output = nullptr;
        zxdg_output_v1 *xdgOutput = nullptr;
        int32_t logicalWidth = 0;
        int32_t logicalHeight = 0;
    };

    wl_display *display = nullptr;
    wl_registry *registry = nullptr;
    wl_compositor *compositor = nullptr;
    wl_shm *shm = nullptr;
    wl_seat *seat = nullptr;
    wl_pointer *pointer = nullptr;
    zwlr_layer_shell_v1 *layerShell = nullptr;
    wp_viewporter *viewporter = nullptr;
    wp_fractional_scale_manager_v1 *fractionalScaleManager = nullptr;
    zxdg_output_manager_v1 *xdgOutputManager = nullptr;
    std::vector<OutputInfo> outputs;
    int panelWidthCap = kMaxPanelWidth;

    bool ready = false;
    bool statusVisible = true;
    bool wheelPaging = true;
    bool layerConfigured = false;
    uint32_t layerWidth = 0;
    uint32_t layerHeight = 0;

    Theme theme;
    Callbacks callbacks;

    wl_surface *panelSurface = nullptr;
    zwp_input_popup_surface_v2 *panelPopup = nullptr;
    zwp_input_method_v2 *panelIM = nullptr;
    const void *panelICKey = nullptr;
    bool panelCommitted = false;
    double lastLoggedPanelScale = 0.0;
    wp_viewport *panelViewport = nullptr;
    wp_fractional_scale_v1 *panelFractionalScale = nullptr;
    double panelPreferredScale = 0.0;
    double panelFallbackScale = 1.0;
    PanelView lastPanelView;

    wl_surface *statusSurface = nullptr;
    zwlr_layer_surface_v1 *statusLayer = nullptr;
    wp_viewport *statusViewport = nullptr;
    wp_fractional_scale_v1 *statusFractionalScale = nullptr;
    double statusPreferredScale = 0.0;
    double lastPreferredScale = 0.0;

    std::vector<std::unique_ptr<ShmBuffer>> panelBuffers;
    std::vector<std::unique_ptr<ShmBuffer>> statusBuffers;
    std::vector<RectI> candidateRects;

    std::string statusText = "EN";
    bool statusActive = false;

    bool pointerOnPanel = false;
    bool pointerOnStatus = false;
    double pointerX = 0;
    double pointerY = 0;
    double scroll = 0;
};

namespace {

void flushDisplay(WaylandBackend::Impl *impl) {
    if (impl->display) {
        wl_display_flush(impl->display);
    }
}

void destroyPanelSurface(WaylandBackend::Impl *impl) {
    if (impl->panelFractionalScale) {
        wp_fractional_scale_v1_destroy(impl->panelFractionalScale);
        impl->panelFractionalScale = nullptr;
    }
    if (impl->panelViewport) {
        wp_viewport_destroy(impl->panelViewport);
        impl->panelViewport = nullptr;
    }
    if (impl->panelPopup) {
        zwp_input_popup_surface_v2_destroy(impl->panelPopup);
        impl->panelPopup = nullptr;
    }
    if (impl->panelSurface) {
        wl_surface_destroy(impl->panelSurface);
        impl->panelSurface = nullptr;
    }
    impl->panelIM = nullptr;
    impl->panelICKey = nullptr;
    impl->panelCommitted = false;
    impl->panelPreferredScale = 0.0;
    impl->lastPanelView = {};
    impl->candidateRects.clear();
}

void destroyStatusSurface(WaylandBackend::Impl *impl) {
    if (impl->statusFractionalScale) {
        wp_fractional_scale_v1_destroy(impl->statusFractionalScale);
        impl->statusFractionalScale = nullptr;
    }
    if (impl->statusViewport) {
        wp_viewport_destroy(impl->statusViewport);
        impl->statusViewport = nullptr;
    }
    if (impl->statusLayer) {
        zwlr_layer_surface_v1_destroy(impl->statusLayer);
        impl->statusLayer = nullptr;
    }
    if (impl->statusSurface) {
        wl_surface_destroy(impl->statusSurface);
        impl->statusSurface = nullptr;
    }
    impl->layerConfigured = false;
    impl->layerWidth = 0;
    impl->layerHeight = 0;
    impl->statusPreferredScale = 0.0;
}

std::unique_ptr<ShmBuffer> createShmBuffer(WaylandBackend::Impl *impl, int width,
                                           int height) {
    if (!impl->shm || width <= 0 || height <= 0) {
        return nullptr;
    }
    int stride = width * 4;
    size_t size = static_cast<size_t>(stride) * height;
    int fd = memfd_create("keylume-shm", MFD_CLOEXEC);
    if (fd < 0) {
        FCITX_ERROR() << "keylume: memfd_create failed: " << strerror(errno);
        return nullptr;
    }
    if (ftruncate(fd, static_cast<off_t>(size)) < 0) {
        FCITX_ERROR() << "keylume: ftruncate failed: " << strerror(errno);
        close(fd);
        return nullptr;
    }
    void *data =
        mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
        FCITX_ERROR() << "keylume: mmap failed: " << strerror(errno);
        close(fd);
        return nullptr;
    }
    wl_shm_pool *pool =
        wl_shm_create_pool(impl->shm, fd, static_cast<int32_t>(size));
    if (!pool) {
        munmap(data, size);
        close(fd);
        return nullptr;
    }
    auto buffer = std::make_unique<ShmBuffer>();
    buffer->buffer = wl_shm_pool_create_buffer(pool, 0, width, height, stride,
                                               WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    if (!buffer->buffer) {
        munmap(data, size);
        return nullptr;
    }
    buffer->data = data;
    buffer->size = size;
    buffer->width = width;
    buffer->height = height;
    buffer->stride = stride;

    static const wl_buffer_listener bufferListener = [] {
        wl_buffer_listener listener{};
        listener.release = [](void *data, wl_buffer *) {
            static_cast<ShmBuffer *>(data)->busy = false;
        };
        return listener;
    }();
    wl_buffer_add_listener(buffer->buffer, &bufferListener, buffer.get());
    return buffer;
}

ShmBuffer *acquireBuffer(std::vector<std::unique_ptr<ShmBuffer>> &pool,
                         WaylandBackend::Impl *impl, int width, int height) {
    for (auto &entry : pool) {
        if (!entry->busy && entry->width == width && entry->height == height) {
            entry->busy = true;
            return entry.get();
        }
    }
    for (auto &entry : pool) {
        if (!entry->busy) {
            entry = createShmBuffer(impl, width, height);
            if (!entry) {
                return nullptr;
            }
            entry->busy = true;
            return entry.get();
        }
    }
    if (pool.size() < 4) {
        auto entry = createShmBuffer(impl, width, height);
        if (!entry) {
            return nullptr;
        }
        entry->busy = true;
        ShmBuffer *result = entry.get();
        pool.push_back(std::move(entry));
        return result;
    }
    return nullptr;
}

struct RenderTarget {
    int bufferScale = 1;
    int pixelWidth = 0;
    int pixelHeight = 0;
    double deviceScaleX = 1.0;
    double deviceScaleY = 1.0;
    bool useViewport = false;
};

RenderTarget computeRenderTarget(int logicalWidth, int logicalHeight,
                                 double scale, bool hasViewport) {
    RenderTarget target;
    if (hasViewport) {
        scale = std::clamp(scale, 0.5, 4.0);
        target.bufferScale = 1;
        target.pixelWidth =
            std::max(1, static_cast<int>(std::lround(logicalWidth * scale)));
        target.pixelHeight =
            std::max(1, static_cast<int>(std::lround(logicalHeight * scale)));
        target.deviceScaleX =
            static_cast<double>(target.pixelWidth) / logicalWidth;
        target.deviceScaleY =
            static_cast<double>(target.pixelHeight) / logicalHeight;
        target.useViewport = true;
    } else {
        int bufferScale =
            std::clamp(static_cast<int>(std::lround(scale)), 1, 4);
        target.bufferScale = bufferScale;
        target.pixelWidth = logicalWidth * bufferScale;
        target.pixelHeight = logicalHeight * bufferScale;
        target.deviceScaleX = bufferScale;
        target.deviceScaleY = bufferScale;
    }
    return target;
}

void commitPanel(WaylandBackend::Impl *impl, const PanelView &view,
                 const PanelLayout *precomputed = nullptr) {
    if (!impl->panelSurface || !impl->shm) {
        return;
    }
    PanelLayout measured;
    const PanelLayout *layout = precomputed;
    if (!layout) {
        cairo_surface_t *measureSurface =
            cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
        cairo_t *measureCr = cairo_create(measureSurface);
        measured =
            computePanelLayout(measureCr, view, impl->theme,
                               impl->panelWidthCap);
        cairo_destroy(measureCr);
        cairo_surface_destroy(measureSurface);
        layout = &measured;
    }
    if (layout->width <= 0 || layout->height <= 0) {
        return;
    }

    double scale =
        impl->panelPreferredScale > 0
            ? impl->panelPreferredScale
            : (impl->lastPreferredScale > 0 ? impl->lastPreferredScale
                                            : impl->panelFallbackScale);
    RenderTarget target =
        computeRenderTarget(layout->width, layout->height, scale,
                            impl->panelViewport != nullptr);
    ShmBuffer *buffer = acquireBuffer(impl->panelBuffers, impl,
                                      target.pixelWidth, target.pixelHeight);
    if (!buffer) {
        return;
    }

    cairo_surface_t *surface = cairo_image_surface_create_for_data(
        static_cast<unsigned char *>(buffer->data), CAIRO_FORMAT_ARGB32,
        target.pixelWidth, target.pixelHeight, buffer->stride);
    cairo_surface_set_device_scale(surface, target.deviceScaleX,
                                   target.deviceScaleY);
    cairo_t *cr = cairo_create(surface);
    paintPanel(cr, view, impl->theme, *layout);
    cairo_destroy(cr);
    cairo_surface_flush(surface);
    cairo_surface_destroy(surface);

    if (target.useViewport) {
        wp_viewport_set_destination(impl->panelViewport, layout->width,
                                    layout->height);
    }
    wl_surface_set_buffer_scale(impl->panelSurface, target.bufferScale);
    wl_surface_attach(impl->panelSurface, buffer->buffer, 0, 0);
    wl_surface_damage_buffer(impl->panelSurface, 0, 0, target.pixelWidth,
                             target.pixelHeight);
    wl_surface_commit(impl->panelSurface);
    if (!impl->panelCommitted ||
        std::abs(impl->lastLoggedPanelScale - target.deviceScaleX) > 0.001) {
        impl->panelCommitted = true;
        impl->lastLoggedPanelScale = target.deviceScaleX;
        FCITX_INFO() << "keylume: panel committed " << layout->width << "x"
                     << layout->height << " buffer=" << target.pixelWidth
                     << "x" << target.pixelHeight
                     << " scale=" << target.deviceScaleX
                     << " candidates=" << view.candidates.size();
    }
    impl->candidateRects = layout->candRects;
}

int smallestOutputWidth(const WaylandBackend::Impl *impl) {
    int width = 0;
    for (const auto &output : impl->outputs) {
        if (output.logicalWidth <= 0) {
            continue;
        }
        width = width == 0 ? output.logicalWidth
                           : std::min(width, output.logicalWidth);
    }
    return width;
}

void updatePanelWidthCap(WaylandBackend::Impl *impl) {
    const int screenWidth = smallestOutputWidth(impl);
    const int cap = screenWidth > 0
                        ? std::max(1, screenWidth - kScreenEdgeMargin)
                        : kMaxPanelWidth;
    if (cap == impl->panelWidthCap) {
        return;
    }
    impl->panelWidthCap = cap;
    FCITX_INFO() << "keylume: panel width cap " << cap;
    if (impl->panelSurface && !impl->lastPanelView.empty()) {
        commitPanel(impl, impl->lastPanelView);
        flushDisplay(impl);
    }
}

void createXdgOutput(WaylandBackend::Impl *impl,
                     WaylandBackend::Impl::OutputInfo &output) {
    if (!impl->xdgOutputManager || !output.output || output.xdgOutput) {
        return;
    }
    output.xdgOutput = zxdg_output_manager_v1_get_xdg_output(
        impl->xdgOutputManager, output.output);
    if (!output.xdgOutput) {
        return;
    }
    static const zxdg_output_v1_listener listener = [] {
        zxdg_output_v1_listener result{};
        result.logical_position = [](void *, zxdg_output_v1 *, int32_t,
                                     int32_t) {};
        result.logical_size = [](void *data, zxdg_output_v1 *object,
                                 int32_t width, int32_t height) {
            auto *impl = static_cast<WaylandBackend::Impl *>(data);
            for (auto &output : impl->outputs) {
                if (output.xdgOutput == object) {
                    output.logicalWidth = width;
                    output.logicalHeight = height;
                    break;
                }
            }
            updatePanelWidthCap(impl);
        };
        result.done = [](void *, zxdg_output_v1 *) {};
        result.name = [](void *, zxdg_output_v1 *, const char *) {};
        result.description = [](void *, zxdg_output_v1 *, const char *) {};
        return result;
    }();
    zxdg_output_v1_add_listener(output.xdgOutput, &listener, impl);
}

void renderStatus(WaylandBackend::Impl *impl);

const wp_fractional_scale_v1_listener fractionalScaleListener = [] {
    wp_fractional_scale_v1_listener listener{};
    listener.preferred_scale = [](void *data, wp_fractional_scale_v1 *object,
                                  uint32_t scale) {
        auto *impl = static_cast<WaylandBackend::Impl *>(data);
        if (scale == 0) {
            return;
        }
        const double value = scale / 120.0;
        impl->lastPreferredScale = value;
        if (object == impl->panelFractionalScale) {
            if (std::abs(impl->panelPreferredScale - value) < 0.001) {
                return;
            }
            impl->panelPreferredScale = value;
            FCITX_INFO() << "keylume: panel preferred scale " << value;
            if (impl->panelSurface && !impl->lastPanelView.empty()) {
                commitPanel(impl, impl->lastPanelView);
                flushDisplay(impl);
            }
        } else if (object == impl->statusFractionalScale) {
            if (std::abs(impl->statusPreferredScale - value) < 0.001) {
                return;
            }
            impl->statusPreferredScale = value;
            FCITX_INFO() << "keylume: status preferred scale " << value;
            renderStatus(impl);
        }
    };
    return listener;
}();

void setupSurfaceScaling(WaylandBackend::Impl *impl, wl_surface *surface,
                         bool panel) {
    if (!surface) {
        return;
    }
    wp_viewport **viewport =
        panel ? &impl->panelViewport : &impl->statusViewport;
    wp_fractional_scale_v1 **fractionalScale = panel
                                                  ? &impl->panelFractionalScale
                                                  : &impl->statusFractionalScale;
    if (impl->viewporter && !*viewport) {
        *viewport = wp_viewporter_get_viewport(impl->viewporter, surface);
        FCITX_INFO() << "keylume: " << (panel ? "panel" : "status")
                     << " viewport created";
    }
    if (impl->fractionalScaleManager && !*fractionalScale) {
        *fractionalScale =
            wp_fractional_scale_manager_v1_get_fractional_scale(
                impl->fractionalScaleManager, surface);
        wp_fractional_scale_v1_add_listener(*fractionalScale,
                                            &fractionalScaleListener, impl);
        FCITX_INFO() << "keylume: " << (panel ? "panel" : "status")
                     << " fractional scale attached";
    }
}

void maybeCreateStatus(WaylandBackend::Impl *impl) {
    if (!impl->compositor || !impl->shm || !impl->layerShell ||
        impl->statusSurface || !impl->statusVisible) {
        return;
    }
    impl->statusSurface = wl_compositor_create_surface(impl->compositor);
    if (!impl->statusSurface) {
        return;
    }
    impl->statusLayer = zwlr_layer_shell_v1_get_layer_surface(
        impl->layerShell, impl->statusSurface, nullptr,
        ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "keylume-status");
    if (!impl->statusLayer) {
        wl_surface_destroy(impl->statusSurface);
        impl->statusSurface = nullptr;
        return;
    }
    FCITX_INFO() << "keylume: status layer surface created";
    static const zwlr_layer_surface_v1_listener layerListener = [] {
        zwlr_layer_surface_v1_listener listener{};
        listener.configure = [](void *data, zwlr_layer_surface_v1 *layer,
                                uint32_t serial, uint32_t width,
                                uint32_t height) {
            auto *impl = static_cast<WaylandBackend::Impl *>(data);
            zwlr_layer_surface_v1_ack_configure(layer, serial);
            impl->layerConfigured = true;
            impl->layerWidth = width ? width : impl->theme.statusWidth;
            impl->layerHeight = height ? height : impl->theme.statusHeight;
            FCITX_INFO() << "keylume: status layer configured "
                         << impl->layerWidth << "x" << impl->layerHeight;
            renderStatus(impl);
        };
        listener.closed = [](void *data, zwlr_layer_surface_v1 *) {
            destroyStatusSurface(static_cast<WaylandBackend::Impl *>(data));
        };
        return listener;
    }();
    zwlr_layer_surface_v1_add_listener(impl->statusLayer, &layerListener,
                                       impl);
    setupSurfaceScaling(impl, impl->statusSurface, false);

    uint32_t anchor = 0;
    int top = 0, right = 0, bottom = 0, left = 0;
    const int margin = impl->theme.statusMargin;
    switch (impl->theme.statusPosition) {
    case 0:
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
        top = margin;
        left = margin;
        break;
    case 1:
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
        top = margin;
        right = margin;
        break;
    case 2:
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
        bottom = margin;
        left = margin;
        break;
    default:
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
        bottom = margin;
        right = margin;
        break;
    }
    zwlr_layer_surface_v1_set_anchor(impl->statusLayer, anchor);
    zwlr_layer_surface_v1_set_margin(impl->statusLayer, top, right, bottom,
                                     left);
    zwlr_layer_surface_v1_set_size(impl->statusLayer,
                                   impl->theme.statusWidth,
                                   impl->theme.statusHeight);
    zwlr_layer_surface_v1_set_exclusive_zone(impl->statusLayer, 0);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        impl->statusLayer,
        ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    wl_surface_commit(impl->statusSurface);
    flushDisplay(impl);
}

void renderStatus(WaylandBackend::Impl *impl) {
    if (!impl->statusSurface || !impl->layerConfigured) {
        return;
    }
    int width = static_cast<int>(impl->layerWidth);
    int height = static_cast<int>(impl->layerHeight);
    if (width <= 0 || height <= 0) {
        return;
    }
    double scale =
        impl->statusPreferredScale > 0
            ? impl->statusPreferredScale
            : (impl->lastPreferredScale > 0
                   ? impl->lastPreferredScale
                   : static_cast<double>(kStatusBufferScale));
    RenderTarget target = computeRenderTarget(
        width, height, scale, impl->statusViewport != nullptr);
    ShmBuffer *buffer =
        acquireBuffer(impl->statusBuffers, impl, target.pixelWidth,
                      target.pixelHeight);
    if (!buffer) {
        return;
    }
    cairo_surface_t *surface = cairo_image_surface_create_for_data(
        static_cast<unsigned char *>(buffer->data), CAIRO_FORMAT_ARGB32,
        target.pixelWidth, target.pixelHeight, buffer->stride);
    cairo_surface_set_device_scale(surface, target.deviceScaleX,
                                   target.deviceScaleY);
    cairo_t *cr = cairo_create(surface);
    paintStatus(cr, impl->statusText, impl->statusActive, impl->theme, width,
                height);
    cairo_destroy(cr);
    cairo_surface_flush(surface);
    cairo_surface_destroy(surface);

    if (target.useViewport) {
        wp_viewport_set_destination(impl->statusViewport, width, height);
    }
    wl_surface_set_buffer_scale(impl->statusSurface, target.bufferScale);
    wl_surface_attach(impl->statusSurface, buffer->buffer, 0, 0);
    wl_surface_damage_buffer(impl->statusSurface, 0, 0, target.pixelWidth,
                             target.pixelHeight);
    wl_surface_commit(impl->statusSurface);
    flushDisplay(impl);
}

void refreshSurfaceScaling(WaylandBackend::Impl *impl) {
    if (impl->statusSurface) {
        setupSurfaceScaling(impl, impl->statusSurface, false);
        renderStatus(impl);
    }
    if (impl->panelSurface) {
        setupSurfaceScaling(impl, impl->panelSurface, true);
        if (!impl->lastPanelView.empty()) {
            commitPanel(impl, impl->lastPanelView);
        }
    }
    flushDisplay(impl);
}

void maybeReady(WaylandBackend::Impl *impl) {
    if (impl->ready || !impl->compositor || !impl->shm) {
        return;
    }
    impl->ready = true;
    FCITX_INFO() << "keylume: wayland globals ready";
    // layer-shell 可能晚于 compositor/shm 到达；这里补一次创建。
    maybeCreateStatus(impl);
    if (impl->callbacks.onReady) {
        impl->callbacks.onReady();
    }
}

void registryGlobal(void *data, wl_registry *registry, uint32_t name,
                    const char *interface, uint32_t version) {
    auto *impl = static_cast<WaylandBackend::Impl *>(data);
    if (std::strcmp(interface, wl_compositor_interface.name) == 0 &&
        !impl->compositor) {
        impl->compositor = static_cast<wl_compositor *>(wl_registry_bind(
            registry, name, &wl_compositor_interface, std::min(version, 4u)));
    } else if (std::strcmp(interface, wl_shm_interface.name) == 0 &&
               !impl->shm) {
        impl->shm = static_cast<wl_shm *>(
            wl_registry_bind(registry, name, &wl_shm_interface, 1));
    } else if (std::strcmp(interface, wl_output_interface.name) == 0) {
        auto *output = static_cast<wl_output *>(
            wl_registry_bind(registry, name, &wl_output_interface, 1));
        if (output) {
            WaylandBackend::Impl::OutputInfo info;
            info.name = name;
            info.output = output;
            impl->outputs.push_back(info);
            createXdgOutput(impl, impl->outputs.back());
        }
    } else if (std::strcmp(interface,
                            zxdg_output_manager_v1_interface.name) == 0 &&
               !impl->xdgOutputManager) {
        impl->xdgOutputManager =
            static_cast<zxdg_output_manager_v1 *>(wl_registry_bind(
                registry, name, &zxdg_output_manager_v1_interface,
                std::min(version, 3u)));
        for (auto &output : impl->outputs) {
            createXdgOutput(impl, output);
        }
    } else if (std::strcmp(interface, wl_seat_interface.name) == 0 &&
               !impl->seat) {
        impl->seat = static_cast<wl_seat *>(wl_registry_bind(
            registry, name, &wl_seat_interface, std::min(version, 7u)));
        static const wl_seat_listener seatListener = [] {
            wl_seat_listener listener{};
            listener.capabilities = [](void *data, wl_seat *seat,
                                       uint32_t capabilities) {
                auto *impl = static_cast<WaylandBackend::Impl *>(data);
                if ((capabilities & WL_SEAT_CAPABILITY_POINTER) &&
                    !impl->pointer) {
                    impl->pointer = wl_seat_get_pointer(seat);
                    static const wl_pointer_listener pointerListener = [] {
                        wl_pointer_listener listener{};
                        listener.enter = [](void *data, wl_pointer *,
                                            uint32_t, wl_surface *surface,
                                            wl_fixed_t x, wl_fixed_t y) {
                            auto *impl =
                                static_cast<WaylandBackend::Impl *>(data);
                            impl->pointerOnPanel =
                                surface == impl->panelSurface;
                            impl->pointerOnStatus =
                                surface == impl->statusSurface;
                            impl->pointerX = wl_fixed_to_double(x);
                            impl->pointerY = wl_fixed_to_double(y);
                        };
                        listener.leave = [](void *data, wl_pointer *,
                                            uint32_t, wl_surface *surface) {
                            auto *impl =
                                static_cast<WaylandBackend::Impl *>(data);
                            if (surface == impl->panelSurface) {
                                impl->pointerOnPanel = false;
                            }
                            if (surface == impl->statusSurface) {
                                impl->pointerOnStatus = false;
                            }
                        };
                        listener.motion = [](void *data, wl_pointer *,
                                             uint32_t, wl_fixed_t x,
                                             wl_fixed_t y) {
                            auto *impl =
                                static_cast<WaylandBackend::Impl *>(data);
                            impl->pointerX = wl_fixed_to_double(x);
                            impl->pointerY = wl_fixed_to_double(y);
                        };
                        listener.button = [](void *data, wl_pointer *,
                                             uint32_t, uint32_t,
                                             uint32_t button, uint32_t state) {
                            auto *impl =
                                static_cast<WaylandBackend::Impl *>(data);
                            if (state != WL_POINTER_BUTTON_STATE_PRESSED) {
                                return;
                            }
                            if (impl->pointerOnStatus && button == BTN_LEFT) {
                                if (impl->callbacks.statusClicked) {
                                    impl->callbacks.statusClicked();
                                }
                                return;
                            }
                            if (impl->pointerOnPanel && button == BTN_LEFT) {
                                for (size_t i = 0;
                                     i < impl->candidateRects.size(); ++i) {
                                    if (impl->candidateRects[i].contains(
                                            impl->pointerX,
                                            impl->pointerY)) {
                                        if (impl->callbacks.candidateClicked) {
                                            impl->callbacks
                                                .candidateClicked(
                                                    static_cast<int>(i));
                                        }
                                        break;
                                    }
                                }
                            }
                        };
                        listener.axis = [](void *data, wl_pointer *,
                                           uint32_t, uint32_t axis,
                                           wl_fixed_t value) {
                            auto *impl =
                                static_cast<WaylandBackend::Impl *>(data);
                            if (!impl->wheelPaging ||
                                !impl->pointerOnPanel ||
                                axis != WL_POINTER_AXIS_VERTICAL_SCROLL) {
                                return;
                            }
                            impl->scroll += wl_fixed_to_double(value);
                            bool triggered = false;
                            while (impl->scroll >= 10.0) {
                                impl->scroll -= 10.0;
                                if (impl->callbacks.wheel) {
                                    impl->callbacks.wheel(false);
                                }
                                triggered = true;
                            }
                            while (impl->scroll <= -10.0) {
                                impl->scroll += 10.0;
                                if (impl->callbacks.wheel) {
                                    impl->callbacks.wheel(true);
                                }
                                triggered = true;
                            }
                            if (triggered) {
                                flushDisplay(impl);
                            }
                        };
                        // 绑定到 v7 的 wl_pointer 可能收到 frame/axis_* 事件。
                        // libwayland 要求 listener 中对应函数非空，否则会 abort。
                        listener.frame = [](void *, wl_pointer *) {};
                        listener.axis_source = [](void *, wl_pointer *,
                                                  uint32_t) {};
                        listener.axis_stop = [](void *, wl_pointer *, uint32_t,
                                                uint32_t) {};
                        listener.axis_discrete = [](void *, wl_pointer *,
                                                    uint32_t, int32_t) {};
                        listener.axis_value120 = [](void *, wl_pointer *,
                                                    uint32_t, int32_t) {};
                        listener.axis_relative_direction =
                            [](void *, wl_pointer *, uint32_t, uint32_t) {};
                        listener.warp = [](void *, wl_pointer *, wl_fixed_t,
                                           wl_fixed_t) {};
                        return listener;
                    }();
                    wl_pointer_add_listener(impl->pointer, &pointerListener,
                                            impl);
                } else if (!(capabilities & WL_SEAT_CAPABILITY_POINTER) &&
                           impl->pointer) {
                    wl_pointer_destroy(impl->pointer);
                    impl->pointer = nullptr;
                }
            };
            listener.name = [](void *, wl_seat *, const char *) {};
            return listener;
        }();
        wl_seat_add_listener(impl->seat, &seatListener, impl);
    } else if (std::strcmp(interface, zwlr_layer_shell_v1_interface.name) ==
                   0 &&
               !impl->layerShell) {
        impl->layerShell = static_cast<zwlr_layer_shell_v1 *>(
            wl_registry_bind(registry, name, &zwlr_layer_shell_v1_interface, 1));
        maybeCreateStatus(impl);
    } else if (std::strcmp(interface, wp_viewporter_interface.name) == 0 &&
               !impl->viewporter) {
        impl->viewporter = static_cast<wp_viewporter *>(
            wl_registry_bind(registry, name, &wp_viewporter_interface, 1));
        FCITX_INFO() << "keylume: viewporter bound";
        refreshSurfaceScaling(impl);
    } else if (std::strcmp(
                   interface,
                   wp_fractional_scale_manager_v1_interface.name) == 0 &&
               !impl->fractionalScaleManager) {
        impl->fractionalScaleManager =
            static_cast<wp_fractional_scale_manager_v1 *>(wl_registry_bind(
                registry, name, &wp_fractional_scale_manager_v1_interface, 1));
        FCITX_INFO() << "keylume: fractional scale manager bound";
        refreshSurfaceScaling(impl);
    }
    maybeReady(impl);
}

void registryGlobalRemove(void *data, wl_registry *, uint32_t name) {
    auto *impl = static_cast<WaylandBackend::Impl *>(data);
    auto iter = std::find_if(
        impl->outputs.begin(), impl->outputs.end(),
        [name](const WaylandBackend::Impl::OutputInfo &output) {
            return output.name == name;
        });
    if (iter == impl->outputs.end()) {
        return;
    }
    if (iter->xdgOutput) {
        zxdg_output_v1_destroy(iter->xdgOutput);
    }
    if (iter->output) {
        wl_output_destroy(iter->output);
    }
    impl->outputs.erase(iter);
    updatePanelWidthCap(impl);
}

} // namespace

WaylandBackend::WaylandBackend() : d_(std::make_unique<Impl>()) {}

WaylandBackend::~WaylandBackend() { detach(); }

bool WaylandBackend::attach(wl_display *display, Callbacks callbacks) {
    if (!display) {
        return false;
    }
    detach();
    d_->display = display;
    d_->callbacks = std::move(callbacks);
    d_->registry = wl_display_get_registry(display);
    if (!d_->registry) {
        d_->display = nullptr;
        return false;
    }
    static const wl_registry_listener registryListener = [] {
        wl_registry_listener listener{};
        listener.global = registryGlobal;
        listener.global_remove = registryGlobalRemove;
        return listener;
    }();
    wl_registry_add_listener(d_->registry, &registryListener, d_.get());
    flushDisplay(d_.get());
    return true;
}

void WaylandBackend::detach() {
    if (!d_) {
        return;
    }
    destroyPanelSurface(d_.get());
    destroyStatusSurface(d_.get());
    if (d_->pointer) {
        wl_pointer_destroy(d_->pointer);
        d_->pointer = nullptr;
    }
    if (d_->seat) {
        wl_seat_destroy(d_->seat);
        d_->seat = nullptr;
    }
    if (d_->layerShell) {
        zwlr_layer_shell_v1_destroy(d_->layerShell);
        d_->layerShell = nullptr;
    }
    if (d_->shm) {
        wl_shm_destroy(d_->shm);
        d_->shm = nullptr;
    }
    if (d_->compositor) {
        wl_compositor_destroy(d_->compositor);
        d_->compositor = nullptr;
    }
    for (auto &output : d_->outputs) {
        if (output.xdgOutput) {
            zxdg_output_v1_destroy(output.xdgOutput);
        }
        if (output.output) {
            wl_output_destroy(output.output);
        }
    }
    d_->outputs.clear();
    if (d_->xdgOutputManager) {
        zxdg_output_manager_v1_destroy(d_->xdgOutputManager);
        d_->xdgOutputManager = nullptr;
    }
    d_->panelWidthCap = kMaxPanelWidth;
    if (d_->registry) {
        wl_registry_destroy(d_->registry);
        d_->registry = nullptr;
    }
    d_->panelBuffers.clear();
    d_->statusBuffers.clear();
    d_->ready = false;
    d_->display = nullptr;
}

bool WaylandBackend::ready() const { return d_ && d_->ready; }

void WaylandBackend::setTheme(const Theme &theme) {
    if (!d_) {
        return;
    }
    bool recreateStatus = d_->statusSurface != nullptr;
    d_->theme = theme;
    if (recreateStatus) {
        destroyStatusSurface(d_.get());
        maybeCreateStatus(d_.get());
    }
}

void WaylandBackend::setWheelPaging(bool enabled) {
    if (!d_) {
        return;
    }
    d_->wheelPaging = enabled;
    if (!enabled) {
        d_->scroll = 0.0;
    }
}

void WaylandBackend::showPanel(const PanelView &view, double scaleFactor,
                               zwp_input_method_v2 *im, const void *icKey) {
    if (!d_ || !d_->ready || !d_->compositor || !d_->shm || !im) {
        return;
    }
    if (view.empty()) {
        hidePanel();
        return;
    }

    // 先测量布局：面板只显示 overlay/候选，preedit 交给 compositor
    // 内联渲染。没有可画的内容时直接销毁弹窗 surface。
    cairo_surface_t *measureSurface =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t *measureCr = cairo_create(measureSurface);
    PanelLayout layout =
        computePanelLayout(measureCr, view, d_->theme, d_->panelWidthCap);
    cairo_destroy(measureCr);
    cairo_surface_destroy(measureSurface);
    if (layout.width <= 0 || layout.height <= 0) {
        hidePanel();
        return;
    }

    if (!d_->panelSurface || d_->panelIM != im || d_->panelICKey != icKey) {
        destroyPanelSurface(d_.get());
        d_->panelSurface = wl_compositor_create_surface(d_->compositor);
        if (!d_->panelSurface) {
            return;
        }
        d_->panelPopup = zwp_input_method_v2_get_input_popup_surface(
            im, d_->panelSurface);
        if (!d_->panelPopup) {
            destroyPanelSurface(d_.get());
            return;
        }
        static const zwp_input_popup_surface_v2_listener popupListener = [] {
            zwp_input_popup_surface_v2_listener listener{};
            listener.text_input_rectangle = [](void *,
                                               zwp_input_popup_surface_v2 *,
                                               int32_t, int32_t, int32_t,
                                               int32_t) {
                // 面板自行决定尺寸；该事件只作为光标相对位置的提示。
            };
            return listener;
        }();
        zwp_input_popup_surface_v2_add_listener(d_->panelPopup, &popupListener,
                                                d_.get());
        d_->panelIM = im;
        d_->panelICKey = icKey;
        FCITX_INFO() << "keylume: input popup surface created";
    }

    setupSurfaceScaling(d_.get(), d_->panelSurface, true);
    d_->lastPanelView = view;
    d_->panelFallbackScale = scaleFactor > 0 ? scaleFactor : 1.0;
    commitPanel(d_.get(), view, &layout);
    flushDisplay(d_.get());
}

void WaylandBackend::hidePanel() {
    if (!d_) {
        return;
    }
    destroyPanelSurface(d_.get());
    flushDisplay(d_.get());
}

void WaylandBackend::setStatus(const std::string &text, bool active) {
    if (!d_) {
        return;
    }
    if (d_->statusText == text && d_->statusActive == active) {
        return;
    }
    d_->statusText = text.empty() ? "EN" : text;
    d_->statusActive = active;
    if (d_->statusSurface && d_->layerConfigured) {
        renderStatus(d_.get());
    }
}

void WaylandBackend::setStatusVisible(bool visible) {
    if (!d_) {
        return;
    }
    d_->statusVisible = visible;
    if (!visible) {
        destroyStatusSurface(d_.get());
        flushDisplay(d_.get());
    } else {
        maybeCreateStatus(d_.get());
    }
}

} // namespace keylume
