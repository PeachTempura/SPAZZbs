"""Draws the built-in cherry blossoms for SPAZZ Glitter (original artwork).
python3 blossoms.py ../data/blossoms.png   (needs cairocffi)"""
import math
import random
import sys

import cairocffi as cairo

W, H = 1920, 1080
R = random.Random(11)
s = cairo.ImageSurface(cairo.FORMAT_ARGB32, W, H)
c = cairo.Context(s)
c.set_line_cap(cairo.LINE_CAP_ROUND)
c.set_line_join(cairo.LINE_JOIN_ROUND)


def petal(L, w):
    """one notched petal, base at 0,0, tip up"""
    c.new_path()
    c.move_to(0, 0)
    c.curve_to(-w * .30, -L * .16, -w * 1.08, -L * .40, -w * .98, -L * .70)
    c.curve_to(-w * .90, -L * .90, -w * .52, -L * 1.02, -w * .24, -L * 1.03)
    c.line_to(0, -L * .84)
    c.line_to(w * .24, -L * 1.03)
    c.curve_to(w * .52, -L * 1.02, w * .90, -L * .90, w * .98, -L * .70)
    c.curve_to(w * 1.08, -L * .40, w * .30, -L * .16, 0, 0)
    c.close_path()


def flower(x, y, r, rot, lit, squash=1.0, tilt=0.0):
    c.save()
    c.translate(x, y)
    c.rotate(tilt)
    c.scale(1, squash)
    c.rotate(rot)
    order = [0, 2, 4, 1, 3]
    for k in order:
        c.save()
        c.rotate(k * math.tau / 5 + R.uniform(-.05, .05))
        L, w = r * R.uniform(.95, 1.05), r * .455
        # a dark gap so every petal reads against the one behind
        petal(L * 1.05, w * 1.13)
        c.set_source_rgba(0.02, 0, 0.01, 1)
        c.fill()
        petal(L, w)
        g = cairo.RadialGradient(0, 0, r * .05, 0, -L * .3, L * .85)
        g.add_color_stop_rgb(0, .16 * lit, .03 * lit, .07 * lit)
        g.add_color_stop_rgb(.55, .36 * lit, .11 * lit, .19 * lit)
        g.add_color_stop_rgb(1, .72 * lit, .27 * lit, .42 * lit)
        c.set_source(g)
        c.fill_preserve()
        c.save()
        c.clip()
        for v in range(-3, 4):
            c.move_to(0, -L * .12)
            c.curve_to(v * w * .10, -L * .4, v * w * .22, -L * .6, v * w * .27, -L * .98)
            c.set_source_rgba(.95 * lit, .42 * lit, .58 * lit, .20)
            c.set_line_width(max(1.2, r * .014))
            c.stroke()
        c.restore()
        petal(L * .985, w * .985)
        c.set_source_rgba(.92 * lit, .42 * lit, .56 * lit, .8)
        c.set_line_width(max(1.6, r * .030))
        c.stroke()
        c.restore()
    # stamens
    n = 15
    for i in range(n):
        a = i * math.tau / n + R.uniform(-.1, .1)
        q = r * R.uniform(.24, .46)
        ex, ey = math.cos(a) * q, math.sin(a) * q
        c.move_to(0, 0)
        c.line_to(ex, ey)
        c.set_source_rgba(.75 * lit, .38 * lit, .36 * lit, .9)
        c.set_line_width(max(1.2, r * .018))
        c.stroke()
        c.arc(ex, ey, max(2.2, r * .034), 0, math.tau)
        c.set_source_rgb(1.0 * lit, .80 * lit, .50 * lit)
        c.fill()
    c.restore()


def branch(pts, w):
    for i in range(len(pts) - 1):
        (x0, y0), (x1, y1) = pts[i], pts[i + 1]
        k = 1 - i / len(pts)
        c.move_to(x0, y0)
        c.line_to(x1, y1)
        c.set_source_rgb(.34, .15, .19)
        c.set_line_width(w * k + 3)
        c.stroke()
        c.move_to(x0, y0 - w * k * .3)
        c.line_to(x1, y1 - w * k * .3)
        c.set_source_rgb(.62, .28, .34)
        c.set_line_width(max(1.5, w * k * .2))
        c.stroke()


def bud(x, y, r, a):
    c.save()
    c.translate(x, y)
    c.rotate(a)
    c.move_to(0, -r * 2.6)
    c.line_to(0, 0)
    c.set_source_rgb(.42, .20, .24)
    c.set_line_width(3)
    c.stroke()
    for dx in (-.32, .32, 0):
        c.save()
        c.translate(dx * r, r * 1.05)
        c.scale(1, 1.35)
        c.arc(0, 0, r * .72, 0, math.tau)
        c.set_source_rgb(.62 - abs(dx) * .7, .20, .34)
        c.fill_preserve()
        c.set_source_rgb(.95, .42, .60)
        c.set_line_width(2)
        c.stroke()
        c.restore()
    c.restore()


def loose(x, y, r, a, lit):
    c.save()
    c.translate(x, y)
    c.rotate(a)
    c.scale(1, .62)
    petal(r, r * .6)
    c.set_source_rgb(.62 * lit, .22 * lit, .36 * lit)
    c.fill_preserve()
    c.set_source_rgb(.98 * lit, .5 * lit, .66 * lit)
    c.set_line_width(2)
    c.stroke()
    c.restore()


def side(m):
    """one corner; m mirrors x for the right side"""
    X = (lambda x: W - x) if m else (lambda x: x)
    branch([(X(-20), 190), (X(170), 150), (X(350), 175), (X(520), 120), (X(660), 135), (X(790), 95)], 24)
    branch([(X(-20), 560), (X(120), 500), (X(260), 520), (X(380), 610), (X(450), 720)], 18)
    branch([(X(350), 175), (X(430), 280), (X(560), 330), (X(650), 420)], 13)
    for _ in range(60):  # far away, dim
        x = abs(R.gauss(0, 300))
        y = R.uniform(-20, 860 - x * .8)
        flower(X(x), y, R.uniform(46, 74), R.uniform(0, 6.3), R.uniform(.30, .48), R.uniform(.6, 1), R.uniform(0, 3))
    for _ in range(30):  # middle
        x = abs(R.gauss(60, 260))
        y = R.uniform(0, 800 - x * .8)
        flower(X(x), y, R.uniform(80, 118), R.uniform(0, 6.3), R.uniform(.55, .75), R.uniform(.7, 1), R.uniform(0, 3))
    front = [(150, 330, 158, .3), (400, 215, 132, 1.0), (55, 90, 128, .7), (330, 480, 118, .1), (100, 640, 112, 1.2),
             (610, 130, 92, .5), (560, 350, 84, .9)]
    for x, y, r, a in front:
        j = 22 if m else 0
        flower(X(x + R.uniform(-j, j)), y + R.uniform(-j, j), r * (R.uniform(.92, 1.08) if m else 1),
               a + (R.uniform(0, 1) if m else 0), R.uniform(.92, 1.0), R.uniform(.88, 1), R.uniform(0, 3))
    for x, y, r, a in ((455, 745, 17, .2), (395, 700, 14, -.4), (665, 445, 15, -.2), (800, 120, 14, .3), (735, 150, 12, 0)):
        bud(X(x), y, r, -a if m else a)
    for _ in range(9):
        loose(X(R.uniform(200, 900)), R.uniform(480, 1040), R.uniform(16, 30), R.uniform(0, 6.3), R.uniform(.6, 1))


side(False)
side(True)
s.write_to_png(sys.argv[1])
