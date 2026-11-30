# Arch Linux 打包

本地打包流程（不依赖 CMake，使用仓库自带的 `scripts/build-dev.sh`）：

```bash
cd packaging/arch
./make-source.sh
updpkgsums
makepkg -f
```

产物：`keylume-<pkgver>-<pkgrel>-x86_64.pkg.tar.zst`。

安装：

```bash
sudo pacman -U keylume-*.pkg.tar.zst
```

安装后的文件：

```
/usr/lib/fcitx5/libkeylume.so
/usr/bin/keylume-settings
/usr/share/fcitx5/addon/keylume.conf
/usr/share/applications/io.github.quantulr.Keylume.Settings.desktop
/usr/share/icons/hicolor/scalable/apps/keylume.svg
/usr/share/doc/keylume/
```

运行 `keylume-settings` 或从桌面菜单打开“keylume 设置”。保存后 addon
通过 inotify 自动重载，不需要重启 fcitx5。

`data/keylume.conf` 中 `UIPriority=100`，高于 classicui 和 kimpanel；
安装后重启 fcitx5 即会自动选用 keylume。回滚：

```bash
fcitx5 -r -u classicui
```

修改源码后必须重新执行 `./make-source.sh && updpkgsums`，否则 tarball
校验和不会更新。
