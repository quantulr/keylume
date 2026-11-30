/*
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * keylume-settings：GTK4 + libadwaita 设置窗口。
 * 保存后由 keylume addon 的 inotify watcher 立即重新加载配置，无需重启 fcitx5。
 */
#include <adwaita.h>
#include <gtk/gtk.h>
#include <pango/pango.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

#include "config.h"

namespace {

using keylume::Config;

constexpr const char *kDefaultAccent = "#0A84FF";

const char *const kStyleValues[] = {"macos", "simple", nullptr};
const char *const kStyleLabels[] = {"macOS 圆角候选栏", "经典矩形面板", nullptr};

const char *const kOrientationValues[] = {"horizontal", "vertical", nullptr};
const char *const kOrientationLabels[] = {"横排", "竖排", nullptr};

const char *const kThemeValues[] = {"auto", "light", "dark", nullptr};
const char *const kThemeLabels[] = {"跟随系统", "浅色", "深色", nullptr};

const char *const kPositionValues[] = {"bottom-right", "top-right",
                                       "bottom-left", "top-left", nullptr};
const char *const kPositionLabels[] = {"右下", "右上", "左下", "左上", nullptr};

struct SettingsState {
    GtkApplication *app = nullptr;
    GtkWidget *window = nullptr;
    GtkWidget *toastOverlay = nullptr;
    Config config;

    GtkWidget *styleRow = nullptr;
    GtkWidget *orientationRow = nullptr;
    GtkWidget *themeRow = nullptr;
    GtkWidget *fontButton = nullptr;
    GtkWidget *statusFontButton = nullptr;
    GtkWidget *accentSwitch = nullptr;
    GtkWidget *accentRow = nullptr;
    GtkWidget *accentButton = nullptr;
    GtkWidget *opacityRow = nullptr;
    GtkWidget *cornerRow = nullptr;
    GtkWidget *showStatusRow = nullptr;
    GtkWidget *positionRow = nullptr;
    GtkWidget *statusWidthRow = nullptr;
    GtkWidget *statusHeightRow = nullptr;
    GtkWidget *statusMarginRow = nullptr;
    GtkWidget *wheelRow = nullptr;
};

SettingsState g_state;

guint optionIndex(const char *value, const char *const *values) {
    for (guint i = 0; values[i]; ++i) {
        if (std::strcmp(value, values[i]) == 0) {
            return i;
        }
    }
    return 0;
}

const char *selectedOption(GtkWidget *row, const char *const *values,
                           const char *fallback) {
    guint selected = adw_combo_row_get_selected(ADW_COMBO_ROW(row));
    if (selected == GTK_INVALID_LIST_POSITION || !values[selected]) {
        return fallback;
    }
    return values[selected];
}

GtkWidget *createComboRow(const char *title, const char *subtitle,
                          const char *const *labels,
                          const char *const *values, const char *current) {
    AdwComboRow *row = ADW_COMBO_ROW(adw_combo_row_new());
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
    if (subtitle) {
        adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);
    }
    GtkStringList *model = gtk_string_list_new(labels);
    adw_combo_row_set_model(row, G_LIST_MODEL(model));
    g_object_unref(model);
    adw_combo_row_set_selected(row, optionIndex(current, values));
    return GTK_WIDGET(row);
}

GtkWidget *createSpinRow(const char *title, const char *subtitle, double min,
                         double max, double step, guint digits,
                         double value) {
    AdwSpinRow *row = ADW_SPIN_ROW(adw_spin_row_new_with_range(min, max, step));
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
    if (subtitle) {
        adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);
    }
    adw_spin_row_set_digits(row, digits);
    adw_spin_row_set_numeric(row, TRUE);
    adw_spin_row_set_value(row, value);
    return GTK_WIDGET(row);
}

GtkWidget *createSwitchRow(const char *title, const char *subtitle,
                           bool active) {
    AdwSwitchRow *row = ADW_SWITCH_ROW(adw_switch_row_new());
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
    if (subtitle) {
        adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);
    }
    adw_switch_row_set_active(row, active);
    return GTK_WIDGET(row);
}

GtkWidget *createFontRow(const char *title, const char *subtitle,
                         const char *fontDescription, GtkWidget **buttonOut) {
    AdwActionRow *row = ADW_ACTION_ROW(adw_action_row_new());
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
    if (subtitle) {
        adw_action_row_set_subtitle(row, subtitle);
    }

    GtkFontDialog *dialog = gtk_font_dialog_new();
    gtk_font_dialog_set_title(dialog, "选择字体");
    gtk_font_dialog_set_modal(dialog, TRUE);
    // 构造函数接管 dialog 的所有权。
    GtkWidget *button = gtk_font_dialog_button_new(dialog);
    gtk_font_dialog_button_set_level(GTK_FONT_DIALOG_BUTTON(button),
                                     GTK_FONT_LEVEL_FONT);
    PangoFontDescription *description =
        pango_font_description_from_string(fontDescription);
    if (description) {
        gtk_font_dialog_button_set_font_desc(GTK_FONT_DIALOG_BUTTON(button),
                                             description);
        pango_font_description_free(description);
    }
    gtk_widget_set_valign(button, GTK_ALIGN_CENTER);
    adw_action_row_add_suffix(row, button);
    *buttonOut = button;
    return GTK_WIDGET(row);
}

GdkRGBA parseAccent(const std::string &value) {
    GdkRGBA rgba;
    const char *text = value.empty() ? kDefaultAccent : value.c_str();
    if (!gdk_rgba_parse(&rgba, text)) {
        gdk_rgba_parse(&rgba, kDefaultAccent);
    }
    rgba.alpha = 1.0;
    return rgba;
}

std::string rgbaToHex(const GdkRGBA *rgba) {
    auto channel = [](double value) {
        return static_cast<int>(
            std::lround(std::clamp(value, 0.0, 1.0) * 255.0));
    };
    char buffer[8];
    g_snprintf(buffer, sizeof(buffer), "#%02X%02X%02X", channel(rgba->red),
               channel(rgba->green), channel(rgba->blue));
    return buffer;
}

void onStyleChanged(GObject *object, GParamSpec *, gpointer) {
    guint selected = adw_combo_row_get_selected(ADW_COMBO_ROW(object));
    gtk_widget_set_sensitive(
        g_state.opacityRow,
        selected != GTK_INVALID_LIST_POSITION &&
            std::strcmp(kStyleValues[selected], "simple") == 0);
}

void onShowStatusChanged(GObject *object, GParamSpec *, gpointer) {
    bool active = adw_switch_row_get_active(ADW_SWITCH_ROW(object));
    for (GtkWidget *row :
         {g_state.positionRow, g_state.statusWidthRow,
          g_state.statusHeightRow, g_state.statusMarginRow}) {
        gtk_widget_set_sensitive(row, active);
    }
}

void onAccentSwitchChanged(GObject *object, GParamSpec *, gpointer) {
    gtk_widget_set_visible(
        g_state.accentRow,
        adw_switch_row_get_active(ADW_SWITCH_ROW(object)));
}

void onAccentReset(GtkButton *, gpointer) {
    GdkRGBA rgba = parseAccent({});
    gtk_color_dialog_button_set_rgba(
        GTK_COLOR_DIALOG_BUTTON(g_state.accentButton), &rgba);
    adw_switch_row_set_active(ADW_SWITCH_ROW(g_state.accentSwitch), FALSE);
}

void showError(const char *heading, const std::string &message) {
    AdwDialog *dialog =
        adw_alert_dialog_new(heading, message.empty() ? nullptr
                                                      : message.c_str());
    adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "close", "关闭");
    adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "close");
    adw_dialog_present(dialog, g_state.window);
}

void onSaveClicked(GtkButton *, gpointer) {
    Config config = g_state.config;

    const std::string style =
        selectedOption(g_state.styleRow, kStyleValues, "macos");
    const std::string orientation = selectedOption(
        g_state.orientationRow, kOrientationValues, "horizontal");
    const std::string theme =
        selectedOption(g_state.themeRow, kThemeValues, "auto");
    const std::string statusPosition = selectedOption(
        g_state.positionRow, kPositionValues, "bottom-right");
    config.style = style;
    config.orientation = orientation;
    config.theme = theme;
    config.statusPosition = statusPosition;

    if (const PangoFontDescription *description =
            gtk_font_dialog_button_get_font_desc(
                GTK_FONT_DIALOG_BUTTON(g_state.fontButton))) {
        char *text = pango_font_description_to_string(description);
        if (text && *text) {
            config.font = text;
        }
        g_free(text);
    }
    if (const PangoFontDescription *description =
            gtk_font_dialog_button_get_font_desc(
                GTK_FONT_DIALOG_BUTTON(g_state.statusFontButton))) {
        char *text = pango_font_description_to_string(description);
        if (text && *text) {
            config.statusFont = text;
        }
        g_free(text);
    }

    if (adw_switch_row_get_active(ADW_SWITCH_ROW(g_state.accentSwitch))) {
        config.accentColor = rgbaToHex(gtk_color_dialog_button_get_rgba(
            GTK_COLOR_DIALOG_BUTTON(g_state.accentButton)));
    } else {
        config.accentColor.clear();
    }

    config.opacity =
        adw_spin_row_get_value(ADW_SPIN_ROW(g_state.opacityRow)) / 100.0;
    config.cornerRadius = static_cast<int>(
        std::lround(adw_spin_row_get_value(ADW_SPIN_ROW(g_state.cornerRow))));
    config.statusWidth = static_cast<int>(std::lround(
        adw_spin_row_get_value(ADW_SPIN_ROW(g_state.statusWidthRow))));
    config.statusHeight = static_cast<int>(std::lround(
        adw_spin_row_get_value(ADW_SPIN_ROW(g_state.statusHeightRow))));
    config.statusMargin = static_cast<int>(std::lround(
        adw_spin_row_get_value(ADW_SPIN_ROW(g_state.statusMarginRow))));
    config.showStatus =
        adw_switch_row_get_active(ADW_SWITCH_ROW(g_state.showStatusRow));
    config.wheelForPaging =
        adw_switch_row_get_active(ADW_SWITCH_ROW(g_state.wheelRow));

    std::string error;
    if (!keylume::saveConfig(config, &error)) {
        showError("保存失败", error);
        return;
    }
    g_state.config = config;

    AdwToast *toast = adw_toast_new("已保存");
    adw_toast_set_timeout(toast, 2);
    adw_toast_overlay_add_toast(ADW_TOAST_OVERLAY(g_state.toastOverlay),
                                toast);
}

void onWindowDestroy(GtkWidget *, gpointer) {
    g_state.window = nullptr;
    g_state.toastOverlay = nullptr;
}

void activate(GtkApplication *app, gpointer) {
    if (g_state.window) {
        gtk_window_present(GTK_WINDOW(g_state.window));
        return;
    }

    g_state.app = app;
    g_state.config = keylume::loadConfig();
    const Config &config = g_state.config;

    GtkWidget *window = adw_application_window_new(app);
    g_state.window = window;
    gtk_window_set_title(GTK_WINDOW(window), "keylume 设置");
    gtk_window_set_default_size(GTK_WINDOW(window), 560, 780);
    g_signal_connect(window, "destroy", G_CALLBACK(onWindowDestroy), nullptr);

    AdwToolbarView *toolbar = ADW_TOOLBAR_VIEW(adw_toolbar_view_new());
    GtkWidget *headerBar = adw_header_bar_new();
    adw_header_bar_set_title_widget(
        ADW_HEADER_BAR(headerBar),
        adw_window_title_new("keylume 设置", "候选栏外观与状态指示器"));
    GtkWidget *saveButton = gtk_button_new_with_label("保存");
    gtk_widget_add_css_class(saveButton, "suggested-action");
    g_signal_connect(saveButton, "clicked", G_CALLBACK(onSaveClicked), nullptr);
    adw_header_bar_pack_end(ADW_HEADER_BAR(headerBar), saveButton);
    adw_toolbar_view_add_top_bar(toolbar, headerBar);

    GtkWidget *page = adw_preferences_page_new();
    AdwPreferencesPage *preferences = ADW_PREFERENCES_PAGE(page);

    AdwPreferencesGroup *appearance = ADW_PREFERENCES_GROUP(
        adw_preferences_group_new());
    adw_preferences_group_set_title(appearance, "外观");
    adw_preferences_group_set_description(
        appearance, "候选栏由 keylume 直接绘制到 Wayland popup surface。");

    g_state.styleRow = createComboRow(
        "样式", "macOS 为单行圆角候选栏；经典为原有矩形面板。", kStyleLabels,
        kStyleValues, config.style.c_str());
    g_state.orientationRow = createComboRow(
        "候选排布", "输入法引擎指定排布时（例如青简的 layout）以引擎为准。",
        kOrientationLabels, kOrientationValues, config.orientation.c_str());
    g_state.themeRow = createComboRow(
        "主题", nullptr, kThemeLabels, kThemeValues, config.theme.c_str());
    GtkWidget *fontRow = createFontRow(
        "候选字体", "用于候选词与注释，例如 Noto Sans CJK SC 10。",
        config.font.c_str(), &g_state.fontButton);
    GtkWidget *statusFontRow = createFontRow(
        "状态字体", "用于屏幕角落的状态指示器。", config.statusFont.c_str(),
        &g_state.statusFontButton);
    g_state.cornerRow = createSpinRow(
        "圆角半径", nullptr, 0, 40, 1, 0, config.cornerRadius);
    g_state.opacityRow = createSpinRow(
        "不透明度", "仅经典矩形面板生效；macOS 样式固定不透明。", 10, 100, 1,
        0, config.opacity * 100.0);

    g_state.accentSwitch = createSwitchRow(
        "自定义强调色", "关闭时使用内置主题色。",
        !config.accentColor.empty());

    AdwActionRow *accentRow = ADW_ACTION_ROW(adw_action_row_new());
    g_state.accentRow = GTK_WIDGET(accentRow);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(accentRow), "强调色");
    GtkColorDialog *colorDialog = gtk_color_dialog_new();
    gtk_color_dialog_set_title(colorDialog, "选择强调色");
    gtk_color_dialog_set_modal(colorDialog, TRUE);
    gtk_color_dialog_set_with_alpha(colorDialog, FALSE);
    GtkWidget *accentButton = gtk_color_dialog_button_new(colorDialog);
    g_state.accentButton = accentButton;
    GdkRGBA accent = parseAccent(config.accentColor);
    gtk_color_dialog_button_set_rgba(GTK_COLOR_DIALOG_BUTTON(accentButton),
                                     &accent);
    GtkWidget *resetButton =
        gtk_button_new_from_icon_name("edit-clear-symbolic");
    gtk_widget_add_css_class(resetButton, "flat");
    gtk_widget_set_tooltip_text(resetButton, "恢复内置主题色");
    g_signal_connect(resetButton, "clicked", G_CALLBACK(onAccentReset),
                     nullptr);
    GtkWidget *accentBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_append(GTK_BOX(accentBox), accentButton);
    gtk_box_append(GTK_BOX(accentBox), resetButton);
    gtk_widget_set_valign(accentBox, GTK_ALIGN_CENTER);
    adw_action_row_add_suffix(accentRow, accentBox);

    for (GtkWidget *row :
         {g_state.styleRow, g_state.orientationRow, g_state.themeRow, fontRow,
          statusFontRow, g_state.cornerRow, g_state.opacityRow,
          g_state.accentSwitch, g_state.accentRow}) {
        adw_preferences_group_add(appearance, row);
    }
    adw_preferences_page_add(preferences, appearance);

    AdwPreferencesGroup *status = ADW_PREFERENCES_GROUP(
        adw_preferences_group_new());
    adw_preferences_group_set_title(status, "状态指示器");
    adw_preferences_group_set_description(
        status, "固定于屏幕角落的输入法状态浮层，不占用工作区。");

    g_state.showStatusRow =
        createSwitchRow("显示状态指示器", nullptr, config.showStatus);
    g_state.positionRow = createComboRow(
        "位置", nullptr, kPositionLabels, kPositionValues,
        config.statusPosition.c_str());
    g_state.statusWidthRow =
        createSpinRow("宽度", nullptr, 24, 200, 1, 0, config.statusWidth);
    g_state.statusHeightRow =
        createSpinRow("高度", nullptr, 16, 80, 1, 0, config.statusHeight);
    g_state.statusMarginRow =
        createSpinRow("边距", nullptr, 0, 200, 1, 0, config.statusMargin);

    for (GtkWidget *row :
         {g_state.showStatusRow, g_state.positionRow, g_state.statusWidthRow,
          g_state.statusHeightRow, g_state.statusMarginRow}) {
        adw_preferences_group_add(status, row);
    }
    adw_preferences_page_add(preferences, status);

    AdwPreferencesGroup *interaction = ADW_PREFERENCES_GROUP(
        adw_preferences_group_new());
    adw_preferences_group_set_title(interaction, "交互");
    g_state.wheelRow = createSwitchRow(
        "滚轮翻页", "在候选窗上滚动滚轮时前后翻页。", config.wheelForPaging);
    adw_preferences_group_add(interaction, g_state.wheelRow);
    adw_preferences_page_add(preferences, interaction);

    AdwPreferencesGroup *about = ADW_PREFERENCES_GROUP(
        adw_preferences_group_new());
    adw_preferences_group_set_title(about, "配置文件");
    AdwActionRow *configRow = ADW_ACTION_ROW(adw_action_row_new());
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(configRow), "路径");
    adw_action_row_set_subtitle(configRow, keylume::configPath().c_str());
    adw_action_row_set_subtitle_selectable(configRow, TRUE);
    adw_preferences_group_add(about, GTK_WIDGET(configRow));
    adw_preferences_page_add(preferences, about);

    g_signal_connect(g_state.styleRow, "notify::selected",
                     G_CALLBACK(onStyleChanged), nullptr);
    g_signal_connect(g_state.showStatusRow, "notify::active",
                     G_CALLBACK(onShowStatusChanged), nullptr);
    g_signal_connect(g_state.accentSwitch, "notify::active",
                     G_CALLBACK(onAccentSwitchChanged), nullptr);
    onStyleChanged(G_OBJECT(g_state.styleRow), nullptr, nullptr);
    onShowStatusChanged(G_OBJECT(g_state.showStatusRow), nullptr, nullptr);
    gtk_widget_set_visible(g_state.accentRow, !config.accentColor.empty());

    g_state.toastOverlay = adw_toast_overlay_new();
    adw_toast_overlay_set_child(ADW_TOAST_OVERLAY(g_state.toastOverlay), page);
    adw_toolbar_view_set_content(toolbar, g_state.toastOverlay);
    adw_application_window_set_content(ADW_APPLICATION_WINDOW(window),
                                       GTK_WIDGET(toolbar));
    gtk_window_present(GTK_WINDOW(window));
}

} // namespace

int main(int argc, char **argv) {
    gtk_window_set_default_icon_name("keylume");
    AdwApplication *app =
        adw_application_new("io.github.quantulr.Keylume.Settings",
                            G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app, "activate", G_CALLBACK(activate), nullptr);
    int status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return status;
}
