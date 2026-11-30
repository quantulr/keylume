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
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>
#include <wayland-client.h>

#include "fcitx-utils/log.h"

#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "wayland-input-method-unstable-v2-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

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
constexpr int kMaxPanelWidth = 900;
constexpr int kPanelPad = 10;
constexpr int kRowGap = 6;
constexpr int kCandidateGap = 16;

// macOS 圆角矩形候选栏。
constexpr int kMacBarPad = 6;
constexpr int kMacItemPad = 8;
constexpr int kMacItemGap = 6;
constexpr int kMacLabelGap = 5;
constexpr int kMacCommentGap = 6;
constexpr int kMacBarMinHeight = 36;
constexpr int kMacBarExtraHeight = 14;
constexpr int kMacPillInset = 6;
constexpr int kMacRowGap = 6;
constexpr int kMacOverlayPadX = 12;
constexpr int kMacOverlayPadY = 8;
constexpr int kMacChevronGap = 8;
constexpr int kMacChevronWidth = 22;
constexpr double kMacLabelScale = 0.76;
constexpr double kMacCommentScale = 0.82;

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

struct PanelLayout {
    int width = 0;
    int height = 0;
    int line1Y = -1;
    int line1H = 0;
    int line2Y = -1;
    int line2H = 0;
    int candY = -1;
    int candH = 0;
    int overlayY = -1;
    int overlayH = 0;
    int preeditX = 0;
    std::vector<int> candX;
    std::vector<RectI> candRects;
    // macOS 样式专用：候选栏宽度与右侧翻页箭头。
    int candBarWidth = 0;
    int overlayWidth = 0;
    RectI nextRect;
    bool hasNextRect = false;
    bool vertical = false;
};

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

PanelLayout computeMacPanelLayout(cairo_t *cr, const PanelView &view,
                                  const Theme &theme) {
    PanelLayout layout;
    PangoFontDescription *labelDesc =
        makeScaledFont(theme.font, kMacLabelScale);
    PangoFontDescription *commentDesc =
        makeScaledFont(theme.font, kMacCommentScale);
    const bool verticalCandidates = resolveVerticalCandidates(view, theme);
    int contentWidth = 0;
    int y = 0;

    if (!view.overlay.empty()) {
        auto overlay = measureText(cr, theme.font, view.overlay);
        layout.overlayY = 0;
        layout.overlayH =
            std::max(kMacBarMinHeight, overlay.h + kMacOverlayPadY * 2);
        layout.overlayWidth =
            std::min(kMaxPanelWidth, overlay.w + kMacOverlayPadX * 2);
        contentWidth = std::max(contentWidth, layout.overlayWidth);
        y = layout.overlayH + kMacRowGap;
    }

    if (!view.candidates.empty()) {
        if (verticalCandidates) {
            layout.vertical = true;
            int textHeight = 0;
            int maxItemWidth = 0;
            for (const auto &candidate : view.candidates) {
                auto label = measureText(cr, labelDesc, candidate.label);
                auto text = measureText(cr, theme.font, candidate.text);
                auto comment =
                    measureText(cr, commentDesc, candidate.comment);
                int itemWidth = label.w +
                                (candidate.label.empty() ? 0 : kMacLabelGap) +
                                text.w +
                                (candidate.comment.empty()
                                     ? 0
                                     : kMacCommentGap + comment.w);
                textHeight = std::max(
                    {textHeight, label.h, text.h, comment.h});
                maxItemWidth = std::max(maxItemWidth, itemWidth);
            }

            int rowHeight = std::max(kMacBarMinHeight - kMacPillInset * 2,
                                     textHeight + kMacBarExtraHeight -
                                         kMacPillInset * 2);
            int barWidth =
                maxItemWidth + kMacItemPad * 2 + kMacBarPad * 2;
            int rowY = y + kMacBarPad;
            for (size_t i = 0; i < view.candidates.size(); ++i) {
                layout.candX.push_back(kMacBarPad + kMacItemPad);
                layout.candRects.push_back(
                    RectI{kMacBarPad, rowY, barWidth - kMacBarPad * 2,
                          rowHeight});
                rowY += rowHeight + kMacItemGap;
            }

            int barHeight = rowY - kMacItemGap - y + kMacBarPad;
            if (view.hasNext) {
                constexpr int kFooterHeight = 18;
                layout.nextRect =
                    RectI{kMacBarPad, rowY, barWidth - kMacBarPad * 2,
                          kFooterHeight};
                layout.hasNextRect = true;
                barHeight = rowY - y + kFooterHeight + kMacBarPad;
            }

            layout.candY = y;
            layout.candH = barHeight;
            layout.candBarWidth = barWidth;
            contentWidth = std::max(contentWidth, barWidth);
        } else {
            int textHeight = 0;
            int x = kMacBarPad;
            for (const auto &candidate : view.candidates) {
                auto label = measureText(cr, labelDesc, candidate.label);
                auto text = measureText(cr, theme.font, candidate.text);
                auto comment =
                    measureText(cr, commentDesc, candidate.comment);
                int itemWidth = label.w +
                                (candidate.label.empty() ? 0 : kMacLabelGap) +
                                text.w +
                                (candidate.comment.empty()
                                     ? 0
                                     : kMacCommentGap + comment.w);
                textHeight = std::max(
                    {textHeight, label.h, text.h, comment.h});
                layout.candX.push_back(x + kMacItemPad);
                layout.candRects.push_back(
                    RectI{x, 0, itemWidth + kMacItemPad * 2, 0});
                x += itemWidth + kMacItemPad * 2 + kMacItemGap;
            }

            int barHeight =
                std::max(kMacBarMinHeight, textHeight + kMacBarExtraHeight);
            int contentEnd = x - kMacItemGap;
            int barWidth = contentEnd + kMacBarPad;

            for (auto &rect : layout.candRects) {
                rect.y = y + kMacPillInset;
                rect.h = barHeight - kMacPillInset * 2;
            }

            layout.candY = y;
            layout.candH = barHeight;

            if (view.hasNext) {
                int dividerX = contentEnd + kMacChevronGap;
                int chevronCenterX = dividerX + kMacChevronWidth / 2;
                layout.nextRect = RectI{dividerX, y + 4, kMacChevronWidth,
                                        barHeight - 8};
                layout.hasNextRect = true;
                barWidth =
                    chevronCenterX + kMacChevronWidth / 2 + kMacBarPad;
            }

            layout.candBarWidth = barWidth;
            contentWidth = std::max(contentWidth, barWidth);
        }
    }

    layout.width = std::min(kMaxPanelWidth, contentWidth);
    if (layout.candY >= 0) {
        layout.height = layout.candY + layout.candH;
        layout.candBarWidth = std::min(layout.candBarWidth, layout.width);
    } else if (layout.overlayY >= 0) {
        layout.height = layout.overlayY + layout.overlayH;
    }
    if (layout.hasNextRect &&
        layout.nextRect.x + layout.nextRect.w > layout.width) {
        layout.hasNextRect = false;
    }

    pango_font_description_free(commentDesc);
    pango_font_description_free(labelDesc);
    return layout;
}

PanelLayout computePanelLayout(cairo_t *cr, const PanelView &view,
                               const Theme &theme) {
    if (theme.macosStyle) {
        return computeMacPanelLayout(cr, view, theme);
    }
    PanelLayout layout;
    const bool verticalCandidates = resolveVerticalCandidates(view, theme);
    int y = kPanelPad;
    int contentWidth = 0;
    bool hasRow = false;

    if (!view.auxUp.empty() || !view.preedit.empty()) {
        auto aux = measureText(cr, theme.font, view.auxUp);
        auto preedit = measureText(cr, theme.font, view.preedit);
        layout.line1H = std::max(aux.h, preedit.h);
        layout.line1Y = y;
        int x = kPanelPad;
        if (!view.auxUp.empty()) {
            x += aux.w + 8;
            contentWidth = std::max(contentWidth, x - kPanelPad);
        }
        layout.preeditX = x;
        contentWidth = std::max(contentWidth, x - kPanelPad + preedit.w);
        y += layout.line1H;
        hasRow = true;
    }

    if (!view.auxDown.empty()) {
        auto aux = measureText(cr, theme.font, view.auxDown);
        if (hasRow) {
            y += kRowGap;
        }
        layout.line2Y = y;
        layout.line2H = aux.h;
        contentWidth = std::max(contentWidth, aux.w);
        y += layout.line2H;
        hasRow = true;
    }

    if (!view.candidates.empty()) {
        if (hasRow) {
            y += kRowGap;
        }
        layout.candY = y;
        if (verticalCandidates) {
            layout.vertical = true;
            int rowY = y;
            int maxWidth = 0;
            for (const auto &candidate : view.candidates) {
                auto label = measureText(cr, theme.font, candidate.label);
                auto text = measureText(cr, theme.font, candidate.text);
                auto comment = measureText(cr, theme.font, candidate.comment);
                int width = label.w + (candidate.label.empty() ? 0 : 4) +
                            text.w + (candidate.comment.empty() ? 0 : 6) +
                            comment.w;
                int height = std::max({label.h, text.h, comment.h});
                layout.candX.push_back(kPanelPad);
                layout.candRects.push_back(RectI{kPanelPad - 4, rowY,
                                                 width + 8, height + 8});
                maxWidth = std::max(maxWidth, width);
                rowY += height + 8 + kRowGap;
            }
            layout.candH = (rowY - kRowGap) - y;
            contentWidth = std::max(contentWidth, maxWidth);
            y = rowY - kRowGap;
        } else {
            int x = kPanelPad;
            int rowHeight = 0;
            for (const auto &candidate : view.candidates) {
                auto label = measureText(cr, theme.font, candidate.label);
                auto text = measureText(cr, theme.font, candidate.text);
                auto comment = measureText(cr, theme.font, candidate.comment);
                int width = label.w + (candidate.label.empty() ? 0 : 4) +
                            text.w + (candidate.comment.empty() ? 0 : 6) +
                            comment.w;
                int height = std::max({label.h, text.h, comment.h});
                layout.candX.push_back(x);
                layout.candRects.push_back(
                    RectI{x - 4, layout.candY, width + 8, height + 8});
                rowHeight = std::max(rowHeight, height + 8);
                x += width + kCandidateGap;
            }
            layout.candH = rowHeight;
            contentWidth =
                std::max(contentWidth, x - kPanelPad - kCandidateGap);
            y += layout.candH;
        }
        hasRow = true;
    }

    if (!view.overlay.empty()) {
        auto overlay = measureText(cr, theme.font, view.overlay);
        if (hasRow) {
            y += kRowGap;
        }
        layout.overlayY = y;
        layout.overlayH = overlay.h;
        contentWidth = std::max(contentWidth, overlay.w);
        y += layout.overlayH;
        hasRow = true;
    }

    layout.width =
        std::max(40, std::min(kMaxPanelWidth, contentWidth + kPanelPad * 2));
    layout.height = (hasRow ? y + kPanelPad : kPanelPad * 2);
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

void paintMacPanel(cairo_t *cr, const PanelView &view, const Theme &theme,
                   const PanelLayout &layout) {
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
        auto size = measureText(cr, theme.font, view.overlay);
        drawText(cr, theme.font, view.overlay, kMacOverlayPadX,
                 layout.overlayY + (layout.overlayH - size.h) / 2.0, theme.fg,
                 layout.overlayWidth - kMacOverlayPadX * 2, true);
    }

    if (layout.candY < 0) {
        return;
    }

    const double panelRadius = std::min<double>(
        theme.cornerRadius, (layout.candH - kMacPillInset * 2) / 2.0);
    drawRoundedPanel(cr, 0.5, layout.candY + 0.5,
                     layout.candBarWidth - 1.0, layout.candH - 1.0,
                     panelRadius, theme);

    PangoFontDescription *labelDesc =
        makeScaledFont(theme.font, kMacLabelScale);
    PangoFontDescription *commentDesc =
        makeScaledFont(theme.font, kMacCommentScale);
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
            x += label.w + kMacLabelGap;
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
                     x + kMacCommentGap,
                     rect.y + (rect.h - comment.h) / 2.0, commentColor);
        }
    }
    pango_font_description_free(commentDesc);
    pango_font_description_free(labelDesc);

    if (layout.hasNextRect) {
        const auto &r = layout.nextRect;
        Rgba divider = theme.fg;
        divider.a *= theme.dark ? 0.16 : 0.12;
        setColor(cr, divider);
        cairo_set_line_width(cr, 1.0);
        if (layout.vertical) {
            cairo_move_to(cr, r.x, r.y + 0.5);
            cairo_line_to(cr, r.x + r.w, r.y + 0.5);
        } else {
            cairo_move_to(cr, r.x + 0.5, layout.candY + 10.5);
            cairo_line_to(cr, r.x + 0.5,
                          layout.candY + layout.candH - 10.5);
        }
        cairo_stroke(cr);

        const double cx = r.x + r.w / 2.0;
        const double cy = r.y + r.h / 2.0;
        Rgba chevron = theme.fg;
        chevron.a = theme.dark ? 0.72 : 0.62;
        setColor(cr, chevron);
        cairo_set_line_width(cr, 1.6);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        cairo_move_to(cr, cx - 3.5, cy - 2.0);
        cairo_line_to(cr, cx, cy + 1.5);
        cairo_line_to(cr, cx + 3.5, cy - 2.0);
        cairo_stroke(cr);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_MITER);
    }
}

void paintPanel(cairo_t *cr, const PanelView &view, const Theme &theme,
                const PanelLayout &layout) {
    if (theme.macosStyle) {
        paintMacPanel(cr, view, theme, layout);
        return;
    }
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    roundedRect(cr, 0.5, 0.5, layout.width - 1.0, layout.height - 1.0,
                theme.cornerRadius);
    setColor(cr, theme.bg);
    cairo_fill_preserve(cr);
    setColor(cr, theme.border);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    cairo_save(cr);
    cairo_rectangle(cr, 0, 0, layout.width, layout.height);
    cairo_clip(cr);

    if (layout.line1Y >= 0) {
        int y = layout.line1Y;
        if (!view.auxUp.empty()) {
            auto size = measureText(cr, theme.font, view.auxUp);
            drawText(cr, theme.font, view.auxUp, kPanelPad + 0.5,
                     y + (layout.line1H - size.h) / 2.0, theme.sub);
        }
        if (!view.preedit.empty()) {
            auto size = measureText(cr, theme.font, view.preedit);
            drawText(cr, theme.font, view.preedit, layout.preeditX,
                     y + (layout.line1H - size.h) / 2.0, theme.fg,
                     kMaxPanelWidth - layout.preeditX - kPanelPad, true);
        }
    }

    if (layout.line2Y >= 0) {
        auto size = measureText(cr, theme.font, view.auxDown);
        drawText(cr, theme.font, view.auxDown, kPanelPad + 0.5,
                 layout.line2Y + (layout.line2H - size.h) / 2.0, theme.sub);
    }

    if (layout.candY >= 0) {
        for (size_t i = 0; i < view.candidates.size(); ++i) {
            const auto &candidate = view.candidates[i];
            const auto &rect = layout.candRects[i];
            if (candidate.selected) {
                roundedRect(cr, rect.x, rect.y, rect.w, rect.h, 6);
                setColor(cr, theme.highlight);
                cairo_fill(cr);
            }
            auto label = measureText(cr, theme.font, candidate.label);
            auto text = measureText(cr, theme.font, candidate.text);
            auto comment = measureText(cr, theme.font, candidate.comment);
            int x = layout.candX[i];
            if (!candidate.label.empty()) {
                drawText(cr, theme.font, candidate.label, x,
                         rect.y + (rect.h - label.h) / 2.0, theme.accent);
                x += label.w + 4;
            }
            drawText(cr, theme.font, candidate.text, x,
                     rect.y + (rect.h - text.h) / 2.0, theme.fg);
            x += text.w;
            if (!candidate.comment.empty()) {
                drawText(cr, theme.font, candidate.comment, x + 6,
                         rect.y + (rect.h - comment.h) / 2.0, theme.sub);
            }
        }
    }

    if (layout.overlayY >= 0) {
        auto size = measureText(cr, theme.font, view.overlay);
        drawText(cr, theme.font, view.overlay, kPanelPad + 0.5,
                 layout.overlayY + (layout.overlayH - size.h) / 2.0,
                 theme.fg, kMaxPanelWidth - kPanelPad * 2, true);
    }

    cairo_restore(cr);
}

void paintStatus(cairo_t *cr, const std::string &text, bool active,
                 const Theme &theme, int width, int height) {
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    if (theme.macosStyle) {
        drawRoundedPanel(cr, 0.5, 0.5, width - 1.0, height - 1.0,
                         std::min<double>(theme.cornerRadius, height / 2.0),
                         theme);
    } else {
        roundedRect(cr, 0.5, 0.5, width - 1.0, height - 1.0, height / 2.0);
        Rgba bg = theme.bg;
        bg.a = std::min(1.0, bg.a + 0.04);
        setColor(cr, bg);
        cairo_fill_preserve(cr);
        setColor(cr, theme.border);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
    }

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
    wl_display *display = nullptr;
    wl_registry *registry = nullptr;
    wl_compositor *compositor = nullptr;
    wl_shm *shm = nullptr;
    wl_seat *seat = nullptr;
    wl_pointer *pointer = nullptr;
    zwlr_layer_shell_v1 *layerShell = nullptr;
    wp_viewporter *viewporter = nullptr;
    wp_fractional_scale_manager_v1 *fractionalScaleManager = nullptr;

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
    RectI nextPageRect;
    bool hasNextPageRect = false;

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
    impl->hasNextPageRect = false;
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
        measured = computePanelLayout(measureCr, view, impl->theme);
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
    impl->nextPageRect = layout->nextRect;
    impl->hasNextPageRect = layout->hasNextRect;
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
                                if (impl->hasNextPageRect &&
                                    impl->nextPageRect.contains(
                                        impl->pointerX, impl->pointerY)) {
                                    if (impl->callbacks.wheel) {
                                        impl->callbacks.wheel(true);
                                    }
                                    flushDisplay(impl);
                                    return;
                                }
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

void registryGlobalRemove(void *, wl_registry *, uint32_t) {}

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

    // 先测量布局：macOS 样式只显示 overlay/候选，preedit 交给 compositor
    // 内联渲染。没有可画的内容时直接销毁弹窗 surface。
    cairo_surface_t *measureSurface =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t *measureCr = cairo_create(measureSurface);
    PanelLayout layout = computePanelLayout(measureCr, view, d_->theme);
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
