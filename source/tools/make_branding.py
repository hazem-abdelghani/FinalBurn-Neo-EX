#!/usr/bin/env python3
"""Draws the program's icon (fbnex.ico) and logo (logo_fbnex.png) from scratch: an original flame mark: the warm flame with blue fire around it, no artwork of FinalBurn Neo,
Sega or anybody else. Needs Pillow. The lettering is Inter ExtraBold (SIL Open Font License), drawn into the pictures.
   python3 tools/make_branding.py            (run in the source folder; rewrites fbnex.ico and logo_fbnex.png)"""
import sys
from PIL import Image, ImageDraw, ImageFont, ImageFilter, ImageChops

FONT = "/usr/share/fonts/opentype/inter/Inter-ExtraBold.otf"

def bez(p0, p1, p2, p3, n=40):
    out = []
    for i in range(n + 1):
        t = i / n; u = 1 - t
        out.append((u**3*p0[0] + 3*u*u*t*p1[0] + 3*u*t*t*p2[0] + t**3*p3[0],
                    u**3*p0[1] + 3*u*u*t*p1[1] + 3*u*t*t*p2[1] + t**3*p3[1]))
    return out

def flame_points():
    """The flame in a unit box (y down): a main tongue leaning right, a smaller one on the left, a round belly."""
    pts = []
    pts += bez((0.50, 1.00), (0.18, 1.00), (0.04, 0.74), (0.14, 0.48))          # belly, left side up
    pts += bez((0.14, 0.48), (0.18, 0.38), (0.26, 0.34), (0.30, 0.20))          # up to the small left tongue
    pts += bez((0.30, 0.20), (0.40, 0.30), (0.40, 0.42), (0.40, 0.46))          # its inner edge down into the valley
    pts += bez((0.40, 0.46), (0.40, 0.24), (0.56, 0.12), (0.70, 0.00))          # the main tongue climbing right
    pts += bez((0.70, 0.00), (0.74, 0.20), (0.96, 0.40), (0.96, 0.66))          # its outer edge and the right side
    pts += bez((0.96, 0.66), (0.96, 0.88), (0.76, 1.00), (0.50, 1.00))          # belly, right side down
    return pts

def grad(size, top, bottom):
    g = Image.new("RGB", (1, 256))
    for y in range(256):
        t = y / 255
        g.putpixel((0, y), tuple(int(top[i] + (bottom[i] - top[i]) * t) for i in range(3)))
    return g.resize(size, Image.BILINEAR)

# The flame: the original warm flame (red-orange, amber, pale yellow) in front, with one bigger layer of blue fire behind and around it.
BLUE_LAYERS = [(1.00, (52, 124, 246), (18, 62, 190))]          # (size, top color, bottom color): one layer of blue fire
WARM_LAYERS = [(0.70, (255, 92, 28), (214, 30, 24)), (0.47, (255, 205, 60), (255, 128, 20)), (0.24, (255, 250, 205), (255, 214, 90))]

def flame(size, scale=1.0, cx=0.5, bottom=1.0):
    """RGBA flame image of `size` px: two blue layers behind and around the warm three-layer flame, with a soft blue glow."""
    S = 4
    W = size * S
    out = Image.new("RGBA", (W, W), (0, 0, 0, 0))
    base = flame_points()
    glow = Image.new("L", (W, W), 0)
    ImageDraw.Draw(glow).polygon([(W * (cx + (x - 0.5) * scale), W * (bottom - (1.0 - y) * scale)) for x, y in base], fill=140)
    glow = glow.filter(ImageFilter.GaussianBlur(W * 0.022))          # (the flame is drawn smaller than its picture, so the glow has room and is not cut off at the edges)
    halo = Image.new("RGBA", (W, W), (60, 140, 255, 255))
    halo.putalpha(glow)
    out = Image.alpha_composite(out, halo)
    for k, (sc, top, bot) in enumerate(BLUE_LAYERS + WARM_LAYERS):
        m = Image.new("L", (W, W), 0)
        s_ = scale * sc
        pts = [(W * (cx + (x - 0.5) * s_), W * (bottom - (1.0 - y) * s_ - (0.0 if k < 1 else 0.012 * k * scale))) for x, y in base]
        ImageDraw.Draw(m).polygon(pts, fill=255)
        col = grad((W, W), top, bot).convert("RGBA")
        col.putalpha(m)
        out = Image.alpha_composite(out, col)
    return out.resize((size, size), Image.LANCZOS)

def rounded_bg(size):
    S = 4
    W = size * S
    m = Image.new("L", (W, W), 0)
    ImageDraw.Draw(m).rounded_rectangle((0, 0, W - 1, W - 1), radius=int(W * 0.22), fill=255)
    bg = grad((W, W), (22, 44, 108), (8, 16, 52)).convert("RGBA")
    # a soft glow behind the flame
    glow = Image.new("L", (W, W), 0)
    ImageDraw.Draw(glow).ellipse((W * 0.15, W * 0.2, W * 0.85, W * 0.95), fill=110)
    glow = glow.filter(ImageFilter.GaussianBlur(W * 0.07))
    bg = Image.composite(Image.new("RGBA", (W, W), (255, 120, 30, 255)), bg, glow)
    bg.putalpha(ImageChops.multiply(m, Image.new("L", (W, W), 255)))
    return bg.resize((size, size), Image.LANCZOS)

def icon(size):
    """The flame alone, on a transparent ground."""
    return flame(size, scale=0.86, cx=0.5, bottom=0.93)

def darker(c, k=0.42):
    return (int(c[0] * k), int(c[1] * k), int(c[2] * k), 255)

def logo(w=900, h=199):
    """The flame, then FinalBurn Neo EX in four colors, all one size; each word has an outline of its own color, darker."""
    S = 2
    img = Image.new("RGBA", (w * S, h * S), (0, 0, 0, 0))
    fs_ = int(h * 0.977)                                           # the flame's own picture: the flame fills 86 % of it, the rest is room for its glow
    fm = flame(fs_ * S, scale=0.86, cx=0.5, bottom=0.93)
    img.alpha_composite(fm, (int(w * 0.01) * S, int(h * 0.012) * S))
    d = ImageDraw.Draw(img)
    x0 = int(w * 0.01 + fs_ + 8) * S
    words = (("Final", (0x00, 0x72, 0xBC, 255)), ("Burn", (0xFF, 0x00, 0x00, 255)), (" Neo", (0xF7, 0x94, 0x1D, 255)), (" EX", (0xF4, 0xE0, 0x03, 255)))
    fs = int(h * 0.56) * S
    sw = max(3 * S, int(fs * 0.05))                               # the outline's width follows the lettering
    while True:
        font = ImageFont.truetype(FONT, fs)
        total = sum(d.textlength(t, font=font) for t, c in words)
        if total + 2 * sw <= w * S - x0 - 14 * S: break          # all of it, outline included, must fit in the picture
        fs -= 2 * S
        sw = max(3 * S, int(fs * 0.05))
    base = int(h * 0.78) * S                                      # the base line the words stand on
    xs, x = [], x0
    for t, c in words:
        xs.append(x)
        x += d.textlength(t, font=font)
    for (t, c), xw in zip(words, xs):                             # all the outlines first, so no word's outline covers the letters of the one before it
        d.text((xw, base), t, font=font, fill=darker(c), stroke_width=sw, stroke_fill=darker(c), anchor="ls")
    for (t, c), xw in zip(words, xs):
        d.text((xw, base), t, font=font, fill=c, anchor="ls")
    return img.resize((w, h), Image.LANCZOS)

if __name__ == "__main__":
    sizes = [256, 128, 64, 48, 32, 24, 16]
    base = icon(256)
    frames = [icon(s) for s in sizes]
    frames[0].save("fbnex.ico", format="ICO", sizes=[(s, s) for s in sizes], append_images=frames[1:])
    logo().save("logo_fbnex.png")
    icon(256).save("/tmp/icon_preview.png")
    print("fbnex.ico, logo_fbnex.png written")
