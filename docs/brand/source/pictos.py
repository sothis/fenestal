import sys; sys.path.insert(0, "/home/claude/brand/tools")
from brand import *
O = "/home/claude/brand/out/fenestal-brand/icon/pictograms/"
SW = 3
def P(d, c="INK", w=SW, fill="none"):
    return f'<path d="{d}" fill="{fill}" stroke="{c}" stroke-width="{w}" stroke-linecap="round" stroke-linejoin="round"/>'
def F(d, c="INK"): return f'<path d="{d}" fill="{c}"/>'
def Rf(x, y, w, h, c="INK"): return f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{min(2.5, w/2, h/2)}" fill="{c}"/>'
def Rs(x, y, w, h, c="INK", sw=SW): return f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{min(5, w/4)}" fill="none" stroke="{c}" stroke-width="{sw}"/>'
A = "AMB"
def Win(x, y, w, h, tb, c="INK", tbc=None, r=6, fill=None):
    """A window: rounded outline, titlebar filled with rounded top corners."""
    tbc = tbc or c
    bg = f'<rect x="{x+1.5}" y="{y+1.5}" width="{w-3}" height="{h-3}" rx="{r-1.5}" fill="{fill}"/>' if fill else ""
    bar = f'<path d="M{x},{y+tb} V{y+r} A{r},{r} 0 0 1 {x+r},{y} H{x+w-r} A{r},{r} 0 0 1 {x+w},{y+r} V{y+tb} Z" fill="{tbc}"/>'
    out = f'<rect x="{x+1.5}" y="{y+1.5}" width="{w-3}" height="{h-3}" rx="{r-1.5}" fill="none" stroke="{c}" stroke-width="3"/>'
    return bg + bar + out
ICONS = {
 # window: the library's frame with its titlebar
 "window": Win(6,6,36,36,10) + '<circle cx="31.5" cy="11" r="1.6" fill="BG"/><circle cx="36.5" cy="11" r="1.6" fill="BG"/>'.replace('"BG"','"BG"'),
 # backends: five windows of the build, one chosen
 "backends": Win(4,7,19,16,6,r=4) + Win(25,7,19,16,6,r=4) + Win(4,25,19,16,6,r=4) + Win(25,25,19,16,6,A,r=4),
 # renderer / GPU
 "gpu": Rs(13.5,13.5,21,21) + Rf(19,19,10,10,A) + "".join(P(f"M{x},6 V10")+P(f"M{x},38 V42")+P(f"M6,{x} H10")+P(f"M38,{x} H42") for x in (19,24,29)),
 # swapchain: images in rotation
 "swapchain": Rs(18,6,24,18,"MUL",2) + Rf(12,12,26,20,"BG") + Rs(13,13,24,18,"MUL",2) + Win(5,19,28,23,8,"INK",A,fill="BG"),
 # render thread: a thread with frames, the current one amber
 "render-thread": P("M4,24 H44") + "".join(P(f"M{x},18 V30") for x in (10,20,30,40)) + Rf(21.5,20,7,8,A),
 # frame pacing: evenly spaced presents
 "frame-pacing": "".join(Rf(x,14,4,20, A if x==26 else "INK") for x in (8,17,26,35)) + P("M4,40 H44", "MUL", 2),
 # late latch: input sampled as late as the frame allows
 "late-latch": P("M6,30 H42") + P("M6,24 V36") + P("M42,24 V36") + F("M34,12 L40,12 L37,20 Z", A) + P("M37,20 V30", A, 2),
 # text overlay: lines of text over the scene
 "overlay": Rs(7.5,7.5,33,33) + Rf(13,14,16,3) + Rf(13,21,22,3) + Rf(13,28,12,3) + Rf(27,27,3,9,A),
 # your scene: the stack, your row in the middle
 "your-scene": Rf(14,5,28,5) + Rf(14,13,28,5) + Rf(14,21,28,6,A) + Rf(14,30,28,5) + Rf(14,38,28,5) + P("M5,20 L10,24 L5,28", A, 2.5),
 # antialiasing: stairs vs the edge
 "antialiasing": F("M6,42 V36 H12 V30 H18 V24 H24 V18 H30 V12 H36 V6 H42 V42 Z") + P("M6,36 L36,6", A, 2.5),
 # device-loss recovery
 "recovery": P("M37,15 A15,15 0 1 0 39,27", "INK") + F("M32,8 L41,8 L41,17 Z") + Rf(19,19,10,10,A),
 # bare display (KMS): the window is the whole output
 "bare-display": Rf(5,7,38,26,A) + Rs(5.5,7.5,37,25) + P("M24,33 V40") + P("M16,41.5 H32"),
 # agent / MCP: a socket an agent drives the window through
 "agent": Win(6,6,36,36,9) + P("M16,30 L22,24 L16,18", A, 3) + Rf(25,29,8,3),
 # multi-GPU move
 "gpu-move": Rs(4.5,16.5,13,13) + Rf(8,20,6,6) + Rs(31,17,12,12,"MUL",2) + Rf(34,20,6,6,"MUL") + P("M21,23 H25", A) + F("M24,18 L30,23 L24,28 Z", A),
 # one build per operating system
 "one-build": Rf(10,6,28,8) + Rf(10,20,28,8,A) + Rf(10,34,28,8) + P("M6,10 V38", "MUL", 2) + P("M42,10 V38", "MUL", 2),
 # portable C11 header
 "header": F("M10,6 H30 L38,14 V42 H10 Z", "none") + P("M11.5,7.5 H29.5 L36.5,14.5 V40.5 H11.5 Z") + Rf(17,22,14,3) + Rf(17,28,14,3) + Rf(17,34,8,3,A),
}
THEMES = {"cobalt": dict(INK=COBALT, AMB=ORANGE, MUL="#A3B0F5", BG=WHITE), "navy": dict(INK=NAVY, AMB=ORANGE, MUL="#9AA1C6", BG=WHITE), "white": dict(INK=WHITE, AMB=ORANGE, MUL="#5D6AB8", BG=NAVY)}
def paint(body, th):
    t = THEMES[th]
    for k in ("INK", "AMB", "MUL", "BG"):
        body = body.replace(f'"{k}"', f'"{t[k]}"')
    return body
for th in THEMES:
    for name, body in ICONS.items():
        save(O + f"{th}/{name}.svg", svg(48, 48, paint(body, th)))
        subprocess.run(["rsvg-convert", "-w", "192", "-o", O + f"{th}/png/{name}-192.png" if os.makedirs(O+f"{th}/png", exist_ok=True) is None else "", O + f"{th}/{name}.svg"], check=True)
# review sheet with labels
cells = []
for i, (name, body) in enumerate(ICONS.items()):
    x = (i % 8) * 150; y = (i // 8) * 300
    cells.append(f'<g transform="translate({x+27},{y+20}) scale(2)">{paint(body,"cobalt")}</g>')
    cells.append(f'<rect x="{x}" y="{y+150}" width="150" height="150" fill="{NAVY}"/><g transform="translate({x+27},{y+170}) scale(2)">{paint(body,"white")}</g>')
    p,_ = text_path(name, "mono", 13, x+75, y+135, anchor="middle"); cells.append(f'<path d="{p}" fill="{MULL_D}"/>')
    for k, s in enumerate((48, 24)):
        pass
save("/home/claude/brand/work/pictos.svg", svg(1200, 600, "".join(cells), WHITE), [1200])
# small-size check: 24px rendering
small = "".join(f'<g transform="translate({10+i*36},6) scale(0.5)">{paint(b,"cobalt")}</g>' for i,b in enumerate(ICONS.values()))
save("/home/claude/brand/work/pictos24.svg", svg(600, 36, small, WHITE), [600])
