"""Shared brand helpers: palette, text->path via HarfBuzz + fontTools, mark geometry."""
import uharfbuzz as hb
from fontTools.ttLib import TTFont
from fontTools.pens.svgPathPen import SVGPathPen
from fontTools.pens.transformPen import TransformPen
import os, subprocess

FD = "/home/claude/fonts/Ubuntu-Sans-fonts/fonts/ttf/"
MD = "/home/claude/fonts/Ubuntu-Sans-Mono-fonts/fonts/ttf/"
FONTS = {
    "sans": FD + "UbuntuSans-Regular.ttf",
    "sans-light": FD + "UbuntuSans-Light.ttf",
    "sans-medium": FD + "UbuntuSans-Medium.ttf",
    "sans-semibold": FD + "UbuntuSans-SemiBold.ttf",
    "sans-bold": FD + "UbuntuSans-Bold.ttf",
    "mono": MD + "UbuntuSansMono-Regular.ttf",
    "mono-medium": MD + "UbuntuSansMono-Medium.ttf",
}

# Palette (direction B, Aperture)
COBALT = "#2B45E0"   # the frame: primary brand colour
ORANGE = "#FF8A3D"   # the scene: the caller's part, used once per composition
NAVY   = "#121A4A"   # dark ground, body text on light
WHITE  = "#FFFFFF"
MIST   = "#EEF1FF"   # light ground
MUTED_L = "#545C8C"  # secondary text on white/mist
MUTED_D = "#A6AEE0"  # secondary text on navy
NAVY2  = "#1C2660"   # raised surface on navy
LINE_D = "#2E3A80"   # hairline on navy
# legacy names used by older helpers
INK, GLASS, AMBER, MULL, MULL_D = NAVY, MIST, ORANGE, MUTED_D, MUTED_L

_cache = {}
def _font(key):
    if key not in _cache:
        path = FONTS[key]
        blob = hb.Blob.from_file_path(path)
        face = hb.Face(blob)
        f = hb.Font(face)
        tt = TTFont(path)
        _cache[key] = (f, tt, tt["head"].unitsPerEm)
    return _cache[key]

def text_path(text, key="sans", size=48, x=0, y=0, tracking=0.0, anchor="start"):
    """Return (svg path d, advance width px). tracking in em."""
    f, tt, upm = _font(key)
    buf = hb.Buffer(); buf.add_str(text); buf.guess_segment_properties()
    hb.shape(f, buf, {"kern": True, "liga": True})
    gs = tt.getGlyphSet(); order = tt.getGlyphOrder()
    s = size / upm
    pen = SVGPathPen(gs)
    pos = 0
    n = len(buf.glyph_infos)
    items = []
    for i, (info, p) in enumerate(zip(buf.glyph_infos, buf.glyph_positions)):
        items.append((order[info.codepoint], pos + p.x_offset, p.y_offset))
        pos += p.x_advance + (tracking * upm if i < n - 1 else 0)
    width = pos * s
    ox = x - (width if anchor == "end" else width / 2 if anchor == "middle" else 0)
    for name, gx, gy in items:
        tp = TransformPen(pen, (s, 0, 0, -s, ox + gx * s, y - gy * s))
        gs[name].draw(tp)
    return pen.getCommands(), width

def svg(w, h, body, bg=None):
    r = f'<rect width="{w}" height="{h}" fill="{bg}"/>' if bg else ""
    return f'<svg xmlns="http://www.w3.org/2000/svg" width="{w}" height="{h}" viewBox="0 0 {w} {h}">{r}{body}</svg>'

def save(path, content, png_widths=()):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    open(path, "w").write(content)
    outs = []
    for w in png_widths:
        out = path[:-4] + (f"-{w}.png" if len(png_widths) > 1 else ".png")
        subprocess.run(["rsvg-convert", "-w", str(w), "-o", out, path], check=True)
        outs.append(out)
    return outs

# ---------- The mark: Aperture ----------
# A rounded frame (the library) around a smaller rounded square (your scene),
# set in the frame's lower-right corner. Proportions on a 52-unit body.
def rr(x, y, w, h, r):
    return (f"M{x+r:.3f},{y:.3f} H{x+w-r:.3f} A{r:.3f},{r:.3f} 0 0 1 {x+w:.3f},{y+r:.3f} "
            f"V{y+h-r:.3f} A{r:.3f},{r:.3f} 0 0 1 {x+w-r:.3f},{y+h:.3f} H{x+r:.3f} "
            f"A{r:.3f},{r:.3f} 0 0 1 {x:.3f},{y+h-r:.3f} V{y+r:.3f} A{r:.3f},{r:.3f} 0 0 1 {x+r:.3f},{y:.3f} Z")

def mark(x=0, y=0, size=52, frame=COBALT, scene=ORANGE, gap=None):
    """The mark filling a size x size box exactly; the window is cut out (transparent)."""
    u = size / 52
    outer = rr(x, y, 52*u, 52*u, 15*u)
    hole  = rr(x+9*u, y+9*u, 34*u, 34*u, 7*u)
    if gap is None: gap = (scene == frame)   # one-colour marks keep the scene apart
    sc    = rr(x+21*u, y+21*u, 18.5*u, 18.5*u, 4*u) if gap else rr(x+21*u, y+21*u, 22*u, 22*u, 5*u)
    return f'<path d="{outer} {hole}" fill="{frame}" fill-rule="evenodd"/><path d="{sc}" fill="{scene}"/>'
