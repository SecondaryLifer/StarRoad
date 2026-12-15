#!/usr/bin/env python3
"""Draw the app icon, HOME-menu banner and banner jingle (original art).

Everything is drawn from code here -- no game graphics or audio -- so the
outputs can ship with public builds:

    assets/icon.png     48x48   SMDH icon
    assets/banner.png   256x128 HOME menu banner
    assets/banner.wav   ~2.5 s  banner jingle (synthesized bells)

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
    title("SUPER MARIO RPG", 22, H * 0.42, (255, 222, 90), 2)
    title("on 3DS  -  test build", 11, H * 0.68, (235, 225, 255), 1)
    out = img.resize((256, 128), Image.LANCZOS).convert("RGB")
    out.save(os.path.join(OUT, "banner.png"))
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
    print("wrote assets/icon.png, assets/banner.png, assets/banner.wav")
