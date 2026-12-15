#!/usr/bin/env python3
"""Draw the app icon, HOME-menu banner and banner jingle (original art).

Everything is drawn from code here -- no game graphics or audio -- so the
outputs can ship with public builds:

    assets/icon.png     48x48    SMDH icon
    assets/banner.png   256x128  HOME menu banner
    assets/banner.wav   ~2.5 s   banner jingle (synthesized bells)
    assets/hero.png     1280x480 README header

Needs Pillow (system python is fine): python3 tools/make_art.py
"""
import math
import os
import random
import struct
import wave

from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
OUT = os.path.join(ROOT, "assets")
FONT_BOLD = "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf"
FONT_TITLE = "/usr/share/fonts/gsfonts/C059-Bold.otf"          # URW C059 (gsfonts)
FONT_UI = "/usr/share/fonts/Adwaita/AdwaitaSans-Regular.ttf"

# Seven star colours (the "Seven Stars" theme).
STAR_COLOURS = [(255, 214, 64), (255, 128, 170), (110, 210, 255), (130, 230, 120),
                (255, 160, 70), (200, 140, 255), (255, 250, 230)]


def star_points(cx, cy, r_out, r_in, n=5, rot=-math.pi / 2):
    pts = []
    for i in range(n * 2):
        r = r_out if i % 2 == 0 else r_in
        a = rot + i * math.pi / n
        pts.append((cx + r * math.cos(a), cy + r * math.sin(a)))
    return pts


def draw_star(d, cx, cy, r, fill, outline=(60, 30, 10), width=None, shine=True):
    width = width or max(1, int(r / 7))
    d.polygon(star_points(cx, cy, r, r * 0.45), fill=outline)
    d.polygon(star_points(cx, cy, r - width * 1.4, (r - width * 1.4) * 0.45), fill=fill)
    if shine:
        # Lighter upper-left facet.
        hi = tuple(min(255, c + 60) for c in fill)
        d.polygon(star_points(cx - r * 0.12, cy - r * 0.14, r * 0.42, r * 0.2), fill=hi)


def sparkle(d, x, y, s, col):
    d.line([(x - s, y), (x + s, y)], fill=col)
    d.line([(x, y - s), (x, y + s)], fill=col)
    if s > 2:
        d.point((x, y), fill=(255, 255, 255))


def vgradient(w, h, top, bottom):
    img = Image.new("RGB", (w, h))
    px = img.load()
    for y in range(h):
        t = y / max(1, h - 1)
        c = tuple(int(top[i] + (bottom[i] - top[i]) * t) for i in range(3))
        for x in range(w):
            px[x, y] = c
    return img


def make_icon():
    S = 4                      # draw big, scale down for clean edges
    W = 48 * S
    img = Image.new("RGBA", (W, W), (0, 0, 0, 0))
    bg = vgradient(W, W, (70, 30, 120), (25, 12, 60)).convert("RGBA")
    mask = Image.new("L", (W, W), 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, W - 1, W - 1], radius=10 * S, fill=255)
    img.paste(bg, (0, 0), mask)
    d = ImageDraw.Draw(img)
    # Glow behind the star.
    glow = Image.new("RGBA", (W, W), (0, 0, 0, 0))
    ImageDraw.Draw(glow).ellipse([W * 0.18, W * 0.16, W * 0.82, W * 0.80], fill=(255, 220, 120, 110))
    img.alpha_composite(glow.filter(ImageFilter.GaussianBlur(6 * S)))
    d = ImageDraw.Draw(img)
    draw_star(d, W / 2, W * 0.48, W * 0.36, (255, 206, 48), outline=(110, 50, 10), width=3 * S)
    # A small glint instead of a face (keep it a plain star).
    sparkle(d, W * 0.40, W * 0.36, 2.5 * S, (255, 255, 240))
    for (x, y, s) in [(0.16, 0.18, 3), (0.84, 0.22, 2.5), (0.82, 0.82, 2), (0.15, 0.80, 2)]:
        sparkle(d, W * x, W * y, s * S, (255, 250, 220))
    small = img.resize((48, 48), Image.LANCZOS)
    small.save(os.path.join(OUT, "icon.png"))
    return small


def make_banner():
    S = 2
    W, H = 256 * S, 128 * S
    img = vgradient(W, H, (14, 10, 46), (80, 36, 110)).convert("RGBA")
    d = ImageDraw.Draw(img)
    rnd = random.Random(7)
    for _ in range(140):                       # background stars
        x, y = rnd.randrange(W), rnd.randrange(int(H * 0.75))
        b = rnd.randrange(120, 255)
        d.point((x, y), fill=(b, b, min(255, b + 30)))
    for _ in range(10):
        sparkle(d, rnd.randrange(W), rnd.randrange(int(H * 0.6)), rnd.choice([2, 3]) * S, (230, 230, 255))
    # Hills.
    hill = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    hd = ImageDraw.Draw(hill)
    hd.ellipse([-W * 0.2, H * 0.78, W * 0.55, H * 1.6], fill=(30, 18, 60))
    hd.ellipse([W * 0.35, H * 0.82, W * 1.25, H * 1.7], fill=(40, 22, 72))
    img.alpha_composite(hill)
    d = ImageDraw.Draw(img)
    # Seven stars in a gentle arch above the title.
    for i, col in enumerate(STAR_COLOURS):
        u = (i - 3) / 3.0
        x = W * 0.12 + i * (W * 0.76) / 6
        y = H * 0.13 + H * 0.15 * u * u
        glow = Image.new("RGBA", (W, H), (0, 0, 0, 0))
        ImageDraw.Draw(glow).ellipse([x - 16 * S, y - 16 * S, x + 16 * S, y + 16 * S], fill=col + (90,))
        img.alpha_composite(glow.filter(ImageFilter.GaussianBlur(5 * S)))
        d = ImageDraw.Draw(img)
        draw_star(d, x, y, 11 * S, col, outline=(40, 20, 50), width=2 * S)
    # Title.
    def title(text, size, y, fill, stroke):
        f = ImageFont.truetype(FONT_BOLD, size * S)
        w = d.textlength(text, font=f)
        d.text(((W - w) / 2 + 2 * S, y + 3 * S), text, font=f, fill=(10, 5, 25),
               stroke_width=stroke * S, stroke_fill=(10, 5, 25))
        d.text(((W - w) / 2, y), text, font=f, fill=fill, stroke_width=stroke * S, stroke_fill=(60, 20, 30))
    title("STAR ROAD", 30, H * 0.38, (255, 222, 90), 2)
    title("3DS port  -  test build", 11, H * 0.70, (235, 225, 255), 1)
    out = img.resize((256, 128), Image.LANCZOS).convert("RGB")
    out.save(os.path.join(OUT, "banner.png"))
    return out


# --------------------------------------------------------------------------
# README header: a floating night island with a road of stars rising off it.
# --------------------------------------------------------------------------

def lerp(a, b, t):
    return a + (b - a) * t


def lerp_col(a, b, t):
    return tuple(int(lerp(a[i], b[i], t)) for i in range(len(a)))


def gradient_stops(w, h, stops):
    """Vertical gradient through (pos, colour) stops, pos in 0..1."""
    col = Image.new("RGB", (1, h))
    px = col.load()
    for y in range(h):
        t = y / max(1, h - 1)
        for (p0, c0), (p1, c1) in zip(stops, stops[1:]):
            if p0 <= t <= p1:
                px[0, y] = lerp_col(c0, c1, (t - p0) / max(1e-6, p1 - p0))
                break
    return col.resize((w, h))


def bezier(p, t):
    u = 1 - t
    x = u ** 3 * p[0][0] + 3 * u * u * t * p[1][0] + 3 * u * t * t * p[2][0] + t ** 3 * p[3][0]
    y = u ** 3 * p[0][1] + 3 * u * u * t * p[1][1] + 3 * u * t * t * p[2][1] + t ** 3 * p[3][1]
    return x, y


def bezier_normal(p, t):
    e = 1e-3
    x0, y0 = bezier(p, max(0, t - e))
    x1, y1 = bezier(p, min(1, t + e))
    dx, dy = x1 - x0, y1 - y0
    n = math.hypot(dx, dy) or 1
    return -dy / n, dx / n


def glow_layer(size, shapes, blur):
    """shapes: list of (kind, box_or_points, rgba). Returns a blurred layer."""
    layer = Image.new("RGBA", size, (0, 0, 0, 0))
    d = ImageDraw.Draw(layer)
    for kind, geo, col in shapes:
        getattr(d, kind)(geo, fill=col)
    return layer.filter(ImageFilter.GaussianBlur(blur))


def four_point(d, x, y, r, col):
    """A soft four-pointed twinkle."""
    k = r * 0.22
    d.polygon([(x, y - r), (x + k, y - k), (x + r, y), (x + k, y + k),
               (x, y + r), (x - k, y + k), (x - r, y), (x - k, y - k)], fill=col)


def cloud(d, x, y, s, base, top):
    puffs = [(-1.6, 0.25, 0.9), (-0.8, -0.15, 1.15), (0.2, -0.35, 1.35), (1.2, -0.05, 1.05), (2.0, 0.3, 0.8)]
    for dx, dy, r in puffs:
        d.ellipse([x + (dx - r) * s, y + (dy - r) * s, x + (dx + r) * s, y + (dy + r) * s], fill=base)
    for dx, dy, r in puffs:
        r2 = r * 0.72
        cx, cy = x + (dx - 0.12) * s, y + (dy - 0.22) * s
        d.ellipse([cx - r2 * s, cy - r2 * s, cx + r2 * s, cy + r2 * s], fill=top)


def make_hero():
    S = 2
    W, H = 1280 * S, 480 * S
    rnd = random.Random(1996)
    img = gradient_stops(W, H, [(0.0, (9, 8, 34)), (0.45, (33, 20, 86)), (0.78, (88, 44, 132)),
                                (1.0, (160, 86, 150))]).convert("RGBA")

    # Nebula haze.
    img.alpha_composite(glow_layer((W, H), [
        ("ellipse", [W * 0.42, -H * 0.30, W * 1.05, H * 0.55], (110, 70, 220, 70)),
        ("ellipse", [W * 0.62, H * 0.10, W * 1.20, H * 0.80], (230, 110, 170, 45)),
        ("ellipse", [-W * 0.20, H * 0.45, W * 0.45, H * 1.20], (70, 120, 230, 45)),
        ("ellipse", [W * 0.15, -H * 0.40, W * 0.55, H * 0.25], (60, 70, 200, 40)),
    ], 90 * S))

    # Star field.
    d = ImageDraw.Draw(img)
    in_text = lambda x, y: x < W * 0.56 and H * 0.12 < y < H * 0.74   # keep the title area calm
    for _ in range(900):
        x, y = rnd.uniform(0, W), rnd.uniform(0, H) ** 1.0
        if rnd.random() < y / H * 0.8:
            continue                                   # thinner towards the horizon
        b = rnd.randrange(110, 256)
        tint = rnd.choice([(0, 0, 25), (20, 10, 0), (0, 0, 0), (10, 0, 20)])
        c = (min(255, b + tint[0]), min(255, b + tint[1]), min(255, b + tint[2]), 255)
        r = rnd.choice([0.6, 0.8, 1.0, 1.0, 1.4, 2.0]) * S
        if in_text(x, y) and r > 0.8 * S:
            continue
        d.ellipse([x - r, y - r, x + r, y + r], fill=c)
    tw = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    tdraw = ImageDraw.Draw(tw)
    for _ in range(26):
        x, y = rnd.uniform(0, W), rnd.uniform(0, H * 0.75)
        if in_text(x, y):
            continue
        four_point(tdraw, x, y, rnd.uniform(5, 11) * S, (255, 250, 235, 235))
    img.alpha_composite(tw.filter(ImageFilter.GaussianBlur(3 * S)))
    img.alpha_composite(tw)

    # Far clouds along the horizon.
    far = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    fd = ImageDraw.Draw(far)
    for i in range(9):
        cloud(fd, W * (i / 8.0) + rnd.uniform(-40, 40) * S, H * rnd.uniform(0.86, 0.94),
              rnd.uniform(38, 55) * S, (92, 62, 140, 255), (122, 88, 170, 255))
    img.alpha_composite(far.filter(ImageFilter.GaussianBlur(2 * S)))

    # --- Floating island -------------------------------------------------
    cx, cy = W * 0.775, H * 0.66
    a, b, dep = 215 * S, 107 * S, 46 * S
    N, E, Sx, Wv = (cx, cy - b), (cx + a, cy), (cx, cy + b), (cx - a, cy)

    def down(p, k):
        return (p[0], p[1] + k)

    isl = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    di = ImageDraw.Draw(isl)
    # Hanging rock: a few tapering shards under the slab.
    tip = (cx + 10 * S, cy + b + dep + 150 * S)
    di.polygon([down(Wv, dep), down(Sx, dep), tip], fill=(92, 58, 84))
    di.polygon([down(Sx, dep), down(E, dep), tip], fill=(60, 38, 66))
    for (u, length, wdt) in [(0.18, 70, 34), (0.38, 105, 40), (0.70, 90, 38), (0.86, 55, 28)]:
        if u < 0.5:
            p = (lerp(Wv[0], Sx[0], u * 2), lerp(Wv[1], Sx[1], u * 2) + dep)
            col = (100, 64, 90)
        else:
            p = (lerp(Sx[0], E[0], u * 2 - 1), lerp(Sx[1], E[1], u * 2 - 1) + dep)
            col = (66, 42, 72)
        di.polygon([(p[0] - wdt * S, p[1] - 6 * S), (p[0] + wdt * S, p[1] - 6 * S),
                    (p[0] + 4 * S, p[1] + length * S)], fill=col)
    # Earth sides with a grass lip.
    di.polygon([Wv, Sx, down(Sx, dep), down(Wv, dep)], fill=(134, 86, 92))
    di.polygon([Sx, E, down(E, dep), down(Sx, dep)], fill=(92, 58, 78))
    lip = 13 * S
    di.polygon([Wv, Sx, down(Sx, lip), down(Wv, lip)], fill=(58, 128, 98))
    di.polygon([Sx, E, down(E, lip), down(Sx, lip)], fill=(40, 96, 84))
    for i in range(14):                               # little grass drips
        u = (i + 0.5) / 14
        if u < 0.5:
            p = (lerp(Wv[0], Sx[0], u * 2), lerp(Wv[1], Sx[1], u * 2) + lip)
            col = (58, 128, 98)
        else:
            p = (lerp(Sx[0], E[0], u * 2 - 1), lerp(Sx[1], E[1], u * 2 - 1) + lip)
            col = (40, 96, 84)
        di.ellipse([p[0] - 9 * S, p[1] - 7 * S, p[0] + 9 * S, p[1] + 7 * S], fill=col)
    # Grass top with a soft moonlit gradient.
    top_mask = Image.new("L", (W, H), 0)
    ImageDraw.Draw(top_mask).polygon([N, E, Sx, Wv], fill=255)
    grass = gradient_stops(W, H, [(0.0, (120, 210, 140)), (cy / H - 0.12, (110, 200, 132)),
                                  ((cy + b) / H, (64, 150, 104)), (1.0, (64, 150, 104))]).convert("RGBA")
    isl.paste(grass, (0, 0), top_mask)
    di = ImageDraw.Draw(isl)
    di.line([Wv, N, E], fill=(160, 232, 170), width=3 * S)
    # Dirt path from the front corner towards where the road begins.
    road0 = (cx - 70 * S, cy + 22 * S)
    for k in range(16):
        t = k / 15
        px_, py_ = lerp(cx - 8 * S, road0[0], t), lerp(cy + 85 * S, road0[1], t)
        r = lerp(16, 10, t) * S
        di.ellipse([px_ - r * 1.6, py_ - r * 0.8, px_ + r * 1.6, py_ + r * 0.8], fill=(214, 186, 132))
    img.alpha_composite(isl)

    # Trees (round canopies) and a little cottage on the island.
    d = ImageDraw.Draw(img)

    def tree(x, y, s):
        d.rectangle([x - 5 * s, y - 26 * s, x + 5 * s, y], fill=(96, 62, 54))
        d.ellipse([x - 9 * s, y - 4 * s, x + 9 * s, y + 4 * s], fill=(46, 104, 80))
        for (ox, oy, r, col) in [(0, -48, 28, (40, 112, 86)), (-14, -40, 18, (40, 112, 86)),
                                  (12, -38, 18, (36, 100, 80)), (-6, -56, 18, (70, 150, 104)),
                                  (-12, -60, 8, (120, 196, 140))]:
            d.ellipse([x + (ox - r) * s, y + (oy - r) * s, x + (ox + r) * s, y + (oy + r) * s], fill=col)

    def house(gx, gy, w, h, rh):
        Wp, Sp, Ep = (gx - w, gy), (gx, gy + w / 2), (gx + w, gy)
        up = lambda p, k=h: (p[0], p[1] - k)
        d.polygon([up(Wp), up(Sp), Sp, Wp], fill=(240, 222, 190))
        d.polygon([up(Sp), up(Ep), Ep, Sp], fill=(196, 168, 150))
        # window (left wall) with warm light
        def on_left(u, v):
            return (lerp(Wp[0], Sp[0], u), lerp(Wp[1], Sp[1], u) - v * h)

        def on_right(u, v):
            return (lerp(Sp[0], Ep[0], u), lerp(Sp[1], Ep[1], u) - v * h)

        win = [on_left(0.48, 0.38), on_left(0.78, 0.38), on_left(0.78, 0.74), on_left(0.48, 0.74)]
        img.alpha_composite(glow_layer((W, H), [("polygon", win, (255, 200, 90, 200))], 14 * S))
        dd = ImageDraw.Draw(img)
        dd.polygon(win, fill=(255, 214, 110))
        dd.line([on_left(0.63, 0.38), on_left(0.63, 0.74)], fill=(150, 96, 60), width=2 * S)
        dd.line([on_left(0.48, 0.56), on_left(0.78, 0.56)], fill=(150, 96, 60), width=2 * S)
        door = [on_right(0.28, 0.0), on_right(0.52, 0.0), on_right(0.52, 0.62), on_right(0.28, 0.62)]
        dd.polygon(door, fill=(120, 76, 60))
        # hipped roof with an overhang
        apex = (gx, gy - h - rh)
        o = 1.22
        rW = (gx - w * o, gy - h + 4 * S)
        rS = (gx, gy + w / 2 * o - h + 4 * S)
        rE = (gx + w * o, gy - h + 4 * S)
        # chimney first, so the roof hides its base
        ch = (gx + w * 0.45, gy - h - rh * 0.55)
        dd.polygon([(ch[0] - 7 * S, ch[1] + 14 * S), (ch[0] + 7 * S, ch[1] + 14 * S),
                    (ch[0] + 7 * S, ch[1] - 22 * S), (ch[0] - 7 * S, ch[1] - 22 * S)], fill=(150, 92, 86))
        dd.polygon([rW, rS, apex], fill=(78, 120, 196))
        dd.polygon([rS, rE, apex], fill=(54, 84, 150))
        dd.line([rW, rS, rE], fill=(40, 60, 120), width=3 * S)
        dd.line([rS, apex], fill=(110, 150, 220), width=2 * S)
        smoke = [("ellipse", [ch[0] - r * S + ox * S, ch[1] - 30 * S - oy * S - r * S,
                              ch[0] + r * S + ox * S, ch[1] - 30 * S - oy * S + r * S], (220, 210, 240, 90))
                 for (ox, oy, r) in [(0, 0, 7), (8, 16, 9), (20, 34, 11)]]
        img.alpha_composite(glow_layer((W, H), smoke, 3 * S))

    tree(cx - 132 * S, cy - 4 * S, 1.15 * S)
    tree(cx - 70 * S, cy - 52 * S, 0.95 * S)
    house(cx + 52 * S, cy - 4 * S, 58 * S, 56 * S, 62 * S)
    d = ImageDraw.Draw(img)
    tree(cx + 158 * S, cy + 14 * S, 0.8 * S)
    # Signpost where the road starts, and a lantern.
    sx, sy = road0[0] + 26 * S, road0[1] + 26 * S
    d.rectangle([sx - 3 * S, sy - 40 * S, sx + 3 * S, sy], fill=(110, 74, 56))
    d.polygon([(sx - 26 * S, sy - 44 * S), (sx + 18 * S, sy - 36 * S), (sx + 26 * S, sy - 28 * S),
               (sx + 18 * S, sy - 20 * S), (sx - 26 * S, sy - 28 * S)], fill=(176, 124, 84))
    d.line([(sx - 18 * S, sy - 34 * S), (sx + 12 * S, sy - 29 * S)], fill=(120, 80, 56), width=2 * S)
    lx, ly = cx + 120 * S, cy + 52 * S
    d.rectangle([lx - 2 * S, ly - 34 * S, lx + 2 * S, ly], fill=(70, 50, 60))
    img.alpha_composite(glow_layer((W, H), [("ellipse", [lx - 30 * S, ly - 66 * S, lx + 30 * S, ly - 6 * S],
                                             (255, 190, 90, 150))], 14 * S))
    d = ImageDraw.Draw(img)
    d.ellipse([lx - 7 * S, ly - 44 * S, lx + 7 * S, ly - 30 * S], fill=(255, 226, 140))

    # --- The road of stars ------------------------------------------------
    P = [road0, (W * 0.60, H * 0.50), (W * 0.68, H * 0.04), (W * 1.04, H * 0.07)]
    width = lambda t: lerp(34, 6, t ** 0.8) * S
    soft, core = [], []
    for k in range(260):
        t = k / 259
        x, y = bezier(P, t)
        w = width(t)
        soft.append(("ellipse", [x - w * 1.9, y - w * 1.9, x + w * 1.9, y + w * 1.9], (255, 190, 90, 26)))
        core.append(("ellipse", [x - w * 0.55, y - w * 0.55, x + w * 0.55, y + w * 0.55], (255, 236, 170, 70)))
    img.alpha_composite(glow_layer((W, H), soft, 26 * S))
    img.alpha_composite(glow_layer((W, H), core, 6 * S))
    sparks = []
    for _ in range(1100):
        t = rnd.random() ** 0.95
        x, y = bezier(P, t)
        nx, ny = bezier_normal(P, t)
        off = rnd.gauss(0, 0.42) * width(t)
        sparks.append((t, x + nx * off, y + ny * off, rnd.uniform(0.5, 1.15) * lerp(8.5, 1.6, t) * S))
    sparks.sort(key=lambda s: -s[0])
    road = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    rd = ImageDraw.Draw(road)
    for t, x, y, r in sparks:
        col = rnd.choice([(255, 214, 90), (255, 232, 150), (255, 246, 214), (255, 196, 80)]) + (255,)
        if r > 4 * S:
            rd.polygon(star_points(x, y, r, r * 0.45, rot=-math.pi / 2 + rnd.uniform(-0.4, 0.4)), fill=col)
        else:
            rd.ellipse([x - r * 0.6, y - r * 0.6, x + r * 0.6, y + r * 0.6], fill=col)
    img.alpha_composite(road.filter(ImageFilter.GaussianBlur(2 * S)))
    img.alpha_composite(road)

    # Seven coloured stars travelling up the road.
    for i, col in enumerate(STAR_COLOURS):
        t = 0.19 + i * 0.118
        x, y = bezier(P, t)
        nx, ny = bezier_normal(P, t)
        lift = width(t) * 1.25 + 10 * S
        sgn = -1 if ny > 0 else 1                      # sit just above the road
        x, y = x + nx * lift * sgn, y + ny * lift * sgn
        r = lerp(30, 13, t) * S
        img.alpha_composite(glow_layer((W, H), [("ellipse", [x - r * 2.2, y - r * 2.2, x + r * 2.2, y + r * 2.2],
                                                 col + (120,))], r * 0.9))
        d = ImageDraw.Draw(img)
        draw_star(d, x, y, r, col, outline=(44, 22, 60), width=max(2, int(r * 0.16)))

    # Near clouds drifting under the island.
    near = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    nd = ImageDraw.Draw(near)
    for (x, y, s) in [(0.60, 1.03, 46), (0.80, 1.05, 60), (0.97, 0.99, 50), (0.70, 0.96, 30),
                      (0.08, 1.05, 52), (0.30, 1.07, 46), (0.45, 1.02, 34)]:
        cloud(nd, W * x, H * y, s * S, (150, 112, 190, 255), (196, 162, 222, 255))
    img.alpha_composite(near.filter(ImageFilter.GaussianBlur(1.5 * S)))

    # --- Title -------------------------------------------------------------
    tx, ty = W * 0.05, H * 0.21
    f = ImageFont.truetype(FONT_TITLE, 128 * S)
    text = "Star Road"
    l, t_, r_, b_ = ImageDraw.Draw(img).textbbox((0, 0), text, font=f)
    # glow + shadow + outline
    halo = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    ImageDraw.Draw(halo).text((tx, ty), text, font=f, fill=(255, 200, 110, 120),
                              stroke_width=10 * S, stroke_fill=(255, 190, 100, 120))
    img.alpha_composite(halo.filter(ImageFilter.GaussianBlur(22 * S)))
    shadow = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    ImageDraw.Draw(shadow).text((tx + 5 * S, ty + 8 * S), text, font=f, fill=(12, 6, 30, 200),
                                stroke_width=6 * S, stroke_fill=(12, 6, 30, 200))
    img.alpha_composite(shadow.filter(ImageFilter.GaussianBlur(3 * S)))
    d = ImageDraw.Draw(img)
    d.text((tx, ty), text, font=f, fill=(58, 24, 70), stroke_width=6 * S, stroke_fill=(58, 24, 70))
    mask = Image.new("L", (W, H), 0)
    ImageDraw.Draw(mask).text((tx, ty), text, font=f, fill=255)
    gold = gradient_stops(W, H, [(0.0, (255, 250, 214)), ((ty + t_) / H, (255, 246, 200)),
                                 ((ty + (t_ + b_) / 2) / H, (255, 214, 96)), ((ty + b_) / H, (240, 150, 52)),
                                 (1.0, (240, 150, 52))]).convert("RGBA")
    img.paste(gold, (0, 0), mask)
    # a twinkle on the S
    tw = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    four_point(ImageDraw.Draw(tw), tx + l + 30 * S, ty + t_ + 10 * S, 20 * S, (255, 255, 240, 255))
    img.alpha_composite(tw.filter(ImageFilter.GaussianBlur(4 * S)))
    img.alpha_composite(tw)

    d = ImageDraw.Draw(img)
    sub = ImageFont.truetype(FONT_UI, 31 * S)
    sub.set_variation_by_name("SemiBold")
    sy0 = ty + b_ + 30 * S
    d.text((tx + 6 * S, sy0), "A native 3DS port of the 1996 SNES RPG", font=sub, fill=(236, 226, 255))

    pill = ImageFont.truetype(FONT_UI, 21 * S)
    pill.set_variation_by_name("Bold")
    px0, py0 = tx + 6 * S, sy0 + 62 * S
    for label, fill, fg in [("NEW 3DS  ·  OLD 3DS", (255, 210, 90), (50, 22, 64)),
                            ("BRING YOUR OWN ROM", (60, 36, 110), (236, 226, 255))]:
        tw_ = d.textlength(label, font=pill)
        box = [px0, py0, px0 + tw_ + 36 * S, py0 + 42 * S]
        d.rounded_rectangle(box, radius=21 * S, fill=fill,
                            outline=(255, 222, 130) if fill[0] < 100 else None, width=2 * S)
        d.text((px0 + 18 * S, py0 + 21 * S), label, font=pill, fill=fg, anchor="lm")
        px0 = box[2] + 14 * S

    # Vignette and rounded corners.
    vig = Image.new("L", (W, H), 0)
    ImageDraw.Draw(vig).rounded_rectangle([-W * 0.05, -H * 0.1, W * 1.05, H * 1.1], radius=H * 0.5, fill=255)
    vig = vig.filter(ImageFilter.GaussianBlur(70 * S))
    dark = Image.new("RGBA", (W, H), (6, 4, 20, 255))
    img = Image.composite(img, dark, vig.point(lambda v: int(110 + v * (145 / 255))))
    out = img.resize((W // S, H // S), Image.LANCZOS)
    corner = Image.new("L", out.size, 0)
    ImageDraw.Draw(corner).rounded_rectangle([0, 0, out.size[0] - 1, out.size[1] - 1], radius=22, fill=255)
    out.putalpha(corner)
    out.save(os.path.join(OUT, "hero.png"), optimize=True)
    return out


def make_jingle():
    rate = 22050
    notes = [(0.00, 784.0), (0.18, 987.8), (0.36, 1174.7), (0.54, 1568.0), (0.90, 1318.5), (1.08, 1568.0)]
    n = int(rate * 2.4)
    buf = [0.0] * n
    for t0, f in notes:
        s0 = int(t0 * rate)
        for i in range(int(rate * 1.2)):
            if s0 + i >= n:
                break
            t = i / rate
            env = math.exp(-t * 4.0) * min(1.0, t * 200)
            v = math.sin(2 * math.pi * f * t) + 0.35 * math.sin(2 * math.pi * f * 2.01 * t) * math.exp(-t * 7)
            buf[s0 + i] += 0.22 * env * v
    with wave.open(os.path.join(OUT, "banner.wav"), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(b"".join(struct.pack("<h", int(max(-1, min(1, s)) * 32767)) for s in buf))


if __name__ == "__main__":
    os.makedirs(OUT, exist_ok=True)
    make_icon()
    make_banner()
    make_jingle()
    make_hero()
    print("wrote assets/icon.png, assets/banner.png, assets/banner.wav, assets/hero.png")
