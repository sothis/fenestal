import sys, json, shutil; sys.path.insert(0, "/home/claude/brand/tools")
from brand import *
from PIL import Image
O = "/home/claude/brand/out/fenestal-brand/icon/"
# Hand-hinted small sizes: (outer r, hole inset, hole r, scene start, scene r)
HINT = {16: (4, 3, 2, 7, 1.5), 24: (7, 4, 3, 10, 2), 32: (9, 6, 4, 13, 3), 48: (14, 8, 6, 19, 4)}
def icon_svg(N, window=WHITE, frame=COBALT, scene=ORANGE, margin=None):
    if N in HINT and margin is None:
        R, i, hr, s0, sr = HINT[N]
        body = (f'<path d="{rr(0,0,N,N,R)}" fill="{frame}"/><path d="{rr(i,i,N-2*i,N-2*i,hr)}" fill="{window}"/>'
                f'<path d="{rr(s0,s0,N-i-s0,N-i-s0,sr)}" fill="{scene}"/>')
    else:
        m = N/16 if margin is None else margin
        u = (N - 2*m) / 52
        body = (f'<path d="{rr(m,m,52*u,52*u,15*u)}" fill="{frame}"/><path d="{rr(m+9*u,m+9*u,34*u,34*u,7*u)}" fill="{window}"/>'
                f'<path d="{rr(m+21*u,m+21*u,22*u,22*u,5*u)}" fill="{scene}"/>')
    return svg(N, N, body)
def render(t, path):
    open("/tmp/_i.svg", "w").write(t); subprocess.run(["rsvg-convert", "-o", path, "/tmp/_i.svg"], check=True)

os.makedirs(O + "app", exist_ok=True)
for n in [16, 24, 32, 48, 64, 128, 256, 512, 1024]:
    render(icon_svg(n), O + f"app/fenestal-icon-{n}.png")
save(O + "app/fenestal-icon.svg", icon_svg(1024))
# Windows
os.makedirs(O + "windows", exist_ok=True)
imgs = [Image.open(O + f"app/fenestal-icon-{n}.png") for n in [16, 24, 32, 48, 64, 128, 256]]
imgs[-1].save(O + "windows/fenestal.ico", sizes=[(i.width, i.height) for i in imgs], append_images=imgs[:-1])
# macOS: Apple's grid, 824 body in 1024, soft shadow
os.makedirs(O + "macos", exist_ok=True)
u = 824/52
mac = (f'<svg xmlns="http://www.w3.org/2000/svg" width="1024" height="1024" viewBox="0 0 1024 1024"><defs>'
       f'<filter id="s" x="-20%" y="-20%" width="140%" height="140%"><feDropShadow dx="0" dy="12" stdDeviation="14" flood-color="#000" flood-opacity="0.28"/></filter></defs>'
       f'<path d="{rr(100,100,824,824,185)}" fill="{COBALT}" filter="url(#s)"/>'
       f'<path d="{rr(100+9*u,100+9*u,34*u,34*u,7*u)}" fill="{WHITE}"/><path d="{rr(100+21*u,100+21*u,22*u,22*u,5*u)}" fill="{ORANGE}"/></svg>')
save(O + "macos/fenestal-macos.svg", mac, [1024]); os.rename(O + "macos/fenestal-macos.png", O + "macos/fenestal-macos-1024.png")
Image.open(O + "macos/fenestal-macos-1024.png").save(O + "macos/fenestal.icns")
# Linux hicolor (AppImage, .desktop)
for n in [16, 24, 32, 48, 64, 128, 256, 512]:
    d = O + f"linux/hicolor/{n}x{n}/apps/"; os.makedirs(d, exist_ok=True); shutil.copy(O + f"app/fenestal-icon-{n}.png", d + "fenestal.png")
d = O + "linux/hicolor/scalable/apps/"; os.makedirs(d, exist_ok=True); shutil.copy(O + "app/fenestal-icon.svg", d + "fenestal.svg")
shutil.copy(O + "app/fenestal-icon-256.png", O + "linux/fenestal.png")
# Web
W = O + "web/"; os.makedirs(W, exist_ok=True)
Image.open(O + "app/fenestal-icon-48.png").save(W + "favicon.ico", sizes=[(16,16),(32,32),(48,48)],
    append_images=[Image.open(O + f"app/fenestal-icon-{n}.png") for n in (16, 32)])
save(W + "favicon.svg", icon_svg(64, margin=0))
render(svg(180, 180, f'<rect width="180" height="180" fill="{COBALT}"/>' + f'<path d="{rr(36,36,108,108,22)}" fill="{WHITE}"/><path d="{rr(84,84,60,60,14)}" fill="{ORANGE}"/>'), W + "apple-touch-icon.png")
render(icon_svg(192), W + "icon-192.png"); render(icon_svg(512), W + "icon-512.png")
render(svg(512, 512, f'<rect width="512" height="512" fill="{COBALT}"/><path d="{rr(128,128,256,256,52)}" fill="{WHITE}"/><path d="{rr(240,240,144,144,34)}" fill="{ORANGE}"/>'), W + "icon-maskable-512.png")
json.dump({"name": "Fenestal", "short_name": "Fenestal", "icons": [
    {"src": "icon-192.png", "sizes": "192x192", "type": "image/png"},
    {"src": "icon-512.png", "sizes": "512x512", "type": "image/png"},
    {"src": "icon-maskable-512.png", "sizes": "512x512", "type": "image/png", "purpose": "maskable"}],
  "theme_color": COBALT, "background_color": WHITE, "display": "standalone"}, open(W + "site.webmanifest", "w"), indent=2)
print("ok")
