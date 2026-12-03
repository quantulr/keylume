/*
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * keylume 配置读取。MVP 阶段直接读取 ~/.config/fcitx5/conf/keylume.conf，
 * 不注册 fcitx5 的 Configuration 界面。
 */
#ifndef KEYLUME_CONFIG_H
#define KEYLUME_CONFIG_H

#include <string>

namespace keylume {

struct Config {
    // 是否启用 keylume UI；关闭后 fcitx5 自动回退到下一个可用 UI。
    bool enabled = true;
    // 主题：macos（中性圆角候选栏，默认） / wechat（微信输入法风格） /
    //       bocchi（波奇酱，仅浅色）
    std::string style = "macos";
    // horizontal（默认） / vertical；引擎的 CandidateLayoutHint 优先于此值。
    std::string orientation = "horizontal";
    // 外观：auto / light / dark
    std::string theme = "auto";
    std::string font = "Noto Sans CJK SC 10";
    std::string statusFont = "Noto Sans CJK SC Bold 9";
    std::string accentColor;
    int cornerRadius = 8;
    int statusWidth = 64;
    int statusHeight = 28;
    int statusMargin = 12;
    bool showStatus = true;
    // top-left / top-right / bottom-left / bottom-right
    std::string statusPosition = "bottom-right";
    bool wheelForPaging = true;
};

Config loadConfig();

// 保留文件中已有的注释和未知键，只更新已知键；写入采用同目录临时文件
// + rename，避免读到半截配置。
bool saveConfig(const Config &config, std::string *error = nullptr);

// 返回配置文件路径，便于日志与文档展示。
std::string configPath();

} // namespace keylume

#endif // KEYLUME_CONFIG_H
