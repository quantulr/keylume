/*
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "config.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace keylume {

namespace {

std::string trim(std::string s) {
    auto isSpace = [](unsigned char c) { return std::isspace(c) != 0; };
    s.erase(s.begin(), std::find_if_not(s.begin(), s.end(), isSpace));
    s.erase(std::find_if_not(s.rbegin(), s.rend(), isSpace).base(), s.end());
    return s;
}

std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return s;
}

int toInt(const std::string &s, int fallback) {
    try {
        return std::stoi(s);
    } catch (...) {
        return fallback;
    }
}

double toDouble(const std::string &s, double fallback) {
    try {
        return std::stod(s);
    } catch (...) {
        return fallback;
    }
}

bool toBool(const std::string &s, bool fallback) {
    auto v = toLower(trim(s));
    if (v == "true" || v == "1" || v == "yes" || v == "on") {
        return true;
    }
    if (v == "false" || v == "0" || v == "no" || v == "off") {
        return false;
    }
    return fallback;
}

std::filesystem::path configHome() {
    if (const char *xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        return std::filesystem::path(xdg) / "fcitx5";
    }
    if (const char *home = std::getenv("HOME"); home && *home) {
        return std::filesystem::path(home) / ".config" / "fcitx5";
    }
    return std::filesystem::path("/tmp") / "fcitx5";
}

} // namespace

std::string configPath() {
    return (configHome() / "conf" / "keylume.conf").string();
}

Config loadConfig() {
    Config config;
    std::ifstream in(configPath());
    if (!in) {
        return config;
    }

    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') {
            continue;
        }
        auto pos = line.find('=');
        if (pos == std::string::npos) {
            continue;
        }
        auto key = toLower(trim(line.substr(0, pos)));
        auto value = trim(line.substr(pos + 1));
        if (key == "style") {
            auto v = toLower(value);
            if (v == "macos" || v == "mac" || v == "simple") {
                config.style = v == "simple" ? "simple" : "macos";
            }
        } else if (key == "orientation" || key == "layout") {
            auto v = toLower(value);
            if (v == "vertical" || v == "v") {
                config.orientation = "vertical";
            } else if (v == "horizontal" || v == "h") {
                config.orientation = "horizontal";
            }
        } else if (key == "theme") {
            auto v = toLower(value);
            if (v == "auto" || v == "light" || v == "dark") {
                config.theme = v;
            }
        } else if (key == "font") {
            if (!value.empty()) {
                config.font = value;
            }
        } else if (key == "statusfont") {
            if (!value.empty()) {
                config.statusFont = value;
            }
        } else if (key == "accentcolor") {
            config.accentColor = value;
        } else if (key == "opacity") {
            config.opacity = std::clamp(toDouble(value, config.opacity), 0.1, 1.0);
        } else if (key == "cornerradius") {
            config.cornerRadius = std::clamp(toInt(value, config.cornerRadius), 0, 40);
        } else if (key == "statuswidth") {
            config.statusWidth = std::clamp(toInt(value, config.statusWidth), 24, 200);
        } else if (key == "statusheight") {
            config.statusHeight = std::clamp(toInt(value, config.statusHeight), 16, 80);
        } else if (key == "statusmargin") {
            config.statusMargin = std::clamp(toInt(value, config.statusMargin), 0, 200);
        } else if (key == "showstatus") {
            config.showStatus = toBool(value, config.showStatus);
        } else if (key == "statusposition") {
            auto v = toLower(value);
            if (v == "top-left" || v == "top-right" || v == "bottom-left" ||
                v == "bottom-right") {
                config.statusPosition = v;
            }
        } else if (key == "wheelforpaging") {
            config.wheelForPaging = toBool(value, config.wheelForPaging);
        }
    }
    return config;
}

} // namespace keylume
