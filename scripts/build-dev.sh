#!/usr/bin/env bash
# 无 CMake 环境下的开发构建脚本。
# 依赖：gcc/g++、wayland-scanner、pkg-config、cairo/pango/gio 开发包。
set -euo pipefail

ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
BUILD="$ROOT/build"
PROTO="$BUILD/protocols"
OBJ="$BUILD/obj"
mkdir -p "$PROTO" "$OBJ"

WAYLAND_SCANNER=${WAYLAND_SCANNER:-wayland-scanner}
CC=${CC:-cc}
CXX=${CXX:-c++}

gen() {
    local xml=$1
    local name=$2
    "$WAYLAND_SCANNER" client-header "$xml" "$PROTO/$name-client-protocol.h"
    "$WAYLAND_SCANNER" private-code "$xml" "$PROTO/$name-protocol.c"
}

gen "$ROOT/protocols/input-method-unstable-v2.xml" \
    wayland-input-method-unstable-v2
gen "$ROOT/protocols/wlr-layer-shell-unstable-v1.xml" \
    wlr-layer-shell-unstable-v1

# layer-shell 的 get_popup 消息在 wl_interface 中引用了 xdg_popup_interface。
# 即使不调用 get_popup，ELF 加载时也需要解析该符号，因此一并生成 xdg-shell。
WAYLAND_PROTOCOLS_DIR=$(pkg-config --variable=pkgdatadir wayland-protocols)
XDG_XML="$WAYLAND_PROTOCOLS_DIR/stable/xdg-shell/xdg-shell.xml"
gen "$XDG_XML" xdg-shell
VIEWPORTER_XML="$WAYLAND_PROTOCOLS_DIR/stable/viewporter/viewporter.xml"
FRACTIONAL_XML="$WAYLAND_PROTOCOLS_DIR/staging/fractional-scale/fractional-scale-v1.xml"
XDG_OUTPUT_XML="$WAYLAND_PROTOCOLS_DIR/unstable/xdg-output/xdg-output-unstable-v1.xml"
gen "$VIEWPORTER_XML" viewporter
gen "$FRACTIONAL_XML" fractional-scale-v1
gen "$XDG_OUTPUT_XML" xdg-output-unstable-v1

PKGS=(Fcitx5Core Fcitx5Config Fcitx5Utils cairo pangocairo wayland-client gio-2.0)
CFLAGS=$(pkg-config --cflags "${PKGS[@]}")
LIBS=$(pkg-config --libs "${PKGS[@]}")

INCLUDES=(
    "-I$ROOT/src"
    "-I$PROTO"
    "-I/usr/include/Fcitx5/Module/fcitx-module/wayland"
    "-I/usr/include/Fcitx5/Module/fcitx-module/notificationitem"
)
THEME_DIR=${KEYLUME_THEME_DIR:-"$ROOT/data/themes"}
THEME_DEFINE="-DKEYLUME_THEME_DIR=\"$THEME_DIR\""

"$CC" -std=c11 -O2 -fPIC $CFLAGS "${INCLUDES[@]}" \
    -c "$PROTO/wayland-input-method-unstable-v2-protocol.c" \
    -o "$OBJ/im-proto.o"
"$CC" -std=c11 -O2 -fPIC $CFLAGS "${INCLUDES[@]}" \
    -c "$PROTO/wlr-layer-shell-unstable-v1-protocol.c" \
    -o "$OBJ/layer-proto.o"
"$CC" -std=c11 -O2 -fPIC $CFLAGS "${INCLUDES[@]}" \
    -c "$PROTO/xdg-shell-protocol.c" \
    -o "$OBJ/xdg-proto.o"
"$CC" -std=c11 -O2 -fPIC $CFLAGS "${INCLUDES[@]}" \
    -c "$PROTO/viewporter-protocol.c" \
    -o "$OBJ/viewporter.o"
"$CC" -std=c11 -O2 -fPIC $CFLAGS "${INCLUDES[@]}" \
    -c "$PROTO/fractional-scale-v1-protocol.c" \
    -o "$OBJ/fractional-scale-v1.o"
"$CC" -std=c11 -O2 -fPIC $CFLAGS "${INCLUDES[@]}" \
    -c "$PROTO/xdg-output-unstable-v1-protocol.c" \
    -o "$OBJ/xdg-output.o"

for src in addon config theme wayland keylume; do
    "$CXX" -std=c++20 -O2 -fPIC -Wall -Wextra $CFLAGS "${INCLUDES[@]}" \
        "$THEME_DEFINE" -c "$ROOT/src/$src.cpp" -o "$OBJ/$src.o"
done

"$CXX" -shared -o "$BUILD/libkeylume.so" "$OBJ"/*.o $LIBS -lm
echo "built: $BUILD/libkeylume.so"

GTK_CFLAGS=$(pkg-config --cflags gtk4 libadwaita-1)
GTK_LIBS=$(pkg-config --libs gtk4 libadwaita-1)
"$CXX" -std=c++20 -O2 -Wall -Wextra -I"$ROOT/src" $GTK_CFLAGS \
    "$ROOT/src/settings.cpp" "$ROOT/src/config.cpp" \
    -o "$BUILD/keylume-settings" $GTK_LIBS
echo "built: $BUILD/keylume-settings"
