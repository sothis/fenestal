import sys; sys.path.insert(0, "/home/claude/brand/tools")
from brand import *
O = "/home/claude/brand/out/fenestal-brand/logo/"
WK, WT = "sans-medium", -0.01
WAYS = {  # frame, scene, wordmark
  "color":        (COBALT, ORANGE, COBALT),
  "color-on-dark":(WHITE,  ORANGE, WHITE),
  "navy":         (NAVY,   ORANGE, NAVY),
  "mono-cobalt":  (COBALT, COBALT, COBALT),
  "mono-navy":    (NAVY,   NAVY,   NAVY),
  "mono-white":   (WHITE,  WHITE,  WHITE),
}
def lockup_h(way, fs=200):
    f, sc, t = WAYS[way]
    m = fs * 1.25; base = fs * 0.995
    gap = fs * 0.36
    p, w = text_path("fenestal", WK, fs, m + gap, base, WT)
    return mark(0, 0, m, f, sc) + f'<path d="{p}" fill="{t}"/>', m + gap + w, m
def lockup_v(way, fs=200):
    f, sc, t = WAYS[way]
    _, ww = text_path("fenestal", WK, fs, 0, 0, WT)
    m = fs * 1.6; W = max(ww, m)
    base = m + fs*0.34 + fs*0.74
    p, _ = text_path("fenestal", WK, fs, (W-ww)/2, base, WT)
    return mark((W-m)/2, 0, m, f, sc) + f'<path d="{p}" fill="{t}"/>', W, base + fs*0.02
def wordmark(way, fs=200):
    p, w = text_path("fenestal", WK, fs, 0, fs*0.742, WT)
    return f'<path d="{p}" fill="{WAYS[way][2]}"/>', w, fs*0.742 + fs*0.02
def emit(name, body, W, H, way, widths):
    path = O + f"{name}-{way}.svg"
    save(path, f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W:.2f} {H:.2f}" width="{W:.0f}" height="{H:.0f}">{body}</svg>')
    os.makedirs(O + "png", exist_ok=True)
    for w in widths:
        subprocess.run(["rsvg-convert", "-w", str(w), "-o", O + f"png/{name}-{way}-{w}.png", path], check=True)
for way in WAYS:
    f, sc, _ = WAYS[way]
    emit("fenestal-mark", mark(0, 0, 512, f, sc), 512, 512, way, [256, 1024])
    emit("fenestal-logo-horizontal", *lockup_h(way), way, [800, 2400])
    emit("fenestal-logo-stacked", *lockup_v(way), way, [600, 1800])
    emit("fenestal-wordmark", *wordmark(way), way, [800, 2400])
print("ok")
