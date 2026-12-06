# Fenestal brand kit

**The idea.** Fenestal is a window around a scene that belongs to the caller.
The mark draws exactly that: a rounded cobalt frame (the library: backend,
renderer, frame, overlay) and an orange square set in its corner (your scene,
recorded in `on_record`). Orange always means "the caller's part" and appears
once per composition.

## Colour

| Name   | Hex       | Use |
|--------|-----------|-----|
| Cobalt | `#2B45E0` | The frame. Primary brand colour, wordmark on light grounds, header grounds |
| Orange | `#FF8A3D` | The scene. One element per composition; never body text on white |
| Navy   | `#121A4A` | Dark ground; body text on light grounds |
| White  | `#FFFFFF` | Light ground; the mark's window; text on navy or cobalt |
| Mist   | `#EEF1FF` | Alternative light ground |
| Muted (light) | `#545C8C` | Secondary text on white or mist |
| Muted (dark)  | `#A6AEE0` | Secondary text on navy |

White on cobalt, white on navy, navy on orange and muted text on its own
ground all clear 4.5:1. Orange text on white does not; use it only for shapes.

## Type

- **Ubuntu Sans** (Medium for the wordmark and headlines, Regular for body),
  the face the library bakes into its overlay as Fenestal Glyphs Sans.
- **Ubuntu Sans Mono** for code, API names (`on_record`) and file names.
- The wordmark is always lowercase `fenestal`, Ubuntu Sans Medium, tracking
  −1%. Every logo SVG has its text converted to outlines, so no font is needed
  to use it.

Both families: Ubuntu Font Licence 1.0, <https://github.com/canonical/Ubuntu-Sans-fonts>.

## Logo

| File | When |
|------|------|
| `logo/fenestal-logo-horizontal-*` | Default. README headers, sites, slides |
| `logo/fenestal-logo-stacked-*` | Square or narrow spaces |
| `logo/fenestal-mark-*` | Avatars, favicons, anywhere the name is already present |
| `logo/fenestal-wordmark-*` | Text-only placements |

Colourways: `color` (on white or mist), `color-on-dark` (on navy), `navy`,
and single-colour `mono-cobalt`, `mono-navy`, `mono-white`. In single-colour
versions the scene square is inset so it does not merge with the frame.

- Clear space: half the mark's height on every side.
- Minimum size: mark 16 px (use the hinted icon PNGs below 48 px), horizontal
  logo 96 px wide.
- Don't recolour the scene, rotate the mark, move the scene to another
  corner, or put the colour mark on cobalt (use `mono-white` there).

## Icons

- `icon/app/`: app icons 16 to 1024 px. 16, 24, 32 and 48 are hand-fitted to
  the pixel grid; don't scale the large PNG down for them.
- `icon/windows/fenestal.ico`, `icon/macos/fenestal.icns` (plus the
  1024 px PNG on Apple's icon grid).
- `icon/linux/hicolor/`: drop into `share/icons/` or an AppDir;
  `icon/linux/fenestal.png` is the AppDir root icon the AppImages want.
- `icon/c/fenestal-icon.h`: the app icon's 16 to 256 px PNGs as pixels,
  run-length coded, for a program to hand `fnl_set_icon()`.
- `icon/web/`: `favicon.ico`, `favicon.svg`, `apple-touch-icon.png`,
  `icon-192/512.png`, a maskable icon and `site.webmanifest`.
- `icon/pictograms/`: 16 feature pictograms on a 48 px grid, 3 px rounded
  strokes, in `cobalt`, `navy` and `white` (for dark grounds), as SVG and
  192 px PNG.

## Marketing

| File | Size | Where |
|------|------|-------|
| `github-social-preview` | 1280×640 | Repository settings, Social preview |
| `readme-banner-light` / `-dark` | 1280×320 | Top of README (use `<picture>` with `prefers-color-scheme`) |
| `social-header` | 1500×500 | X, Mastodon, Bluesky header; content kept central |
| `release-card-1.0` | 1200×675 | Release announcement |
| `layer-stack-light` / `-dark` | 1600×900 | Talks, docs, the site: what the library owns |
| `platforms` | 1600×900 | Backends and renderers per operating system |
| `sticker-mark`, `sticker-lockup` | print | Die-cut stickers, white border included |

README banner that follows the reader's theme:

```html
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/brand/readme-banner-dark-1280x320.png">
  <img alt="Fenestal" src="docs/brand/readme-banner-light-1280x320.png">
</picture>
```

## Voice

Plain, exact and short, like the project's own docs. Name what a thing does,
give the number when there is one ("5 backends", "3 renderers"), and leave out
superlatives.

Every file here is made by `tools/mkbrand.c` (HarfBuzz for the type, set
in Ubuntu Sans from `fonts/ubuntu/` and turned to outlines, and
`rsvg-convert` for the PNGs). To rebuild the kit after a change there:

```sh
build/linux/linux-x86_64-v2/release/mkbrand fonts/ubuntu docs/brand
```
