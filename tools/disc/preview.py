#!/usr/bin/env python3
"""The disc's underside as the app draws it, at a few angles, and a test of how pictures the player adds are lined up:
   preview.py OUT.png        the underside of a DVD and of a blue CD
   preview.py test           made-up scans whose disc, paper and folds are known"""
import ctypes as C, math, os, subprocess, sys
import cv2, numpy as np
HERE = os.path.dirname(os.path.abspath(__file__)); SO = '/tmp/is2_disc.so'
subprocess.run(['c++', '-std=c++17', '-O2', '-Wall', '-Wextra', '-shared', '-fPIC', os.path.join(HERE, 'lib.cpp'), '-o', SO], check=True)
LIB = C.CDLL(SO); f3 = lambda v: (C.c_float * 3)(*v)
def axes(yaw, pitch):
    """where the picture's right and down point once it is turned (DiscTurn in CaseViewer.swift does the same)"""
    a, p = math.radians(yaw), math.radians(pitch); s, c, t, u = math.sin(a), math.cos(a), math.sin(p), math.cos(p)
    return (c, s * t, -s * u), (0, u, t)
def paint(fn, n, yaw, pitch, *more):
    r, d = axes(yaw, pitch); b = np.zeros((n, n, 4), np.uint8); fn(b.ctypes.data_as(C.c_void_p), n, f3(r), f3(d), *more); return b
back = lambda n, yaw, pitch, blue=False: paint(LIB.disc_back, n, yaw, pitch, int(blue))
gloss = lambda n, yaw, pitch: paint(LIB.disc_gloss, n, yaw, pitch)
def find(name, rgba, n):
    a = np.ascontiguousarray(rgba); out = (C.c_float * n)(); ok = getattr(LIB, name)(a.ctypes.data_as(C.c_void_p), a.shape[1], a.shape[0], out); return ok, list(out)
def art(w, h, rng):
    """something busy, like a printed label"""
    a = cv2.resize(rng.integers(0, 255, (6, 6, 3), np.uint8), (w, h), interpolation=cv2.INTER_CUBIC).astype(np.uint8)
    for _ in range(14): cv2.circle(a, tuple(int(v) for v in rng.integers(0, min(w, h), 2)), int(rng.integers(4, max(6, w // 7))), tuple(int(v) for v in rng.integers(0, 255, 3)), -1 if rng.random() < .5 else 3, cv2.LINE_AA)
    for _ in range(6): cv2.putText(a, 'SUNSET RUNNER', tuple(int(v) for v in rng.integers(0, w, 2)), cv2.FONT_HERSHEY_DUPLEX, w / 500, (255, 255, 255), 2, cv2.LINE_AA)
    return a
def test():
    rng = np.random.default_rng(4); worst = [0, 0, 0]; missed = 0
    for i in range(60):
        w = 200; h = int(w * rng.uniform(.85, 1.4)); r = min(w, h) / 2 * rng.uniform(.7, .99); room = 0 if i % 3 else 1
        x = w / 2 + room * rng.uniform(-1, 1) * (w / 2 - r); y = h / 2 + room * rng.uniform(-1, 1) * (h / 2 - r)
        ground = [255, 0, 238, 40][i % 4]; a = np.full((h, w, 3), ground, np.uint8); lab = art(w, h, rng)
        yy, xx = np.mgrid[0:h, 0:w] + .5; m = np.clip(r - np.hypot(xx - x, yy - y) + .5, 0, 1)[..., None]
        a = (a * (1 - m) + lab * m) + rng.normal(0, 2.5, (h, w, 3)); clear = i % 5 == 0
        alpha = np.where(clear, m[..., 0] * 255, 255.)
        if clear: a = a * m
        ok, (cx, cy, cr) = find('find_disc', np.dstack([a, alpha]).clip(0, 255).astype(np.uint8), 3)
        off = math.hypot(cx * w - x, cy * w - y) / r; grow = abs(cr * w - r) / r
        worst[0] = max(worst[0], off); worst[1] = max(worst[1], grow); missed += not ok
        if off > .03 or grow > .03: print('disc', i, 'off %.3f size %.3f' % (off, grow), ok)
    print('disc: worst off %.1f%% of the radius, size %.1f%%, not found %d of 60' % (worst[0] * 100, worst[1] * 100, missed))
    seen = 0; far = 0; paperoff = 0
    for i in range(40):
        w, h = 900, 604; a = art(w, h, rng); f, t = .4744 + rng.uniform(-.012, .012), .5256 + rng.uniform(-.012, .012); a0, b0 = int(w * f), int(w * t)
        a[:, a0:b0] = (a[:, a0:b0] * .12 + rng.integers(0, 90, 3)).astype(np.uint8); e = [0, 14, 30][i % 3]; big = np.full((h + 2 * e, w + 2 * e, 3), 250, np.uint8); big[e:e + h, e:e + w] = a
        ok, v = find('find_paper', np.dstack([big, np.full(big.shape[:2], 255, np.uint8)]), 6); W, H = big.shape[1], big.shape[0]
        paperoff = max(paperoff, abs(v[0] * W - e), abs(v[1] * H - e), abs(v[2] * W - e - w), abs(v[3] * H - e - h))
        if ok: seen += 1; far = max(far, abs(v[4] - f) * w, abs(v[5] - t) * w)
    print('sleeve: paper off by %.0f of 900 pixels at most, folds seen on %d of 40, off by %.1f pixels at most' % (paperoff, seen, far))
    return worst[0] < .03 and worst[1] < .03 and missed < 6 and paperoff < 3 and seen > 30 and far < 3
if __name__ == '__main__':
    if sys.argv[1] == 'test': sys.exit(0 if test() else 1)
    rows = []
    for blue in (False, True):
        row = []
        for yaw, pitch in ((180, 0), (165, 0), (150, 8), (135, -10), (200, 15), (220, 0), (235, -12)):
            b = cv2.resize(back(144, yaw, pitch, blue), (260, 260), interpolation=cv2.INTER_CUBIC); yy, xx = np.mgrid[0:260, 0:260]; r = np.hypot(xx - 129.5, yy - 129.5) / 130
            m = ((r < 1) & (r > .125))[..., None]; row.append(np.where(m, b[..., :3], 20).astype(np.uint8))
        rows.append(np.hstack(row))
    cv2.imwrite(sys.argv[1], np.vstack(rows)[..., ::-1])
