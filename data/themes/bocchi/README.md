# 波奇酱主题素材

本目录的配色、布局和素材来自青简官方仓库的
`qingjian-themes/examples/bocchi`，用于 keylume 的内置 `bocchi` 主题。

- `source/theme.json`、`source/*.svg`：GPL-3.0-or-later。
- `images/*.png` 中的人物、音箱等素材：二次创作形象的权利归原作者与
  Aniplex，不随 GPL 授出；详见 `source/README.md` 的「素材」一节。
- `images/*.png` 中的 SVG 转 PNG 文件由本仓库用 `rsvg-convert` 生成，
  仅用于运行时由 Cairo 加载，不改变原素材的授权。

keylume 还原了配色、双层边框、奶油渐变、横排/竖排的两行候选和主要装饰；
人物图的动画、青简状态栏的分格布局和页码按钮没有完整实现。
