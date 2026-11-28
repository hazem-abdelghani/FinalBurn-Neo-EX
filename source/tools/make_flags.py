# Draws the flag of Asia (images/flags/Flag_Asia.png, 32x22). Run: python3 tools/make_flags.py
from PIL import Image, ImageDraw
import os
S = 8; W, H = 32, 22
out = os.path.join(os.path.dirname(__file__), '..', 'images', 'flags')

def new():
    im = Image.new('RGBA', (W * S, H * S), (255, 255, 255, 255)); return im, ImageDraw.Draw(im)
def save(im, name):
    im.resize((W, H), Image.LANCZOS).convert('P', palette=Image.ADAPTIVE, colors=64).save(os.path.join(out, 'Flag_%s.png' % name))
def hbands(name, cols, w=None):
    im, d = new(); tot = sum(w or [1] * len(cols)); y = 0
    for c, k in zip(cols, w or [1] * len(cols)):
        h = H * S * k / tot; d.rectangle([0, y, W * S, y + h], fill=c); y += h
    save(im, name)
def vbands(name, cols):
    im, d = new()
    for i, c in enumerate(cols): d.rectangle([i * W * S / len(cols), 0, (i + 1) * W * S / len(cols), H * S], fill=c)
    save(im, name)

# Asia: a gold sun with rays on blue
import math
im, d = new(); d.rectangle([0, 0, W * S, H * S], fill='#0B3C8C')
cx, cy = W * S / 2, H * S / 2
for k in range(12):
    a = k * math.pi / 6
    d.polygon([(cx + 4.6 * S * math.cos(a - .13), cy + 4.6 * S * math.sin(a - .13)), (cx + 10 * S * math.cos(a), cy + 10 * S * math.sin(a)), (cx + 4.6 * S * math.cos(a + .13), cy + 4.6 * S * math.sin(a + .13))], fill='#FFC72C')
d.ellipse([cx - 4.4 * S, cy - 4.4 * S, cx + 4.4 * S, cy + 4.4 * S], fill='#FFC72C'); save(im, 'Asia')
