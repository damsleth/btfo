# btfo visual identity

An upright gradient earbud pairs with its exact 180°-rotated solid twin as the “b” in “btfo”, followed by GohuFont Regular 11 “tfo” pixels at 3× on a shared baseline.

| Use | Files |
| --- | --- |
| Primary lockup on light backgrounds | [SVG](btfo.svg) · [transparent PNG](btfo.png) |
| Primary lockup on dark backgrounds | [SVG](btfo-reverse.svg) · [transparent PNG](btfo-reverse.png) |
| Standalone mark | [light background SVG](mark.svg) · [512 px PNG](mark.png) · [dark background SVG](mark-reverse.svg) · [512 px PNG](mark-reverse.png) |
| Terminal | Drawn by `btfo` itself on start, in half-block pixels (`banner()` in [btfo.c](../btfo.c)); colour off with `NO_COLOR` |
| GitHub social preview | [1280 × 640 PNG](github-social.png) · [editable SVG](github-social.svg); upload under **Settings → Social preview** |

## GitHub and the web

For a GitHub README header, use the matching light and dark variants. From the repository root:

```html
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="brand/btfo-reverse.svg">
  <img src="brand/btfo.svg" alt="btfo" width="184" height="64">
</picture>
```

## Presentations

Use the SVG lockup in slides or the transparent PNG if the slide editor needs a raster image. Keep the original aspect ratio. The lockup viewBox is `0 0 92 32`; its PNG is 1104 × 384 (12×). The mark viewBox is `0 0 32 32`; its PNG is 512 × 512 (16×). The mark uses the same 15 × 24 px earbud shapes with a 2 px gap, centred in the square. Export at integer multiples to keep the pixels even.

Color changes once per pixel row, with a brighter palette for dark backgrounds. Every visible pixel is a square subpath; there are no smooth gradients or live text in the SVGs.

The “tfo” letters use Regular 11 glyphs from Hugo Chargois’s GohuFont, released under the WTFPL. The SVGs contain fixed pixel paths and require no font installation. [GohuFont](https://font.gohu.org/)
