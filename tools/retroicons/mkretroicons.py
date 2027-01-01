#!/usr/bin/env python3
"""Draw the Retro theme's file, folder and app icons.

Every icon is drawn here, by the functions below: ink outlines, and the
theme's cream, yellow, teal and orange. Nobody else's artwork is used.

Each function draws on a square of 1000 x 1000 units with Pen(small); it is
then made 48 pixels wide, and the file icons 16 pixels too, for which `small`
asks for thicker lines and fewer details. The result is a 32-bit BMP with
alpha in src/themes/retro/icons, which is in git: run this only to change
an icon. Needs Pillow.

    python3 tools/retroicons/mkretroicons.py [folder for the BMPs]
"""
import math
import os
import struct
import sys

from PIL import Image, ImageDraw

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUT = os.path.join(ROOT, 'src', 'themes', 'retro', 'icons')

CREAM = (0xFD, 0xFA, 0xE7, 255)
SHADE = (0xE6, 0xDD, 0xB8, 255)
YELLOW = (0xFD, 0xBE, 0x11, 255)
TEAL = (0x01, 0xC9, 0xAD, 255)
ORANGE = (0xF8, 0x5C, 0x2B, 255)
INK = (0, 0, 0, 255)


class Pen:
    """A 1000 x 1000 picture and its line width. Shapes are filled, with an
    ink outline inside their edge."""

    def __init__(self, small):
        self.small = small
        self.lw = 66 if small else 30
        self.im = Image.new('RGBA', (1000, 1000), (0, 0, 0, 0))
        self.d = ImageDraw.Draw(self.im)

    def line(self, points, width=None, fill=INK):
        """A line with round ends and corners."""
        w = width or self.lw
        self.d.line(points, fill=fill, width=int(w))
        for x, y in points:
            self.d.ellipse((x - w / 2, y - w / 2, x + w / 2, y + w / 2), fill=fill)

    def poly(self, points, fill, width=None):
        self.d.polygon(points, fill=fill)
        self.line(points + [points[0]], width)

    def rect(self, x0, y0, x1, y1, fill, radius=0, width=None):
        w = self.lw if width is None else width

        def blob(x0, y0, x1, y1, r, colour):
            r = max(0, min(r, (x1 - x0) // 2, (y1 - y0) // 2))
            self.d.rectangle((x0 + r, y0, x1 - r, y1), fill=colour)
            self.d.rectangle((x0, y0 + r, x1, y1 - r), fill=colour)
            if r:
                for cx, cy in ((x0 + r, y0 + r), (x1 - r, y0 + r), (x0 + r, y1 - r), (x1 - r, y1 - r)):
                    self.d.ellipse((cx - r, cy - r, cx + r, cy + r), fill=colour)
        blob(x0, y0, x1, y1, radius, INK)
        blob(x0 + w, y0 + w, x1 - w, y1 - w, radius - w, fill)

    def disc(self, cx, cy, r, fill, width=None):
        w = self.lw if width is None else width
        self.d.ellipse((cx - r, cy - r, cx + r, cy + r), fill=INK)
        r -= w
        self.d.ellipse((cx - r, cy - r, cx + r, cy + r), fill=fill)

    def curve(self, f, a, b, width=None, fill=INK):
        self.line([f(a + (b - a) * i / 40) for i in range(41)], width, fill)


# ---- files and folders (48 and 16 pixels) -----------------------------------

def folder(p):
    p.poly([(70, 240), (110, 190), (400, 190), (470, 290), (930, 290), (930, 820), (70, 820)], YELLOW)
    p.line([(70, 400), (930, 400)])


def folder_open(p):
    p.poly([(90, 200), (390, 200), (460, 300), (840, 300), (840, 800), (90, 800)], ORANGE)
    p.poly([(230, 450), (960, 450), (840, 830), (90, 830)], YELLOW)


def sheet(p, fill=CREAM):
    """A page with its corner turned down."""
    p.poly([(190, 70), (600, 70), (820, 290), (820, 930), (190, 930)], fill)
    p.poly([(600, 70), (820, 290), (600, 290)], SHADE)


def text_lines(p, x0, x1, ys):
    for i, y in enumerate(ys):
        p.line([(x0, y), (x1 if i < len(ys) - 1 else (x0 + x1) // 2, y)], p.lw * 0.9)


def file(p):
    sheet(p)
    text_lines(p, 330, 680, (510, 700) if p.small else (430, 540, 650, 760))


def pdf(p):
    sheet(p)
    p.rect(90, 520, 910, 780, ORANGE, 30)
    if p.small:
        p.line([(260, 650), (740, 650)], 70, CREAM)
        return
    w = 34                                      # P D F, in strokes
    p.line([(250, 720), (250, 580), (330, 580), (355, 615), (330, 650), (250, 650)], w, CREAM)
    p.line([(450, 580), (450, 720), (520, 720), (560, 685), (560, 615), (520, 580), (450, 580)], w, CREAM)
    p.line([(750, 580), (660, 580), (660, 720)], w, CREAM)
    p.line([(660, 650), (730, 650)], w, CREAM)


def image(p):
    p.rect(60, 150, 940, 850, CREAM, 50)
    m = 130 if p.small else 150
    p.d.rectangle((m, m + 90, 1000 - m, 910 - m), fill=TEAL)
    p.disc(690, 380, 90, YELLOW, 0)
    p.poly([(m, 760), (370, 430), (560, 660), (650, 570), (1000 - m, 760)], ORANGE)


def archive(p):
    """A parcel with tape."""
    p.poly([(110, 330), (230, 150), (770, 150), (890, 330)], ORANGE)
    p.rect(95, 315, 905, 880, YELLOW)
    p.d.rectangle((430, 180 if not p.small else 210, 570, 320), fill=CREAM)
    p.rect(415, 315, 585, 560, CREAM)


def bin_(p, full):
    if full:
        p.poly([(300, 290), (260, 130), (420, 60), (540, 150), (690, 90), (760, 290)], CREAM)
        if not p.small:
            p.line([(420, 60), (450, 200)], 22)
            p.line([(690, 90), (610, 220)], 22)
    p.poly([(190, 300), (810, 300), (740, 930), (260, 930)], TEAL)
    p.rect(120, 230, 880, 350, YELLOW, 40)
    if not full:
        p.line([(400, 225), (420, 130), (580, 130), (600, 225)])
    for x, dx in ((370, 15), (500, 0), (630, -15)) if not p.small else ((400, 10), (600, -10)):
        p.line([(x, 460), (x + dx, 810)])


def trash(p):
    bin_(p, False)


def trash_full(p):
    bin_(p, True)


def executable(p):
    """A cog."""
    points = []
    teeth = 8
    for i in range(teeth):
        for off, r in ((-0.30, 330), (-0.19, 440), (0.19, 440), (0.30, 330)):
            a = (i + off) * 2 * math.pi / teeth
            points.append((500 + r * math.sin(a), 500 - r * math.cos(a)))
    p.poly(points, YELLOW)
    p.disc(500, 500, 150, CREAM)


# ---- apps (48 pixels) -------------------------------------------------------

def screen(p, glass):
    p.poly([(400, 740), (600, 740), (660, 900), (340, 900)], YELLOW)
    p.line([(270, 905), (730, 905)], 44)
    p.rect(60, 110, 940, 770, CREAM, 70)
    p.rect(150, 200, 850, 680, glass, 30)


def window(p, title):
    p.rect(60, 120, 940, 880, CREAM, 30)
    p.rect(60, 120, 940, 290, title, 30)
    for x in (740, 830):
        p.disc(x, 205, 34, CREAM, 14)


def appman(p):
    """A box, and an app on its way into it."""
    p.poly([(120, 560), (880, 560), (820, 920), (180, 920)], YELLOW)
    p.line([(120, 560), (310, 560), (370, 690), (630, 690), (690, 560), (880, 560)])
    p.poly([(420, 80), (580, 80), (580, 290), (710, 290), (500, 530), (290, 290), (420, 290)], TEAL)


def leptgp(p):
    """The chequered flag."""
    p.line([(170, 90), (170, 930)], 60)

    def at(u, v):
        return (190 + 700 * u, 130 + 450 * v + 55 * math.sin(u * 2 * math.pi))
    edge = [at(i / 40, 0) for i in range(41)] + [at(1 - i / 40, 1) for i in range(41)]
    p.d.polygon(edge, fill=CREAM)
    for r in range(4):
        for c in range(6):
            if (r + c) % 2 == 0:
                side = [at((c + i / 8) / 6, r / 4) for i in range(9)]
                side += [at((c + 1 - i / 8) / 6, (r + 1) / 4) for i in range(9)]
                p.d.polygon(side, fill=INK if r % 2 else ORANGE)
    p.line(edge + [edge[0]])


def doom(p):
    """A horned face."""
    for s in (-1, 1):
        p.poly([(500 + s * 200, 330), (500 + s * 400, 80), (500 + s * 420, 330), (500 + s * 330, 480)], CREAM)
    p.poly([(230, 300), (770, 300), (840, 520), (740, 790), (600, 920), (400, 920), (260, 790), (160, 520)],
           ORANGE)
    for s in (-1, 1):
        p.poly([(500 + s * 70, 540), (500 + s * 260, 430), (500 + s * 220, 590)], YELLOW)
    p.poly([(320, 700), (680, 700), (620, 820), (380, 820)], INK)
    for x in (390, 500, 610):
        p.d.polygon([(x - 45, 695), (x + 45, 695), (x, 775)], fill=CREAM)


def pencil(p, tip, end, width):
    (x0, y0), (x1, y1) = tip, end
    n = math.hypot(x1 - x0, y1 - y0)
    ux, uy = (x1 - x0) / n, (y1 - y0) / n
    vx, vy = -uy * width / 2, ux * width / 2

    def at(along, side):
        return (x0 + ux * along + vx * side, y0 + uy * along + vy * side)
    k = width * 1.1
    p.poly([at(0, 0), at(k, 1), at(k, -1)], CREAM)
    p.poly([at(k, 1), at(n - 110, 1), at(n - 110, -1), at(k, -1)], YELLOW)
    p.poly([at(n - 110, 1), at(n, 1), at(n, -1), at(n - 110, -1)], ORANGE)
    p.disc(x0 + ux * 26, y0 + uy * 26, 24, INK, 0)


def edit(p):
    p.poly([(100, 70), (720, 70), (720, 930), (100, 930)], CREAM)
    text_lines(p, 210, 610, (230, 350, 470, 590))
    pencil(p, (430, 850), (880, 270), 150)


def mdedit(p):
    """A window with a heading mark and text."""
    window(p, TEAL)
    for x in (230, 330):
        p.line([(x + 15, 400), (x - 15, 640)], 40, ORANGE)
    for y in (470, 570):
        p.line([(180, y), (380, y)], 40, ORANGE)
    p.line([(490, 430), (820, 430)])
    p.line([(490, 520), (820, 520)])
    p.line([(490, 610), (700, 610)])
    p.line([(180, 760), (820, 760)])


def monitor(p):
    window(p, ORANGE)
    for x, h, c in ((180, 180, TEAL), (350, 330, YELLOW), (520, 250, TEAL), (690, 420, ORANGE)):
        p.rect(x, 800 - h, x + 130, 800, c)


def sysmon(p):
    screen(p, TEAL)
    p.line([(200, 460), (340, 460), (420, 300), (520, 600), (600, 400), (650, 460), (800, 460)], 40)


def play(p):
    """Two notes."""
    p.poly([(330, 170), (820, 80), (820, 240), (330, 330)], ORANGE)
    p.line([(345, 200), (345, 760)], 50)
    p.line([(805, 120), (805, 670)], 50)
    for x, y in ((250, 770), (710, 680)):
        p.disc(x, y, 130, TEAL)


def chain_link(p, cx, cy, fill):
    """One link of a chain, on the diagonal."""
    a = 170 * math.sqrt(0.5)
    ends = [(cx - a, cy + a), (cx + a, cy - a)]
    p.line(ends, 330)
    p.line(ends, 330 - 2 * p.lw, fill)
    p.line(ends, 170)
    hole = Image.new('L', p.im.size, 0)
    h = ImageDraw.Draw(hole)
    w = 170 - 2 * p.lw
    h.line(ends, fill=255, width=w)
    for x, y in ends:
        h.ellipse((x - w / 2, y - w / 2, x + w / 2, y + w / 2), fill=255)
    p.im.paste((0, 0, 0, 0), (0, 0), hole)


def links(p):
    chain_link(p, 330, 670, YELLOW)
    front = Pen(p.small)
    chain_link(front, 670, 330, TEAL)
    p.im.alpha_composite(front.im)


def netsurf(p):
    """The globe on a wave."""
    p.disc(500, 440, 380, TEAL)
    p.line([(500, 75), (500, 800)])
    p.line([(135, 440), (865, 440)])
    for s in (-1, 1):
        p.curve(lambda t: (500 + s * 190 * math.cos(t), 440 + 365 * math.sin(t)), -math.pi / 2, math.pi / 2)

    def crest(i):
        return (60 + 880 * i, 730 - 60 * math.sin(i * 4 * math.pi))
    p.poly([crest(i / 60) for i in range(61)] + [(940, 930), (60, 930)], ORANGE)


def settings(p):
    p.rect(80, 80, 920, 920, CREAM, 90)
    for y, x, c in ((270, 640, ORANGE), (500, 340, TEAL), (730, 570, YELLOW)):
        p.line([(210, y), (790, y)], 44)
        p.disc(x, y, 90, c)


def terminal(p):
    screen(p, TEAL)
    p.line([(250, 310), (370, 420), (250, 530)], 56)
    p.line([(450, 550), (640, 550)], 56)


def paint(p):
    """A palette and a brush."""
    p.d.ellipse((60, 230, 860, 930), fill=INK)
    w = p.lw
    p.d.ellipse((60 + w, 230 + w, 860 - w, 930 - w), fill=CREAM)
    hole = (560, 700, 720, 840)
    p.d.ellipse(hole, fill=INK)
    clear = Image.new('L', p.im.size, 0)
    ImageDraw.Draw(clear).ellipse((hole[0] + w, hole[1] + w, hole[2] - w, hole[3] - w), fill=255)
    p.im.paste((0, 0, 0, 0), (0, 0), clear)
    for x, y, c in ((230, 510, ORANGE), (400, 380, YELLOW), (260, 710, TEAL)):
        p.disc(x, y, 82, c)
    p.line([(560, 560), (900, 110)], 100)       # the handle
    p.line([(560, 560), (900, 110)], 100 - 2 * w, YELLOW)
    p.poly([(470, 690), (490, 540), (570, 470), (650, 540), (590, 640)], ORANGE)


def epubreader(p):
    """An open book: cream pages with lines of text on a yellow cover."""
    p.poly([(500, 330), (70, 250), (70, 790), (500, 880), (930, 790), (930, 250)], YELLOW)
    for side in (-1, 1):
        p.poly([(500, 270), (500 + side * 380, 180), (500 + side * 380, 720), (500, 810)], CREAM)
        for k in range(4):
            y = 370 + k * 95
            x1, dy = (320, 58) if k < 3 else (210, 32)
            p.line([(500 + side * 90, y), (500 + side * x1, y - dy)], 24)


def calc(p):
    """A yellow body, a teal display, cream keys and an orange one for '='."""
    p.rect(200, 60, 800, 940, YELLOW, 70)
    p.rect(280, 145, 720, 335, TEAL, 24)
    p.line([(480, 240), (520, 240)], 36)
    p.line([(610, 240), (640, 240)], 36)
    for row in range(4):
        for col in range(3):
            x, y = 280 + col * 155, 395 + row * 122
            p.rect(x, y, x + 130, y + 98, ORANGE if row == 3 and col == 2 else CREAM, 16, 22)


def clock(p):
    """A yellow rim, a cream face, the hands at ten past ten."""
    p.disc(500, 500, 440, YELLOW)
    p.disc(500, 500, 340, CREAM)
    for k in range(4):
        a = k * math.pi / 2
        p.line([(500 + r * math.sin(a), 500 - r * math.cos(a)) for r in (240, 280)], 36)
    for hours, length, width in ((10.2, 160, 48), (2, 230, 38)):
        a = hours / 12 * 2 * math.pi
        p.line([(500, 500), (500 + length * math.sin(a), 500 - length * math.cos(a))], width)
    p.disc(500, 500, 46, ORANGE, 16)


# name: (what draws it, its sizes)
ICONS = {f.__name__.rstrip('_').replace('_', '-'): (f, sizes) for sizes, fs in (
    ((16, 48), (folder, folder_open, file, pdf, image, archive, trash, trash_full, executable)),
    ((48,), (appman, leptgp, doom, edit, mdedit, monitor, sysmon, play, links, netsurf, settings,
             terminal, paint, epubreader, calc, clock)))
    for f in fs}
ICONS['files'] = (folder_open, (48,))


def write_bmp(path, im):
    """A 32-bit top-down BMP, BGRA, alpha kept (BI_RGB)."""
    w, h = im.size
    px = im.tobytes('raw', 'BGRA')
    head = struct.pack('<2sIHHI', b'BM', 54 + len(px), 0, 0, 54)
    info = struct.pack('<IiiHHIIiiII', 40, w, -h, 1, 32, 0, len(px), 2835, 2835, 0, 0)
    with open(path, 'wb') as f:
        f.write(head + info + px)


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else OUT
    os.makedirs(out, exist_ok=True)
    for name, (draw, sizes) in ICONS.items():
        for size in sizes:
            p = Pen(size == 16)
            draw(p)
            small = p.im.convert('RGBa').resize((size, size), Image.LANCZOS).convert('RGBA')
            write_bmp(os.path.join(out, '%s-%d.bmp' % (name, size)), small)


if __name__ == '__main__':
    main()
