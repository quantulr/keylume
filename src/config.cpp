/*
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "config.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string>
#include <unistd.h>
#include <vector>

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

namespace {

std::string formatOpacity(double value) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(2) << value;
    return out.str();
}

std::string boolValue(bool value) {
    return value ? "true" : "false";
}

} // namespace

bool saveConfig(const Config &config, std::string *error) {
    auto fail = [error](const std::string &message) {
        if (error) {
            *error = message;
        }
        return false;
    };

    struct Field {
        const char *key;
        std::string value;
        bool seen = false;
    };

    std::vector<Field> fields = {
        {"Style", config.style},
        {"Orientation", config.orientation},
        {"Theme", config.theme},
        {"Font", config.font},
        {"StatusFont", config.statusFont},
        {"AccentColor", config.accentColor},
        {"Opacity", formatOpacity(config.opacity)},
        {"CornerRadius", std::to_string(config.cornerRadius)},
        {"StatusWidth", std::to_string(config.statusWidth)},
        {"StatusHeight", std::to_string(config.statusHeight)},
        {"StatusMargin", std::to_string(config.statusMargin)},
        {"ShowStatus", boolValue(config.showStatus)},
        {"StatusPosition", config.statusPosition},
        {"WheelForPaging", boolValue(config.wheelForPaging)},
    };

    auto fieldIndex = [&fields](const std::string &key) -> int {
        for (size_t i = 0; i < fields.size(); ++i) {
            if (toLower(fields[i].key) == key) {
                return static_cast<int>(i);
            }
        }
        return -1;
    };

    std::error_code ec;
    std::filesystem::path path = configPath();
    const bool existed = std::filesystem::exists(path, ec);
    if (ec) {
        return fail("无法检查配置文件 " + path.string() + "：" + ec.message());
    }
    std::vector<std::string> lines;
    {
        std::ifstream in(path);
        if (existed && !in) {
            return fail("无法读取现有配置文件 " + path.string());
        }
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            lines.push_back(line);
        }
        if (in.bad()) {
            return fail("读取配置文件失败：" + path.string());
        }
    }

    for (auto &line : lines) {
        std::string trimmed = trim(line);
        if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';') {
            continue;
        }
        auto pos = trimmed.find('=');
        if (pos == std::string::npos) {
            continue;
        }
        auto key = toLower(trim(trimmed.substr(0, pos)));
        int index = fieldIndex(key);
        if (index < 0 && key == "layout") {
            index = fieldIndex("orientation");
        }
        if (index >= 0) {
            line = trim(trimmed.substr(0, pos)) + "=" + fields[index].value;
            fields[index].seen = true;
        }
    }

    bool appendedHeader = false;
    for (const auto &field : fields) {
        if (field.seen) {
            continue;
        }
        if (!appendedHeader) {
            if (!lines.empty() && !trim(lines.back()).empty()) {
                lines.emplace_back();
            }
            lines.emplace_back("# keylume-settings");
            appendedHeader = true;
        }
        lines.emplace_back(std::string(field.key) + "=" + field.value);
    }

    std::filesystem::path parent = path.parent_path();
    std::filesystem::create_directories(parent, ec);
    if (ec) {
        return fail("无法创建配置目录 " + parent.string() + "：" + ec.message());
    }

    std::filesystem::path temp =
        parent / (".keylume.conf." + std::to_string(::getpid()) + ".tmp");
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) {
            return fail("无法写入临时配置文件 " + temp.string());
        }
        for (const auto &line : lines) {
            out << line << '\n';
        }
        out.flush();
        if (!out) {
            out.close();
            std::filesystem::remove(temp, ec);
            return fail("写入配置文件失败：" + path.string());
        }
    }

    auto permissions = std::filesystem::perms::owner_read |
                       std::filesystem::perms::owner_write |
                       std::filesystem::perms::group_read |
                       std::filesystem::perms::others_read;
    auto existing = std::filesystem::status(path, ec);
    if (!ec && std::filesystem::exists(existing)) {
        permissions = existing.permissions();
    }
    std::filesystem::permissions(temp, permissions,
                                 std::filesystem::perm_options::replace, ec);
    if (ec) {
        std::filesystem::remove(temp, ec);
        return fail("无法设置配置文件权限：" + ec.message());
    }

    std::filesystem::rename(temp, path, ec);
    if (ec) {
        std::filesystem::remove(temp, ec);
        return fail("无法更新配置文件 " + path.string() + "：" + ec.message());
    }
    if (error) {
        error->clear();
    }
    return true;
}

} // namespace keylume
