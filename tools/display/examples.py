#!/usr/bin/env python3
"""Draws the little example scene for the retro looks and runs it through the display shader:
   tools/display/examples.py [ios/PS2Mobile/RetroLooks.jpg]"""
import os, subprocess, sys, tempfile
import cv2, numpy as np
here = os.path.dirname(os.path.abspath(__file__))
out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(here, '../../ios/PS2Mobile/RetroLooks.jpg')
W, H, S = 240, 180, 4                                   # drawn four times as large
w, h = W * S, H * S
rng = np.random.default_rng(7)
bgr = lambda r, g, b: (b, g, r)
P = lambda *p: np.array([[int(x * S), int(y * S)] for x, y in p], np.int32)
im = np.zeros((h, w, 3), np.uint8)
stops = [(0, (38, 26, 92)), (.35, (150, 48, 150)), (.62, (255, 120, 92)), (.8, (255, 205, 120))]
for y in range(h):
    v = y / h * 1.4
    c = np.array([np.interp(v, [s[0] for s in stops], [s[1][k] for s in stops]) for k in (2, 1, 0)])
    im[y] = c
cv2.circle(im, (150 * S, 74 * S), 25 * S, bgr(255, 236, 150), -1, cv2.LINE_AA)
x = 0
while x < W:                                            # the city
    bw, bh = int(rng.integers(12, 24)), int(rng.integers(16, 54))
    if 118 < x + bw / 2 < 182: bh = bh // 3
    shade = int(rng.integers(0, 14))
    cv2.fillPoly(im, [P((x, 102), (x, 102 - bh), (x + bw, 102 - bh), (x + bw, 102))], bgr(44 + shade, 30 + shade, 78 + shade))
    for wy in range(102 - bh + 4, 98, 6):
        for wx in range(x + 3, x + bw - 3, 5):
            if rng.random() < .55: cv2.rectangle(im, (wx * S, wy * S), ((wx + 2) * S, (wy + 3) * S), bgr(255, 214, 120) if rng.random() < .8 else bgr(120, 220, 255), -1)
    x += bw
cv2.fillPoly(im, [P((0, 100), (W, 100), (W, H), (0, H))], bgr(46, 112, 74))
vx, vy = 132, 100
for i in range(14):                                     # the road
    a, b = (i / 14) ** 2, ((i + 1) / 14) ** 2
    ya, yb = vy + a * 80, vy + b * 80
    f = lambda k, t: vx + (k - (vx - 100) * .25) * t * 1.0
    if i % 2: cv2.fillPoly(im, [P((0, ya), (W, ya), (W, yb), (0, yb))], bgr(58, 132, 82))
    edge = bgr(235, 235, 240) if i % 2 else bgr(214, 44, 52)
    for half, colour in ((132, edge), (118, bgr(74, 74, 88))):
        cv2.fillPoly(im, [P((f(-half, a), ya), (f(half, a), ya), (f(half, b), yb), (f(-half, b), yb))], colour, cv2.LINE_AA)
    if i % 2: cv2.fillPoly(im, [P((f(-3, a), ya), (f(3, a), ya), (f(4, b), yb), (f(-4, b), yb))], bgr(250, 240, 200), cv2.LINE_AA)
def body(points, colour): cv2.fillPoly(im, [P(*points)], colour, cv2.LINE_AA)
body(((60, 168), (142, 168), (150, 173), (54, 173)), bgr(28, 28, 40))                       # the car
body(((66, 152), (78, 152), (78, 170), (66, 170)), bgr(18, 18, 24)); body(((124, 152), (136, 152), (136, 170), (124, 170)), bgr(18, 18, 24))
body(((62, 140), (70, 132), (132, 132), (140, 140), (140, 160), (62, 160)), bgr(40, 110, 235))
body(((74, 132), (84, 118), (118, 118), (128, 132)), bgr(28, 80, 190)); body(((79, 131), (87, 121), (115, 121), (123, 131)), bgr(150, 205, 245))
body(((62, 134), (140, 134), (140, 137), (62, 137)), bgr(90, 160, 255))
for a in (66, 120): body(((a, 143), (a + 16, 143), (a + 16, 150), (a, 150)), bgr(255, 58, 48))
body(((90, 146), (112, 146), (112, 155), (90, 155)), bgr(245, 245, 235))
def text(t, x, y, size, colour):
    cv2.putText(im, t, (x * S, y * S), cv2.FONT_HERSHEY_DUPLEX, size * S, bgr(20, 14, 40), 5 * S // 2, cv2.LINE_AA)
    cv2.putText(im, t, (x * S, y * S), cv2.FONT_HERSHEY_DUPLEX, size * S, colour, S, cv2.LINE_AA)
text('LAP 2', 10, 20, .5, bgr(255, 255, 255)); text('1:07', 192, 20, .5, bgr(255, 214, 70))
with tempfile.TemporaryDirectory() as d:
    src = os.path.join(d, 'in.ppm')
    cv2.imwrite(src, cv2.resize(im, (W, H), interpolation=cv2.INTER_AREA))
    tiles = []
    for i in range(8):
        o = os.path.join(d, f'{i}.ppm')
        subprocess.run(['sh', os.path.join(here, 'preview.sh'), src, o, '360', '270', '0.6'] + ([f'retro{i}', '1', '3.2'] if i else ['full']), check=True)
        tiles.append(cv2.imread(o))
cv2.imwrite(out, np.hstack(tiles), [cv2.IMWRITE_JPEG_QUALITY, 88])
