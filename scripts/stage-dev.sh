#!/usr/bin/env bash
# 把构建产物放进 build/stage，便于通过 FCITX_ADDON_DIRS / FCITX_DATA_DIRS
# 在不安装到 /usr 的情况下测试。
set -euo pipefail

ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
STAGE="$ROOT/build/stage"

if [[ ! -f "$ROOT/build/libkeylume.so" ]]; then
    echo "先运行 scripts/build-dev.sh" >&2
    exit 1
fi

mkdir -p "$STAGE/lib/fcitx5" "$STAGE/share/fcitx5/addon"
cp "$ROOT/build/libkeylume.so" "$STAGE/lib/fcitx5/"
cp "$ROOT/data/keylume.conf" "$STAGE/share/fcitx5/addon/"

cat <<EOF
staged at: $STAGE

测试启动（会替换当前 fcitx5，需要新的终端窗口）：
  FCITX_ADDON_DIRS="$STAGE/lib/fcitx5:/usr/lib/fcitx5" \\
  FCITX_DATA_DIRS="$STAGE/share/fcitx5:/usr/share/fcitx5" \\
  fcitx5 -r -u keylume -D

回滚：
  fcitx5 -r -u classicui -D
EOF
