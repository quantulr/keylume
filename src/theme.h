/*
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef KEYLUME_THEME_H
#define KEYLUME_THEME_H

#include "config.h"
#include "panelview.h"

namespace keylume {

Theme buildTheme(const Config &config);

// 通过 org.freedesktop.portal.Settings 读取系统深浅色偏好。
// 失败时按深色处理。
bool systemPrefersDark();

} // namespace keylume

#endif // KEYLUME_THEME_H
