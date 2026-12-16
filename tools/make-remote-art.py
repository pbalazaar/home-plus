#!/usr/bin/env python3
"""Generate clean, unbranded remote control illustrations for Home+'s setup and guide screens.

Writes native/assets/mr23-home.png (800x1080) and native/assets/mr23-guide.png (800x860)
using Home+'s own bundled Inter font and procedural SDF glyphs (native/qml/glyphs/*.png).
No third-party logos, wordmarks, or vendor artwork are included.

Run inside the preview Docker image (which provides Pillow):
    docker run --rm -v "$PWD:/src" -w /src homeplus-preview:latest python3 tools/make-remote-art.py
"""
import math
import os
from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ASSETS = os.path.join(ROOT, "native", "assets")
GLYPHS = os.path.join(ROOT, "native", "qml", "glyphs")
FONT_BOLD = os.path.join(ASSETS, "fonts", "Inter-Bold.ttf")

S = 2  # 2x supersampling for crisp anti-aliasing


def load_glyph(name, size_px, color):
    path = os.path.join(GLYPHS, f"{name}.png")
    g = Image.open(path).convert("RGBA").resize((size_px, size_px), Image.LANCZOS)
    r, gr, b, a = g.split()
    tint = Image.new("RGBA", g.size, color + (255,))
    tint.putalpha(a)
    return tint


def draw_body(canvas, cx, cy):
    """Draw a sleek matte charcoal TV remote body with subtle curved edges and specular rim."""
    w, h = canvas.size
    body = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    bw = 178 * S  # half-width of remote body
    top_y = cy - 760 * S
    bot_y = cy + 680 * S

    # Soft outer drop shadow
    shad = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    sd = ImageDraw.Draw(shad)
    sd.rounded_rectangle([cx - bw - 4, top_y, cx + bw + 4, bot_y], radius=82 * S, fill=(0, 0, 0, 150))
    shad = shad.filter(ImageFilter.GaussianBlur(18 * S))
    canvas.alpha_composite(shad)

    # Horizontal gradient strip across the curved matte body (dark edges, slightly lighter center)
    grad = Image.new("RGBA", (bw * 2, 1))
    gp = grad.load()
    for x in range(bw * 2):
        t = (x / (bw * 2 - 1)) * 2.0 - 1.0  # -1..+1
        # Curved cylinder shading with soft highlight slightly off-center
        curve = math.cos(t * math.pi * 0.46)
        rim = max(0.0, 1.0 - abs(abs(t) - 0.94) / 0.08) * 14.0
        base = 22 + curve * 26 + rim
        # Subtle warm-cool dark slate tint
        gp[x, 0] = (int(base * 0.95), int(base * 1.00), int(base * 1.12), 255)
    grad = grad.resize((bw * 2, bot_y - top_y), Image.NEAREST)

    mask = Image.new("L", (bw * 2, bot_y - top_y), 0)
    md = ImageDraw.Draw(mask)
    md.rounded_rectangle([0, 0, bw * 2 - 1, bot_y - top_y - 1], radius=80 * S, fill=255)
    body.paste(grad, (cx - bw, top_y), mask)

    # Subtle outer rim stroke (composited cleanly so alpha blends over body)
    rim_layer = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    ImageDraw.Draw(rim_layer).rounded_rectangle(
        [cx - bw + 1, top_y + 1, cx + bw - 1, bot_y - 1],
        radius=80 * S,
        outline=(255, 255, 255, 38),
        width=2 * S,
    )
    body.alpha_composite(rim_layer)
    canvas.alpha_composite(body)


def draw_circle_key(canvas, x, y, r, highlighted=False):
    d = ImageDraw.Draw(canvas)
    # Recessed dark bezel with subtle solid rim
    d.ellipse(
        [x - r - 4 * S, y - r - 4 * S, x + r + 4 * S, y + r + 4 * S],
        fill=(14, 16, 22, 255),
        outline=(60, 65, 76, 255),
        width=S,
    )
    if highlighted:
        # Soft cyan ambient glow
        glow = Image.new("RGBA", canvas.size, (0, 0, 0, 0))
        gd = ImageDraw.Draw(glow)
        for rad, alpha in [(r + 48 * S, 46), (r + 30 * S, 76), (r + 15 * S, 118)]:
            gd.ellipse([x - rad, y - rad, x + rad, y + rad], fill=(64, 210, 255, alpha))
        glow = glow.filter(ImageFilter.GaussianBlur(15 * S))
        canvas.alpha_composite(glow)
        d = ImageDraw.Draw(canvas)
        # Bright crisp outer cyan ring
        ring_r = r + 10 * S
        d.ellipse([x - ring_r, y - ring_r, x + ring_r, y + ring_r], outline=(190, 248, 255, 255), width=3 * S)
        # Luminous white keycap
        d.ellipse([x - r, y - r, x + r, y + r], fill=(248, 251, 255, 255))
        return
    # Standard matte charcoal keycap with subtle solid top sheen rim
    d.ellipse([x - r, y - r, x + r, y + r], fill=(33, 37, 46, 255), outline=(56, 61, 73, 255), width=S)


def draw_pill_rocker(canvas, x, y, w, h, top_kind, bot_kind):
    d = ImageDraw.Draw(canvas)
    hw, hh = w // 2, h // 2
    rad = hw
    # Bezel well
    d.rounded_rectangle(
        [x - hw - 4 * S, y - hh - 4 * S, x + hw + 4 * S, y + hh + 4 * S],
        radius=rad + 4 * S,
        fill=(13, 15, 21, 255),
        outline=(54, 59, 70, 255),
        width=S,
    )
    # Keycap
    d.rounded_rectangle(
        [x - hw, y - hh, x + hw, y + hh],
        radius=rad,
        fill=(31, 35, 44, 255),
        outline=(54, 59, 70, 255),
        width=S,
    )
    # Subtle tactile center ridge
    d.line([x - 8 * S, y, x + 8 * S, y], fill=(50, 55, 66, 255), width=2 * S)

    col = (228, 234, 244, 255)
    ty = y - hh + 30 * S
    by = y + hh - 30 * S
    if top_kind == "+":
        arm = 10 * S
        d.line([x - arm, ty, x + arm, ty], fill=col, width=3 * S)
        d.line([x, ty - arm, x, ty + arm], fill=col, width=3 * S)
    elif top_kind == "up":
        d.line([x - 10 * S, ty + 4 * S, x, ty - 6 * S, x + 10 * S, ty + 4 * S], fill=col, width=3 * S, joint="curve")
    if bot_kind == "-":
        arm = 10 * S
        d.line([x - arm, by, x + arm, by], fill=col, width=3 * S)
    elif bot_kind == "down":
        d.line([x - 10 * S, by - 4 * S, x, by + 6 * S, x + 10 * S, by - 4 * S], fill=col, width=3 * S, joint="curve")


def draw_mic_icon(d, x, y, col):
    # Capsule head
    d.rounded_rectangle([x - 6 * S, y - 15 * S, x + 6 * S, y + 2 * S], radius=6 * S, outline=col, width=2 * S)
    # Cradle arc
    d.arc([x - 11 * S, y - 10 * S, x + 11 * S, y + 8 * S], start=10, end=170, fill=col, width=2 * S)
    # Stand & foot
    d.line([x, y + 8 * S, x, y + 15 * S], fill=col, width=2 * S)
    d.line([x - 7 * S, y + 15 * S, x + 7 * S, y + 15 * S], fill=col, width=2 * S)


def draw_mute_icon(d, x, y, col):
    # Speaker body
    pts = [
        (x - 13 * S, y - 5 * S),
        (x - 7 * S, y - 5 * S),
        (x - 1 * S, y - 11 * S),
        (x - 1 * S, y + 11 * S),
        (x - 7 * S, y + 5 * S),
        (x - 13 * S, y + 5 * S),
    ]
    d.polygon(pts, outline=col, fill=None)
    d.line(pts + [pts[0]], fill=col, width=2 * S)
    # Crossed x
    d.line([x + 4 * S, y - 5 * S, x + 13 * S, y + 5 * S], fill=col, width=2 * S)
    d.line([x + 13 * S, y - 5 * S, x + 4 * S, y + 5 * S], fill=col, width=2 * S)


def draw_dpad_and_wheel(canvas, cx, cy):
    d = ImageDraw.Draw(canvas)
    outer = 128 * S
    inner = 58 * S
    # Outer ring shadow/well
    d.ellipse(
        [cx - outer - 4 * S, cy - outer - 4 * S, cx + outer + 4 * S, cy + outer + 4 * S],
        fill=(14, 16, 22, 255),
    )
    # Main navigation ring
    d.ellipse(
        [cx - outer, cy - outer, cx + outer, cy + outer],
        fill=(33, 37, 46, 255),
        outline=(74, 80, 94, 255),
        width=2 * S,
    )
    # Diagonal tactile divider lines
    for deg in (45, 135, 225, 315):
        rad = math.radians(deg)
        x0 = cx + int((inner + 14 * S) * math.cos(rad))
        y0 = cy + int((inner + 14 * S) * math.sin(rad))
        x1 = cx + int((outer - 16 * S) * math.cos(rad))
        y1 = cy + int((outer - 16 * S) * math.sin(rad))
        d.line([x0, y0, x1, y1], fill=(16, 19, 25, 255), width=2 * S)

    # Directional arrows (crisp white triangles)
    arrow_r = 95 * S
    a_sz = 11 * S
    col = (232, 238, 246, 255)
    # Up
    d.polygon([(cx, cy - arrow_r - a_sz), (cx - a_sz, cy - arrow_r + 4 * S), (cx + a_sz, cy - arrow_r + 4 * S)], fill=col)
    # Down
    d.polygon([(cx, cy + arrow_r + a_sz), (cx - a_sz, cy + arrow_r - 4 * S), (cx + a_sz, cy + arrow_r - 4 * S)], fill=col)
    # Left
    d.polygon([(cx - arrow_r - a_sz, cy), (cx - arrow_r + 4 * S, cy - a_sz), (cx - arrow_r + 4 * S, cy + a_sz)], fill=col)
    # Right
    d.polygon([(cx + arrow_r + a_sz, cy), (cx + arrow_r - 4 * S, cy - a_sz), (cx + arrow_r - 4 * S, cy + a_sz)], fill=col)

    # Center recessed well
    d.ellipse(
        [cx - inner, cy - inner, cx + inner, cy + inner],
        fill=(14, 16, 22, 255),
        outline=(54, 59, 70, 255),
        width=S,
    )

    # Metallic scroll wheel (ridged oval cylinder)
    ww, wh = 24 * S, 44 * S
    # Outer housing around wheel
    d.rounded_rectangle(
        [cx - ww - 5 * S, cy - wh - 4 * S, cx + ww + 5 * S, cy + wh + 4 * S],
        radius=ww + 4 * S,
        fill=(6, 7, 10, 255),
    )
    # Wheel surface with vertical curved lighting + horizontal ridges
    wheel = Image.new("RGBA", (ww * 2, wh * 2), (0, 0, 0, 0))
    wp = wheel.load()
    for yy in range(wh * 2):
        vy = (yy / (wh * 2 - 1)) * 2.0 - 1.0  # -1..+1
        cyl = max(0.15, math.cos(vy * math.pi * 0.48))
        ridge = 0.72 + 0.28 * math.sin(yy * math.pi / (3.2 * S))
        for xx in range(ww * 2):
            vx = (xx / (ww * 2 - 1)) * 2.0 - 1.0
            side = max(0.30, math.cos(vx * math.pi * 0.45))
            lum = int(20 + 195 * cyl * side * ridge)
            wp[xx, yy] = (lum, lum, min(255, int(lum * 1.04)), 255)
    wmask = Image.new("L", (ww * 2, wh * 2), 0)
    ImageDraw.Draw(wmask).rounded_rectangle([0, 0, ww * 2 - 1, wh * 2 - 1], radius=ww, fill=255)
    canvas.paste(wheel, (cx - ww, cy - wh), wmask)
    d.rounded_rectangle(
        [cx - ww, cy - wh, cx + ww, cy + wh],
        radius=ww,
        outline=(92, 98, 110, 255),
        width=S,
    )


def draw_color_pills(canvas, cx, cy):
    d = ImageDraw.Draw(canvas)
    colors = [
        ((206, 62, 62, 255), (232, 108, 108, 255)),   # red
        ((68, 174, 108, 255), (110, 204, 146, 255)),  # green
        ((228, 186, 68, 255), (244, 212, 118, 255)),  # yellow
        ((64, 136, 224, 255), (112, 172, 240, 255)),  # blue
    ]
    pw, ph = 52 * S, 24 * S
    xs = [-102, -34, 34, 102]
    y = cy + 216 * S
    for idx, (ox, (col, rim)) in enumerate(zip(xs, colors)):
        x = cx + ox * S
        d.rounded_rectangle(
            [x - pw // 2 - 2 * S, y - ph // 2 - 2 * S, x + pw // 2 + 2 * S, y + ph // 2 + 2 * S],
            radius=ph // 2 + 2 * S,
            fill=(12, 14, 20, 255),
        )
        d.rounded_rectangle(
            [x - pw // 2, y - ph // 2, x + pw // 2, y + ph // 2],
            radius=ph // 2,
            fill=col,
            outline=rim,
            width=S,
        )
        # Tactile dots (1..4)
        n = idx + 1
        span = (n - 1) * 7 * S
        for k in range(n):
            dx = x - span // 2 + k * 7 * S
            d.ellipse([dx - 2 * S, y - 2 * S, dx + 2 * S, y + 2 * S], fill=(18, 20, 26, 255))


def draw_blank_shortcut_keys(canvas, cx, cy):
    """Unbranded recessed lower shortcut keys — no streaming brand logos or wordmarks."""
    d = ImageDraw.Draw(canvas)
    kw, kh = 136 * S, 50 * S
    for row_y in (280, 346):
        y = cy + row_y * S
        for ox in (-74, 74):
            x = cx + ox * S
            d.rounded_rectangle(
                [x - kw // 2 - 3 * S, y - kh // 2 - 3 * S, x + kw // 2 + 3 * S, y + kh // 2 + 3 * S],
                radius=15 * S,
                fill=(13, 15, 21, 255),
            )
            d.rounded_rectangle(
                [x - kw // 2, y - kh // 2, x + kw // 2, y + kh // 2],
                radius=13 * S,
                fill=(30, 34, 43, 255),
                outline=(54, 59, 71, 255),
                width=S,
            )
            # Subtle muted tactile ridge (zero third-party text/trademark)
            bw, bh = 32 * S, 3 * S
            d.rounded_rectangle(
                [x - bw // 2, y - bh // 2, x + bw // 2, y + bh // 2],
                radius=2 * S,
                fill=(52, 57, 68, 255),
            )


def render_remote_canvas(highlight_home=False):
    w, h = 1000 * S, 2200 * S
    cx, cy = w // 2, 1180 * S
    canvas = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    draw_body(canvas, cx, cy)
    d = ImageDraw.Draw(canvas)
    font = ImageFont.truetype(FONT_BOLD, 28 * S)

    # Number pad rows above rockers (partial 4-6 visible at top, full 7-9 and -, 0, ...)
    num_rows = [
        (-548, ["4", "5", "6"]),
        (-468, ["7", "8", "9"]),
        (-388, ["-", "0", "..."]),
    ]
    for vy, labels in num_rows:
        y = cy + vy * S
        for ox, lbl in zip((-100, 0, 100), labels):
            x = cx + ox * S
            draw_circle_key(canvas, x, y, 31 * S)
            d = ImageDraw.Draw(canvas)
            if lbl == "-":
                d.line([x - 10 * S, y, x + 10 * S, y], fill=(235, 240, 248, 235), width=3 * S)
            elif lbl == "...":
                for k in (-10, 0, 10):
                    d.ellipse([x + k * S - 3 * S, y - 3 * S, x + k * S + 3 * S, y + 3 * S], fill=(235, 240, 248, 235))
            else:
                bb = d.textbbox((0, 0), lbl, font=font)
                tw, th = bb[2] - bb[0], bb[3] - bb[1]
                d.text((x - tw / 2 - bb[0], y - th / 2 - bb[1]), lbl, font=font, fill=(235, 240, 248, 240))

    # Volume rocker (left), Mute (center), Channel rocker (right)
    draw_pill_rocker(canvas, cx - 100 * S, cy - 266 * S, 60 * S, 148 * S, "+", "-")
    draw_circle_key(canvas, cx, cy - 268 * S, 30 * S)
    draw_mute_icon(ImageDraw.Draw(canvas), cx, cy - 268 * S, (225, 232, 242, 235))
    draw_pill_rocker(canvas, cx + 100 * S, cy - 266 * S, 60 * S, 148 * S, "up", "down")

    # Voice / Mic button (center above wheel)
    draw_circle_key(canvas, cx, cy - 168 * S, 30 * S)
    draw_mic_icon(ImageDraw.Draw(canvas), cx, cy - 168 * S, (225, 232, 242, 235))

    # Four primary Home+ keys symmetric around Wheel at (+-97.1, +-141.0):
    # Home (-97.1, -141.0), Input (+97.3, -141.5), Back (-97.1, +141.0), Settings (+97.1, +141.0)
    def place_glyph_key(ux, uy, glyph_name, hl=False):
        kx = cx + int(round(ux * S))
        ky = cy + int(round(uy * S))
        draw_circle_key(canvas, kx, ky, 33 * S, highlighted=hl)
        g_sz = 34 * S
        g = load_glyph(glyph_name, g_sz, (20, 24, 32) if hl else (235, 240, 248))
        canvas.alpha_composite(g, (kx - g_sz // 2, ky - g_sz // 2))

    place_glyph_key(-97.1, -141.0, "home", hl=highlight_home)
    place_glyph_key(97.3, -141.5, "input", hl=False)
    place_glyph_key(-97.1, 141.0, "back", hl=False)
    place_glyph_key(97.1, 141.0, "settings", hl=False)

    # D-pad ring + metallic scroll wheel centered at (cx, cy)
    draw_dpad_and_wheel(canvas, cx, cy)

    # Four teletext color pills
    draw_color_pills(canvas, cx, cy)

    # Clean unbranded lower shortcut keys
    draw_blank_shortcut_keys(canvas, cx, cy)

    return canvas, (cx, cy)


def export_tilted(canvas, wheel_xy, out_w, out_h, target_wheel_xy, angle_ccw_deg, out_path, scale=1.0):
    """Rotate remote around wheel_xy by angle_ccw_deg and place wheel_xy at target_wheel_xy."""
    cx, cy = wheel_xy
    rot = canvas.rotate(angle_ccw_deg, resample=Image.BICUBIC, expand=False, center=(cx, cy))
    if scale != 1.0:
        nw, nh = int(round(rot.width * scale)), int(round(rot.height * scale))
        rot = rot.resize((nw, nh), Image.LANCZOS)
        cx, cy = int(round(cx * scale)), int(round(cy * scale))
    tx, ty = target_wheel_xy[0] * S, target_wheel_xy[1] * S
    crop = Image.new("RGBA", (out_w * S, out_h * S), (0, 0, 0, 0))
    crop.alpha_composite(rot, (tx - cx, ty - cy))
    final = crop.resize((out_w, out_h), Image.LANCZOS)
    final.save(out_path, "PNG", optimize=True)
    print(f"wrote {os.path.relpath(out_path, ROOT)} ({out_w}x{out_h})")


def main():
    # Learn Your Remote: tilted +9 deg CCW, Wheel at (400, 560) inside 800x860 image
    # -> in design.c (drawn at 110,110): Home=(392,546), Input=(584,515), OK=(510,670), Settings=(628,794)
    guide_canvas, guide_wheel = render_remote_canvas(highlight_home=False)
    export_tilted(
        guide_canvas,
        guide_wheel,
        800,
        860,
        (400, 560),
        angle_ccw_deg=9.0,
        out_path=os.path.join(ASSETS, "mr23-guide.png"),
    )

    # Home Button Chooser: tilted -12 deg CW, slightly closer framing with Home highlighted
    home_canvas, home_wheel = render_remote_canvas(highlight_home=True)
    export_tilted(
        home_canvas,
        home_wheel,
        800,
        1080,
        (400, 680),
        angle_ccw_deg=-12.0,
        out_path=os.path.join(ASSETS, "mr23-home.png"),
        scale=1.18,
    )


if __name__ == "__main__":
    main()
