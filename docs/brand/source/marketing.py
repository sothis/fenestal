import sys; sys.path.insert(0, "/home/claude/brand/tools")
from brand import *
O = "/home/claude/brand/out/fenestal-brand/marketing/"
WK, WT = "sans-medium", -0.01
REPO = "github.com/sothis/fenestal"

def T(text, key, size, x, y, fill, tr=0.0, anchor="start"):
    p, w = text_path(text, key, size, x, y, tr, anchor)
    return f'<path d="{p}" fill="{fill}"/>', w
def runs(parts, size, x, y, fill):
    out = []
    for text, key in parts:
        t, w = T(text, key, size * (0.94 if key.startswith("mono") else 1), x, y, fill); out.append(t); x += w
    return "".join(out), x
def lockup(x, y, h, dark=True, measure=False):
    """Mark h tall at (x, y), wordmark beside it."""
    fs = h / 1.25
    fr, tx = (WHITE, WHITE) if dark else (COBALT, COBALT)
    t, w = T("fenestal", WK, fs, x + h + fs*0.36, y + fs*0.995, tx, WT)
    return mark(x, y, h, fr, ORANGE) + t, h + fs*0.36 + w
def wordmark(x, base, fs, fill):
    return T("fenestal", WK, fs, x, base, fill, WT)

ROWS = [("backend",    "window, input, outputs, scale, timing, wake-up", "5 backends"),
        ("renderer",   "device, swapchain, targets, loss recovery",      "3 renderers"),
        ("frame",      "pacing, late latch, render scale, AA modes",     "1 policy"),
        ("your scene", "a command buffer, inside a pass, viewport set",  "per graphics API"),
        ("overlay",    "text, rectangles, strokes, client decorations",  "platform-agnostic")]
def stack(x, y, w, rh, gap, dark=True, detail=True, fs=None):
    fs = fs or rh * 0.36; r = rh * 0.28
    fill = NAVY2 if dark else WHITE
    line = LINE_D if dark else "#CDD4F6"
    name_c = WHITE if dark else NAVY; det_c = MUTED_D if dark else MUTED_L
    out = []
    for i, (name, det, count) in enumerate(ROWS):
        ry = y + i*(rh + gap); mine = name == "your scene"
        if mine:
            out.append(f'<path d="{rr(x, ry, w, rh, r)}" fill="{ORANGE}"/>')
            cx, cy, c = x - rh*0.55, ry + rh/2, rh*0.2
            out.append(f'<path d="M{cx-c*0.6:.1f},{cy-c:.1f} L{cx+c*0.5:.1f},{cy:.1f} L{cx-c*0.6:.1f},{cy+c:.1f}" fill="none" stroke="{ORANGE}" stroke-width="{rh*0.09:.1f}" stroke-linecap="round" stroke-linejoin="round"/>')
        else:
            out.append(f'<path d="{rr(x+0.75, ry+0.75, w-1.5, rh-1.5, r)}" fill="{fill}" stroke="{line}" stroke-width="1.5"/>')
        base = ry + rh/2 + fs*0.36
        t, _ = T(name, "mono-medium", fs, x + rh*0.42, base, NAVY if mine else name_c); out.append(t)
        if detail:
            t, _ = T(det, "mono", fs*0.82, x + rh*0.42 + fs*7.2, base, NAVY if mine else det_c); out.append(t)
        t, _ = T(count, "mono", fs*0.82, x + w - rh*0.42, base, NAVY if mine else det_c, anchor="end"); out.append(t)
    return "".join(out)
def doc(name, W, H, body, bg, x2=False):
    path = O + name + ".svg"; save(path, svg(W, H, body, bg))
    subprocess.run(["rsvg-convert", "-w", str(W), "-o", O + name + ".png", path], check=True)
    if x2: subprocess.run(["rsvg-convert", "-w", str(W*2), "-o", O + name + "@2x.png", path], check=True)

# 1. GitHub social preview: the window itself, bleeding off the corner
b = []
b.append(mark(790, 170, 580, COBALT, ORANGE))
t, _ = wordmark(80, 148, 66, WHITE); b.append(t)
t, _ = T("A window around", "sans-medium", 60, 80, 292, WHITE, -0.01); b.append(t)
t, _ = T("your scene.", "sans-medium", 60, 80, 362, WHITE, -0.01); b.append(t)
t, _ = T("Portable C11. Five backends, three renderers,", "sans", 24, 80, 438, MUTED_D); b.append(t)
t, _ = T("one frame policy. The scene is yours.", "sans", 24, 80, 472, MUTED_D); b.append(t)
t, _ = T(REPO, "mono", 20, 80, 566, MUTED_D); b.append(t)
doc("github-social-preview-1280x640", 1280, 640, "".join(b), NAVY, True)

# 2. README banners
for dark in (True, False):
    b = []
    l, _ = lockup(72, 76, 96, dark); b.append(l)
    sub = MUTED_D if dark else MUTED_L
    t, _ = T("A portable C11 library: a window, a device, a swapchain,", "sans", 22, 72, 236, sub); b.append(t)
    t, _ = T("a render thread and a text overlay, around a scene that is yours.", "sans", 22, 72, 268, sub); b.append(t)
    b.append(stack(840, 42, 368, 40, 9, dark, False, 15))
    doc(f"readme-banner-{'dark' if dark else 'light'}-1280x320", 1280, 320, "".join(b), NAVY if dark else WHITE, True)

# 3. Social header, cobalt, centred (clear of avatar corners)
b = []
_, lw = lockup(0, 0, 96)
l, _ = lockup((1500 - lw)/2, 110, 96); b.append(l)
t, _ = T("A window around your scene.", "sans", 40, 750, 300, WHITE, 0, "middle"); b.append(t)
t, _ = T("Wayland, X11, KMS, Win32, Cocoa. Vulkan, Direct3D 12, Metal.", "mono", 20, 750, 356, "#D3DAFF", 0, "middle"); b.append(t)
doc("social-header-1500x500", 1500, 500, "".join(b), COBALT)

# 4. Release card
b = []
b.append(mark(790, 230, 500, COBALT, ORANGE))
l, _ = lockup(80, 72, 60); b.append(l)
t, _ = T("1.0", "sans-medium", 210, 70, 370, WHITE, -0.03); b.append(t)
t, _ = T("A program built against 1.x builds and runs", "sans", 28, 80, 452, WHITE); b.append(t)
t, _ = T("against every later 1.y, at the source and the binary.", "sans", 28, 80, 492, WHITE); b.append(t)
for i, (lbl, val) in enumerate([("ABI", "FENESTAL_1_0"), ("Headers", "C11, C++11 to C++20"), ("Licence", "MIT")]):
    x = 80 + i*250
    t, _ = T(lbl, "sans-medium", 17, x, 566, ORANGE); b.append(t)
    t, _ = T(val, "mono", 20, x, 596, WHITE); b.append(t)
doc("release-card-1.0-1200x675", 1200, 675, "".join(b), NAVY, True)

# 5. Layer stack explainer
for dark in (True, False):
    fg = WHITE if dark else NAVY; sub = MUTED_D if dark else MUTED_L
    b = []
    l, _ = lockup(120, 84, 52, dark); b.append(l)
    t, _ = T("The library owns the frame.", "sans-medium", 56, 120, 236, fg, -0.01); b.append(t)
    t, _ = runs([("It stops at one place: ", "sans"), ("on_record", "mono"), (", where you record the scene.", "sans")], 24, 120, 286, sub); b.append(t)
    b.append(stack(170, 360, 1310, 76, 18, dark, True, 24))
    doc(f"layer-stack-{'dark' if dark else 'light'}-1600x900", 1600, 900, "".join(b), NAVY if dark else MIST)

# 6. Platforms
b = []
l, _ = lockup(120, 84, 52); b.append(l)
t, _ = T("One build per operating system.", "sans-medium", 56, 120, 236, WHITE, -0.01); b.append(t)
t, _ = T("Every backend and renderer the system has; the program opens the first that works.", "sans", 24, 120, 286, MUTED_D); b.append(t)
OSES = [("Linux", ["Wayland", "X11", "KMS"], ["Vulkan"]), ("FreeBSD", ["Wayland", "X11", "KMS"], ["Vulkan"]),
        ("Windows", ["Win32"], ["Direct3D 12", "Vulkan"]), ("macOS", ["Cocoa"], ["Metal", "Vulkan (MoltenVK)"])]
cw, gx, x0, y0, ch = 320, 24, 120, 360, 440
for i, (osn, bk, rd) in enumerate(OSES):
    x = x0 + i*(cw + gx)
    b.append(f'<path d="{rr(x, y0, cw, ch, 22)}" fill="{COBALT}"/>')
    b.append(f'<path d="{rr(x+10, y0+76, cw-20, ch-86, 14)}" fill="{NAVY2}"/>')
    t, _ = T(osn, "sans-medium", 30, x+30, y0+50, WHITE); b.append(t)
    t, _ = T("Backends", "sans-medium", 17, x+30, y0+124, ORANGE); b.append(t)
    for j, v in enumerate(bk):
        t, _ = T(v, "mono", 22, x+30, y0+160+j*34, WHITE); b.append(t)
    t, _ = T("Renderers", "sans-medium", 17, x+30, y0+300, ORANGE); b.append(t)
    for j, v in enumerate(rd):
        t, _ = T(v, "mono", 22, x+30, y0+336+j*34, WHITE); b.append(t)
doc("platforms-1600x900", 1600, 900, "".join(b), NAVY)

# 7. Stickers (transparent, white die-cut border)
s = (f'<path d="{rr(40,40,1120,1120,340)}" fill="{WHITE}"/>' + mark(100, 100, 1000, COBALT, ORANGE).replace('fill-rule="evenodd"', 'fill-rule="evenodd"'))
u = 1000/52
s = (f'<path d="{rr(40,40,1120,1120,330)}" fill="{WHITE}"/><path d="{rr(100,100,1000,1000,15*u)}" fill="{COBALT}"/>'
     f'<path d="{rr(100+9*u,100+9*u,34*u,34*u,7*u)}" fill="{WHITE}"/><path d="{rr(100+21*u,100+21*u,22*u,22*u,5*u)}" fill="{ORANGE}"/>')
doc("sticker-mark-1200", 1200, 1200, s, None)
_, lw = lockup(0, 0, 200)
W2 = lw + 240
s2 = f'<path d="{rr(20,20,W2-40,400,200)}" fill="{WHITE}"/><path d="{rr(50,50,W2-100,340,170)}" fill="{NAVY}"/>'
l, _ = lockup(120, 120, 200); s2 += l
doc("sticker-lockup", int(W2), 440, s2, None)
print("ok")
