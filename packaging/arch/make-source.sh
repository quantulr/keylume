#!/usr/bin/env bash
# 从当前仓库的 HEAD 生成 PKGBUILD 使用的源码 tarball。
set -euo pipefail

HERE=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd -- "$HERE/../.." && pwd)
PKGVER=$(sed -n 's/^pkgver=//p' "$HERE/PKGBUILD" | head -n 1)

if [[ -z "$PKGVER" ]]; then
    echo "无法从 PKGBUILD 读取 pkgver" >&2
    exit 1
fi

git -C "$ROOT" archive \
    --format=tar.gz \
    --prefix="keylume-$PKGVER/" \
    -o "$HERE/keylume-$PKGVER.tar.gz" \
    HEAD -- \
    .gitignore CMakeLists.txt README.md data docs protocols scripts src

echo "generated: $HERE/keylume-$PKGVER.tar.gz"
echo "run: cd $HERE && updpkgsums"
