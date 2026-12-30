"""Fake app icons and Stremio artwork for the native preview harness."""
import sys, os
from PIL import Image, ImageDraw, ImageFont, ImageFilter

out = sys.argv[1]
os.makedirs(out, exist_ok=True)
font = ImageFont.truetype(sys.argv[2], 120)
APPS = [("netflix", "Netflix", (229, 9, 20), "N"), ("youtube.leanback.v4", "YouTube", (255, 0, 0), "▶"),
        ("stremio", "Stremio", (123, 91, 245), "S"), ("prime", "Prime Video", (0, 168, 225), "p"),
        ("disney", "Disney+", (17, 60, 207), "D+"), ("plex", "Plex", (229, 160, 13), "›"),
        ("spotify", "Spotify - Music and Podcasts", (30, 215, 96), "♪"), ("twitch", "Twitch", (145, 70, 255), "t"),
        ("com.webos.app.hdmi1", "HDMI 1", (58, 58, 64), "1"), ("browser", "Web Browser", (0, 122, 255), "◎"),
        ("com.palm.app.settings", "Settings", (142, 142, 147), "⚙"), ("jellyfin", "Jellyfin", (170, 92, 195), "J"),
        ("kodi", "Kodi", (23, 178, 231), "K"), ("music", "Music", (252, 60, 68), "♫")]
EMBY = ("emby", "Emby", (82, 181, 75), "e")  # only in its own scenes (harness.js: HOMEPLUS_PREVIEW_EMBY)
for i, (aid, title, rgb, glyph) in enumerate(APPS + [EMBY]):
    im = Image.new("RGBA", (256, 256), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    d.rounded_rectangle([0, 0, 255, 255], radius=56, fill=rgb + (255,))
    d.text((128, 132), glyph, font=font, fill="white", anchor="mm")
    im.save(f"{out}/{aid}.png")
print(",".join(f"{a}|{t}" for a, t, _, _ in APPS))
SHOWS = [((15, 42, 68), (59, 123, 191)), ((42, 15, 51), (192, 80, 143)), ((19, 48, 31), (79, 174, 109)),
         ((51, 32, 15), (208, 138, 58)), ((43, 15, 15), (191, 59, 59))]
for i, (a, b) in enumerate(SHOWS):
    im = Image.new("RGB", (1280, 720))
    d = ImageDraw.Draw(im)
    for y in range(720):
        t = y / 719
        d.line([(0, y), (1280, y)], fill=tuple(int(a[c] + (b[c] - a[c]) * t) for c in range(3)))
    d.ellipse([820, 120, 1160, 460], fill=tuple(min(255, c + 40) for c in b))
    im = im.filter(ImageFilter.GaussianBlur(6))
    im.save(f"{out}/show{i}.jpg", quality=88)
# A wallpaper, as a phone sends one (harness.js: HOMEPLUS_PREVIEW_WALLPAPER; run.sh's phone): a JPEG the size of
# the screen. Dusk over hills, the sun at the upper right, where an app's glow has its big tile: a shot shows at
# a glance which of the two is behind the dock (check-screens.py compares that part with this picture).
import math
WW, WH = 1920, 1080
SKY = [(0.0, (20, 28, 66)), (0.34, (64, 54, 118)), (0.52, (150, 84, 122)), (0.62, (232, 132, 92)), (1.0, (252, 208, 142))]
def sky(t):
    for (t0, a), (t1, b) in zip(SKY, SKY[1:]):
        if t <= t1:
            k = (t - t0) / (t1 - t0)
            return tuple(int(a[c] + (b[c] - a[c]) * k) for c in range(3))
    return SKY[-1][1]
wall = Image.new("RGB", (WW, WH))
d = ImageDraw.Draw(wall)
for y in range(WH):
    d.line([(0, y), (WW, y)], fill=sky(y / (WH - 1)))
for radius, blur, colour in ((210, 90, (255, 196, 128)), (74, 3, (255, 244, 214))):  # its glow, then the sun
    disc = Image.new("L", (WW, WH), 0)
    ImageDraw.Draw(disc).ellipse([1560 - radius, 360 - radius, 1560 + radius, 360 + radius], fill=255 if blur < 10 else 150)
    wall = Image.composite(Image.new("RGB", (WW, WH), colour), wall, disc.filter(ImageFilter.GaussianBlur(blur)))
d = ImageDraw.Draw(wall)
for i, (base, height, colour) in enumerate([(650, 60, (118, 72, 112)), (740, 80, (70, 48, 88)), (860, 100, (30, 24, 48))]):
    ridge = [(x, base + height * (0.6 * math.sin(x / 210 + i * 1.7) + 0.3 * math.sin(x / 83 + i * 0.9) + 0.1 * math.sin(x / 31 + i)))
             for x in range(0, WW + 8, 8)]
    d.polygon([(0, WH)] + ridge + [(WW, WH)], fill=colour)
wall.save(f"{out}/wallpaper.jpg", quality=90)
# Two people's own pictures, as their phone sends them (harness.js: HOMEPLUS_PREVIEW_PEOPLE): a dog, and a cat, at 4 times the size
for name, back, coat, dark, up in (("face-1", (126, 186, 214), (214, 150, 88), (128, 78, 40), False),
                                   ("face-2", (240, 178, 150), (92, 92, 108), (52, 52, 64), True)):
    im = Image.new("RGB", (1024, 1024), back)
    d = ImageDraw.Draw(im)
    d.ellipse([190, 780, 834, 1400], fill=coat)
    for s in (-1, 1):  # its ears: a cat's stand up
        x = lambda v: 512 + s * v
        if up:
            d.polygon([(x(300), 470), (x(270), 150), (x(60), 330)], fill=coat)
            d.polygon([(x(255), 400), (x(240), 230), (x(120), 330)], fill=(226, 150, 150))
        else:
            d.ellipse(sorted((x(230), x(390))) [:1] + [270] + sorted((x(230), x(390)))[1:] + [680], fill=dark)
    d.ellipse([222, 250, 802, 850], fill=coat)
    d.ellipse([362, 560, 662, 810], fill=(250, 240, 228))
    for s in (-1, 1):
        d.ellipse([512 + s * 130 - 44, 450, 512 + s * 130 + 44, 550], fill=(24, 22, 26))
        d.ellipse([512 + s * 130 - 4, 466, 512 + s * 130 + 24, 494], fill=(255, 255, 255))
        d.arc([512 + min(0, s * 90), 640, 512 + max(0, s * 90), 730], 0, 180, fill=(24, 22, 26), width=12)
    d.ellipse([456, 580, 568, 656], fill=(24, 22, 26))
    im.resize((256, 256), Image.LANCZOS).save(f"{out}/{name}.jpg", quality=88)
# Two photos of an Immich album, as its server makes them for a viewer (harness.js: HOMEPLUS_PREVIEW_IMMICH): 1440 on
# the short side, one 16:9 and one 4:3, which the launcher cuts to the screen
for name, (w, h), top, foot, land in (
        ("lake", (2560, 1440), (112, 168, 214), (232, 238, 226), [(104, 146, 160), (52, 104, 104), (18, 52, 56)]),
        ("coast", (1920, 1440), (236, 150, 128), (252, 226, 182), [(196, 128, 116), (48, 112, 136), (16, 56, 84)])):
    im = Image.new("RGB", (w, h))
    d = ImageDraw.Draw(im)
    for y in range(h):
        k = min(1, y / (0.6 * h))
        d.line([(0, y), (w, y)], fill=tuple(int(top[c] + (foot[c] - top[c]) * k) for c in range(3)))
    for i, colour in enumerate(land):
        ridge = [(x, h * (0.56 + 0.13 * i) + 60 * math.sin(x / (310 - 60 * i) + i * 2.1) + 18 * math.sin(x / 71 + i)) for x in range(0, w + 8, 8)]
        d.polygon([(0, h)] + ridge + [(w, h)], fill=colour)
    im.save(f"{out}/album-{name}.jpg", quality=90)
# A QR-code-like picture for the sign-in sheets (not a real code)
import random
random.seed(7)
N, C = 29, 12
qr = Image.new("L", (N * C, N * C), 255)
d = ImageDraw.Draw(qr)
for y in range(N):
    for x in range(N):
        if random.random() < 0.45:
            d.rectangle([x * C, y * C, x * C + C - 1, y * C + C - 1], fill=0)
for fx, fy in ((0, 0), (N - 7, 0), (0, N - 7)):  # finder patterns
    d.rectangle([fx * C, fy * C, (fx + 7) * C - 1, (fy + 7) * C - 1], fill=0)
    d.rectangle([(fx + 1) * C, (fy + 1) * C, (fx + 6) * C - 1, (fy + 6) * C - 1], fill=255)
    d.rectangle([(fx + 2) * C, (fy + 2) * C, (fx + 5) * C - 1, (fy + 5) * C - 1], fill=0)
qr.save(f"{out}/qr.png")
# plex.tv's is white on transparency instead (for a dark page): the same picture, as Plex sends it
Image.merge("LA", (Image.new("L", qr.size, 255), qr.point(lambda v: 255 - v))).save(f"{out}/qr-plex.png")
# Title logos, as TMDB serves them: white lettering on transparency
logo_font = ImageFont.truetype(sys.argv[2], 92)
for i, name in enumerate(["NORTHERN LIGHTS", "THE LONG ORBIT", "PAPER MOON"]):
    w = int(logo_font.getlength(name)) + 24
    im = Image.new("RGBA", (w, 120), (0, 0, 0, 0))
    ImageDraw.Draw(im).text((12, 60), name, font=logo_font, fill=(255, 255, 255, 255), anchor="lm")
    im.save(f"{out}/logo{i}.png")
