/*
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * keylume：fcitx5 的 Wayland 原生输入法面板。
 * 数据模型：把 fcitx5 的 InputPanel 转换成渲染层可用的纯数据。
 */
#ifndef KEYLUME_PANELVIEW_H
#define KEYLUME_PANELVIEW_H

#include <string>
#include <vector>

namespace keylume {

struct RectI {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;

    bool contains(double px, double py) const {
        return px >= x && px < x + w && py >= y && py < y + h;
    }
};

struct CandidateView {
    std::string label;
    std::string text;
    std::string comment;
    bool selected = false;
};

// 引擎通过 CandidateList::layoutHint() 给出的本次候选排布要求。
// 对应 fcitx5 的 CandidateLayoutHint；单独定义是为了让 panelview.h 不依赖
// fcitx5 头文件，离线渲染测试也能复用。
enum class LayoutHint { NotSet, Vertical, Horizontal };

struct PanelView {
    std::string preedit;
    std::string auxUp;
    std::string auxDown;
    std::string overlay;
    std::vector<CandidateView> candidates;
    // 只有 Vertical / Horizontal 时覆盖配置里的默认 Orientation。
    LayoutHint layoutHint = LayoutHint::NotSet;
    bool hasPrev = false;
    bool hasNext = false;

    bool empty() const {
        return preedit.empty() && auxUp.empty() && auxDown.empty() &&
               overlay.empty() && candidates.empty();
    }
};

struct Rgba {
    double r = 1.0;
    double g = 1.0;
    double b = 1.0;
    double a = 1.0;
};

struct Theme {
    bool dark = true;
    // macOS 圆角矩形候选栏；false 时使用原有矩形面板样式。
    bool macosStyle = true;
    // 候选竖向排列；false 时单行横排。
    bool verticalCandidates = false;
    Rgba bg;
    Rgba fg;
    Rgba sub;
    Rgba accent;
    Rgba highlight;
    Rgba border;
    std::string font = "Noto Sans CJK SC 10";
    std::string statusFont = "Noto Sans CJK SC Bold 9";
    int cornerRadius = 12;
    int statusWidth = 64;
    int statusHeight = 28;
    int statusMargin = 12;
    // 0 = top-left, 1 = top-right, 2 = bottom-left, 3 = bottom-right
    int statusPosition = 3;
};

} // namespace keylume

#endif // KEYLUME_PANELVIEW_H
