cmake_minimum_required(VERSION 3.20)
project(keylume VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)

include(GNUInstallDirs)

find_package(Fcitx5Core REQUIRED)
find_package(Fcitx5Config REQUIRED)
find_package(Fcitx5Utils REQUIRED)
find_package(Fcitx5ModuleWayland REQUIRED)
find_package(Fcitx5ModuleNotificationItem REQUIRED)
find_package(PkgConfig REQUIRED)

pkg_check_modules(Cairo REQUIRED IMPORTED_TARGET cairo)
pkg_check_modules(Pango REQUIRED IMPORTED_TARGET pangocairo)
pkg_check_modules(WaylandClient REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(Gio REQUIRED IMPORTED_TARGET gio-2.0)
pkg_check_modules(GTK4 REQUIRED IMPORTED_TARGET gtk4)
pkg_check_modules(Adw REQUIRED IMPORTED_TARGET libadwaita-1)

find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)

set(PROTO_DIR "${CMAKE_CURRENT_BINARY_DIR}/protocols")
file(MAKE_DIRECTORY "${PROTO_DIR}")

set(IM_XML "${CMAKE_CURRENT_SOURCE_DIR}/protocols/input-method-unstable-v2.xml")
set(LS_XML "${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-layer-shell-unstable-v1.xml")

# layer-shell 的 get_popup 消息在 wl_interface 中引用了 xdg_popup_interface；
# 即使不调用 get_popup，链接时也必须提供该符号。
pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
if(NOT WAYLAND_PROTOCOLS_DIR)
    set(WAYLAND_PROTOCOLS_DIR "/usr/share/wayland-protocols")
endif()
set(XDG_XML "${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml")
set(VIEWPORTER_XML "${WAYLAND_PROTOCOLS_DIR}/stable/viewporter/viewporter.xml")
set(FRACTIONAL_XML
    "${WAYLAND_PROTOCOLS_DIR}/staging/fractional-scale/fractional-scale-v1.xml")
set(XDG_OUTPUT_XML
    "${WAYLAND_PROTOCOLS_DIR}/unstable/xdg-output/xdg-output-unstable-v1.xml")
if(NOT EXISTS "${XDG_XML}" OR NOT EXISTS "${VIEWPORTER_XML}"
   OR NOT EXISTS "${FRACTIONAL_XML}" OR NOT EXISTS "${XDG_OUTPUT_XML}")
    message(FATAL_ERROR "Required wayland-protocols XML not found under ${WAYLAND_PROTOCOLS_DIR}")
endif()

add_custom_command(
    OUTPUT
        "${PROTO_DIR}/wayland-input-method-unstable-v2-client-protocol.h"
        "${PROTO_DIR}/wayland-input-method-unstable-v2-protocol.c"
    COMMAND "${WAYLAND_SCANNER}" client-header "${IM_XML}"
            "${PROTO_DIR}/wayland-input-method-unstable-v2-client-protocol.h"
    COMMAND "${WAYLAND_SCANNER}" private-code "${IM_XML}"
            "${PROTO_DIR}/wayland-input-method-unstable-v2-protocol.c"
    DEPENDS "${IM_XML}"
    VERBATIM)

add_custom_command(
    OUTPUT
        "${PROTO_DIR}/wlr-layer-shell-unstable-v1-client-protocol.h"
        "${PROTO_DIR}/wlr-layer-shell-unstable-v1-protocol.c"
    COMMAND "${WAYLAND_SCANNER}" client-header "${LS_XML}"
            "${PROTO_DIR}/wlr-layer-shell-unstable-v1-client-protocol.h"
    COMMAND "${WAYLAND_SCANNER}" private-code "${LS_XML}"
            "${PROTO_DIR}/wlr-layer-shell-unstable-v1-protocol.c"
    DEPENDS "${LS_XML}"
    VERBATIM)

add_custom_command(
    OUTPUT
        "${PROTO_DIR}/xdg-shell-client-protocol.h"
        "${PROTO_DIR}/xdg-shell-protocol.c"
    COMMAND "${WAYLAND_SCANNER}" client-header "${XDG_XML}"
            "${PROTO_DIR}/xdg-shell-client-protocol.h"
    COMMAND "${WAYLAND_SCANNER}" private-code "${XDG_XML}"
            "${PROTO_DIR}/xdg-shell-protocol.c"
    DEPENDS "${XDG_XML}"
    VERBATIM)

add_custom_command(
    OUTPUT
        "${PROTO_DIR}/viewporter-client-protocol.h"
        "${PROTO_DIR}/viewporter-protocol.c"
    COMMAND "${WAYLAND_SCANNER}" client-header "${VIEWPORTER_XML}"
            "${PROTO_DIR}/viewporter-client-protocol.h"
    COMMAND "${WAYLAND_SCANNER}" private-code "${VIEWPORTER_XML}"
            "${PROTO_DIR}/viewporter-protocol.c"
    DEPENDS "${VIEWPORTER_XML}"
    VERBATIM)

add_custom_command(
    OUTPUT
        "${PROTO_DIR}/fractional-scale-v1-client-protocol.h"
        "${PROTO_DIR}/fractional-scale-v1-protocol.c"
    COMMAND "${WAYLAND_SCANNER}" client-header "${FRACTIONAL_XML}"
            "${PROTO_DIR}/fractional-scale-v1-client-protocol.h"
    COMMAND "${WAYLAND_SCANNER}" private-code "${FRACTIONAL_XML}"
            "${PROTO_DIR}/fractional-scale-v1-protocol.c"
    DEPENDS "${FRACTIONAL_XML}"
    VERBATIM)

add_custom_command(
    OUTPUT
        "${PROTO_DIR}/xdg-output-unstable-v1-client-protocol.h"
        "${PROTO_DIR}/xdg-output-unstable-v1-protocol.c"
    COMMAND "${WAYLAND_SCANNER}" client-header "${XDG_OUTPUT_XML}"
            "${PROTO_DIR}/xdg-output-unstable-v1-client-protocol.h"
    COMMAND "${WAYLAND_SCANNER}" private-code "${XDG_OUTPUT_XML}"
            "${PROTO_DIR}/xdg-output-unstable-v1-protocol.c"
    DEPENDS "${XDG_OUTPUT_XML}"
    VERBATIM)

add_library(keylume MODULE
    src/addon.cpp
    src/config.cpp
    src/keylume.cpp
    src/theme.cpp
    src/wayland.cpp
    "${PROTO_DIR}/wayland-input-method-unstable-v2-protocol.c"
    "${PROTO_DIR}/wlr-layer-shell-unstable-v1-protocol.c"
    "${PROTO_DIR}/xdg-shell-protocol.c"
    "${PROTO_DIR}/viewporter-protocol.c"
    "${PROTO_DIR}/fractional-scale-v1-protocol.c"
    "${PROTO_DIR}/xdg-output-unstable-v1-protocol.c"
)

target_include_directories(keylume PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${PROTO_DIR}")

target_link_libraries(keylume PRIVATE
    Fcitx5::Core
    Fcitx5::Config
    Fcitx5::Utils
    Fcitx5::Module::Wayland
    Fcitx5::Module::NotificationItem
    PkgConfig::Cairo
    PkgConfig::Pango
    PkgConfig::WaylandClient
    PkgConfig::Gio
    m)

target_compile_options(keylume PRIVATE -Wall -Wextra)
target_compile_definitions(keylume PRIVATE
    KEYLUME_THEME_DIR="${CMAKE_INSTALL_FULL_DATADIR}/keylume/themes")

add_executable(keylume-settings
    src/settings.cpp
    src/config.cpp
)
target_include_directories(keylume-settings PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(keylume-settings PRIVATE
    PkgConfig::GTK4
    PkgConfig::Adw)
target_compile_options(keylume-settings PRIVATE -Wall -Wextra)

install(TARGETS keylume
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}/fcitx5")
install(TARGETS keylume-settings
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(FILES data/keylume.conf
        DESTINATION "${CMAKE_INSTALL_DATADIR}/fcitx5/addon")
install(FILES data/io.github.quantulr.Keylume.Settings.desktop
        DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
install(FILES data/keylume.svg
        DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps")
install(DIRECTORY data/themes
        DESTINATION "${CMAKE_INSTALL_DATADIR}/keylume")
