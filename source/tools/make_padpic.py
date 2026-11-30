#!/usr/bin/env python3
"""Draws the controller picture of the Controls window (pad_standard.bin) from scratch: an arcade stick panel with a ball-top stick, six
buttons (X Y Z over A B C), and the two small Start and Coin buttons. No artwork of anybody else is used. Needs Pillow.
   python3 tools/make_padpic.py        (run in the source folder; rewrites the pad_*.bin files and prints the hotspot table for dialogs.c)
pad_*.bin: int32 width, int32 height, then zlib of the width x height pixels as premultiplied B, G, R, A bytes."""
import struct, zlib
from PIL import Image, ImageDraw, ImageFont, ImageFilter, ImageChops

W, H, S = 560, 288, 6      # the drawing is made on a 560 x 288 grid (the coordinates below), at S times; the picture kept is K times the grid
K = 3
FONT = "/usr/share/fonts/opentype/inter/Inter-ExtraBold.otf"

# Button centres on the 560 x 288 picture.
POS = {
    "Up": (138, 84), "Down": (138, 162), "Left": (98, 123), "Right": (178, 123),
    "A": (326, 176), "B": (384, 176), "C": (442, 176), "G": (500, 176),
    "X": (298, 112), "Y": (356, 112), "Z": (414, 112), "H": (472, 112),
    "Start": (240, 52), "Mode": (186, 52),
}
ORDER = ["Up", "Down", "Left", "Right", "A", "B", "C", "X", "Y", "Z", "Start", "Mode", "G", "H"]

def vgrad(w, h, top, bot):
    g = Image.new("RGB", (1, 256))
    for y in range(256):
        t = y / 255
        g.putpixel((0, y), tuple(int(top[i] + (bot[i] - top[i]) * t) for i in range(3)))
    return g.resize((w, h), Image.BILINEAR)

def render(out_name, COL, LAB, SKIP=(), MOVE={}):
    w, h = W * S, H * S
    img = Image.new("RGBA", (w, h), (0, 0, 0, 0))

    # panel (no drop shadow round it: it showed as a dark band under the picture in every theme)
    pm = Image.new("L", (w, h), 0)
    ImageDraw.Draw(pm).rounded_rectangle((8 * S, 8 * S, 552 * S, 270 * S), radius=30 * S, fill=255)
    panel = vgrad(w, h, (70, 74, 84), (28, 30, 36)).convert("RGBA"); panel.putalpha(pm)
    img = Image.alpha_composite(img, panel)
    d = ImageDraw.Draw(img)
    # bevel: a lighter edge on top, a darker inner border
    d.rounded_rectangle((8 * S, 8 * S, 552 * S, 270 * S), radius=30 * S, outline=(120, 126, 140, 255), width=2 * S)
    d.rounded_rectangle((16 * S, 16 * S, 544 * S, 262 * S), radius=24 * S, outline=(18, 19, 24, 255), width=2 * S)
    # screws
    for sx, sy in ((30, 30), (530, 30), (30, 250), (530, 250)):
        d.ellipse(((sx - 5) * S, (sy - 5) * S, (sx + 5) * S, (sy + 5) * S), fill=(150, 154, 164, 255), outline=(30, 32, 38, 255), width=S)
        d.line(((sx - 3) * S, (sy - 3) * S, (sx + 3) * S, (sy + 3) * S), fill=(40, 42, 48, 255), width=S)

    # joystick: gate plate, direction arrows, shaft and ball
    cx, cy = 105, 144     # level with the middle of the two rows of fire buttons (112 and 176)
    d.ellipse(((cx - 66) * S, (cy - 66) * S, (cx + 66) * S, (cy + 66) * S), fill=(20, 21, 26, 255), outline=(96, 100, 112, 255), width=2 * S)
    d.ellipse(((cx - 58) * S, (cy - 58) * S, (cx + 58) * S, (cy + 58) * S), outline=(48, 50, 58, 255), width=S)
    def tri(p, dx, dy):
        x, y = p
        px, py = -dy, dx
        pts = [(x + dx * 7 + 0, y + dy * 7 + 0), (x - dx * 5 + px * 7, y - dy * 5 + py * 7), (x - dx * 5 - px * 7, y - dy * 5 - py * 7)]
        d.polygon([(a * S, b * S) for a, b in pts], fill=(130, 136, 150, 255))
    tri((cx, cy - 50), 0, -1); tri((cx, cy + 50), 0, 1); tri((cx - 50, cy), -1, 0); tri((cx + 50, cy), 1, 0)
    # shaft (seen a little from above) and the ball
    d.ellipse(((cx - 15) * S, (cy - 15) * S, (cx + 15) * S, (cy + 15) * S), fill=(40, 42, 50, 255))
    ball = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    bd = ImageDraw.Draw(ball)
    R = 30
    bd.ellipse(((cx - R) * S, (cy - R) * S, (cx + R) * S, (cy + R) * S), fill=(205, 28, 36, 255))
    for k in range(1, 12):                                    # a darker rim, a lighter centre
        r = R - k * 2
        t = k / 12
        bd.ellipse(((cx - r - 3) * S, (cy - r - 5) * S, (cx + r - 3) * S, (cy + r - 5) * S), fill=(int(205 + 40 * t), int(28 + 60 * t), int(36 + 50 * t), 255))
    bd.ellipse(((cx - 17) * S, (cy - 24) * S, (cx - 5) * S, (cy - 14) * S), fill=(255, 235, 235, 200))
    cm = Image.new("L", (w, h), 0); ImageDraw.Draw(cm).ellipse(((cx - R) * S, (cy - R) * S, (cx + R) * S, (cy + R) * S), fill=255)      # the ball stays a true circle: the shading is cut to it
    ball.putalpha(ImageChops.multiply(ball.getchannel("A"), cm))
    sb = Image.new("L", (w, h), 0); ImageDraw.Draw(sb).ellipse(((cx - R + 3) * S, (cy - R + 7) * S, (cx + R + 3) * S, (cy + R + 7) * S), fill=120)
    sb = sb.filter(ImageFilter.GaussianBlur(4 * S)); sh2 = Image.new("RGBA", (w, h), (0, 0, 0, 255)); sh2.putalpha(sb)
    img = Image.alpha_composite(img, sh2); img = Image.alpha_composite(img, ball)
    d = ImageDraw.Draw(img)

    # six buttons: X Y Z in blue, A B C in red, each with its letter
    font = ImageFont.truetype(FONT, 21 * S)
    for name in ("X", "Y", "Z", "H", "A", "B", "C", "G"):
        if name in SKIP: continue                           # a spot this board has no button at
        x, y = MOVE.get(name, POS[name])                     # (or put somewhere else)
        r = 25
        base = COL[name]
        light = tuple(min(255, c + 60) for c in base)
        dark = tuple(int(c * 0.45) for c in base)
        d.ellipse(((x - r - 3) * S, (y - r - 1) * S, (x + r + 3) * S, (y + r + 5) * S), fill=(10, 10, 14, 255))      # well + shadow
        d.ellipse(((x - r) * S, (y - r) * S, (x + r) * S, (y + r) * S), fill=dark)
        for k in range(0, 10):
            rr = r - k * 1.4
            t = k / 9
            col = tuple(int(base[i] * (1 - t) + light[i] * t) for i in range(3))
            d.ellipse(((x - rr) * S, (y - rr - 1.2 * k / 3) * S, (x + rr) * S, (y + rr - 1.2 * k / 3) * S), fill=col + (255,))
        shown = LAB[name]      # the buttons are numbered like FinalBurn Neo's fire buttons
        sw = int(1.2 * S)
        l, tp, rr_, bt = d.textbbox((0, 0), shown, font=font, stroke_width=sw)       # the real extent of the word, outline included: centered on the button's face
        d.text((x * S - (l + rr_) / 2, (y - 2) * S - (tp + bt) / 2), shown, font=font, fill=(255, 255, 255, 255), stroke_width=sw, stroke_fill=(0, 0, 0, 255))      # white, with a black outline

    # Start and Coin: small flat buttons with a tiny label under each
    small = ImageFont.truetype(FONT, 14 * S)
    for name, col, label in (("Start", (236, 236, 240), "START"), ("Mode", (230, 170, 40), "COIN")):
        x, y = POS[name]
        d.rounded_rectangle(((x - 22) * S, (y - 11) * S, (x + 22) * S, (y + 11) * S), radius=11 * S, fill=(8, 8, 12, 255))
        d.rounded_rectangle(((x - 18) * S, (y - 8) * S, (x + 18) * S, (y + 8) * S), radius=8 * S, fill=col + (255,))
        tw = d.textlength(label, font=small)
        d.text((x * S - tw / 2, (y + 14) * S), label, font=small, fill=(190, 196, 210, 255))

    OW, OH = W * K, H * K
    out = img.resize((OW, OH), Image.LANCZOS)
    px = out.load()
    raw = bytearray()
    for y in range(OH):
        for x in range(OW):
            r, g, b, a = px[x, y]
            raw += bytes((b * a // 255, g * a // 255, r * a // 255, a))      # premultiplied, B G R A
    open(out_name, "wb").write(struct.pack("<ii", OW, OH) + zlib.compress(bytes(raw), 9))
    if out_name == "pad_standard.bin":
        print("static const short input_hotspot[PAD_KEYS][2] =\n{")
        for n in ORDER:
            print("  { %d, %d }, /* %s */" % (round(POS[n][0] * 1000 / W), round(POS[n][1] * 1000 / H), n))
        print("};")

RED, YELLOW, GREEN, BLUE, PURPLE = (216, 70, 40), (232, 184, 36), (52, 150, 90), (52, 112, 220), (150, 92, 200)

STD = {"A": "B1", "B": "B2", "C": "B3", "G": "B7", "X": "B4", "Y": "B5", "Z": "B6", "H": "B8"}      # the buttons are numbered like FinalBurn Neo's fire buttons
NEO = dict(STD, A="A", B="B", C="C", G="D", X="AB", Y="CD", Z="ABC", H="BCD")      # the names on the picture only (what each button is mapped to is not changed by them): bottom row A B C D, top row the macros AB CD ABC BCD
CAP = dict(STD, A="LK", B="MK", X="LP", Y="MP", C="HK", Z="HP", G="3K", H="3P")        # (B7 and B8: the core's macros for three kicks and three punches)
SEG = dict(STD, A="A", B="B", C="C", X="X", Y="Y", Z="Z", G="L", H="R")                                        # six buttons (Sega Mega Drive / Genesis pad): A B C under X Y Z                                  # six buttons (Capcom): light, medium, heavy punch and kick

def main():
    # the buttons are named A B C X Y Z G H here: B1 B2 B5 B3 B4 B6 B7 B8
    render("pad_standard.bin", {"A": RED, "B": RED, "C": RED, "X": BLUE, "Y": BLUE, "Z": BLUE, "G": (52, 140, 90), "H": (52, 140, 90)}, STD)      # no game / a layout not known: as it was
    render("pad_neogeo.bin", {"A": RED, "B": YELLOW, "C": GREEN, "G": BLUE, "X": PURPLE, "Y": PURPLE, "Z": PURPLE, "H": PURPLE}, NEO)         # four buttons (Neo Geo): A red, B yellow, C green, D blue (bottom row), the four macros purple (top row)
    # Atomiswave: five buttons A B C D E (KOF XI shows them as A C E over B D): drawn at the spots X Y Z over A B, the rest left out
    render("pad_atomiswave.bin", {"X": RED, "Y": GREEN, "Z": PURPLE, "A": YELLOW, "B": BLUE}, {"X": "A", "Y": "C", "Z": "E", "A": "B", "B": "D"}, SKIP=("H", "C", "G"), MOVE={"A": (POS["X"][0], POS["A"][1]), "B": (POS["Y"][0], POS["B"][1])})      # B under A, D under C
    SIX = {"A": RED, "X": RED, "B": GREEN, "Y": GREEN, "C": BLUE, "Z": BLUE, "G": PURPLE, "H": PURPLE}
    render("pad_capcom.bin", SIX, CAP)
    SANWA_GREEN = (0x00, 0xD3, 0x36)                             # the green of the Sanwa OBSF-30 button (#00d336)
    SEGA_COL = dict(SIX, A=SANWA_GREEN, B=SANWA_GREEN, C=SANWA_GREEN, X=SANWA_GREEN, Y=SANWA_GREEN, Z=SANWA_GREEN)      # all six buttons of the pad in that green (B7 and B8 stay purple)
    render("pad_sega.bin", SEGA_COL, SEG)                                                                                                                   # the same colors with the Sega names               # six buttons (Capcom, Sega): B1 B3 red, B2 B4 green, B5 B6 blue, B7 B8 as on four

main()
