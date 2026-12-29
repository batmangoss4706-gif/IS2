#!/usr/bin/env python3
"""Paints the app's pictures in its themes, with the app's own code:
   preview.py PICTURE THEME OUT.png        one picture (SceneLiving.jpg, PadGlass.png, ...)
   preview.py tiles                        the small pictures for the theme screen (ThemeTiles.jpg)"""
import ctypes as C, os, re, subprocess, sys
import cv2, numpy as np
HERE = os.path.dirname(os.path.abspath(__file__)); APP = os.path.join(HERE, '../../ios/PS2Mobile/')
class Pic(C.Structure): _fields_ = [('px', C.c_void_p), ('w', C.c_int), ('h', C.c_int)]
class Look(C.Structure): _fields_ = [(n, C.c_uint32) for n in ('shell', 'light', 'left', 'right', 'ink')] + [(n, C.c_float) for n in ('plain', 'metal', 'clear')] + [('pale', C.c_int)]
def library():
    so = '/tmp/is2_theme.so'
    subprocess.run(['clang++', '-std=c++17', '-O2', '-Wall', '-Wextra', '-shared', '-fPIC', os.path.join(HERE, 'paint.cpp'), '-o', so], check=True)
    lib = C.CDLL(so)
    lib.paint_room.argtypes = [C.POINTER(Pic), C.c_int, C.c_int, C.c_float, C.POINTER(Look), Pic, C.c_void_p, C.c_int, C.c_int]
    lib.paint_pad.argtypes = [C.POINTER(Pic), C.POINTER(Look), Pic, C.c_void_p]; lib.paint_tint.argtypes = [C.c_void_p, C.c_int, C.POINTER(Look)]
    return lib
LIB = library(); KEEP = {}
def themes():
    src = open(APP + 'Theme.swift').read(); share = {m[0]: tuple(float(v) for v in m[1].split(',')) for m in re.findall(r'case \.(\w+): share = \(([^)]*)\)', src)}; out = []
    for m in re.finditer(r'ConsoleTheme\(id: "([^"]+)", name: "([^"]+)", shell: (0x\w+), finish: \.(\w+),\s*light: (0x\w+), left: (0x\w+), right: (0x\w+)(?:, ink: (0x\w+))?\)', src):
        h = lambda v: int(v, 16) if v else 0
        out.append((m[1], m[2], m[4], Look(h(m[3]), h(m[5]), h(m[6]), h(m[7]), h(m[8]), *share[m[4]], 1 if m[8] else 0)))
    return out
def pic(name):
    if name not in KEEP:
        a = cv2.imread(APP + name, cv2.IMREAD_UNCHANGED) if os.path.exists(APP + name) else None
        if a is not None:
            if a.ndim == 2: a = cv2.cvtColor(a, cv2.COLOR_GRAY2BGRA)
            a = np.ascontiguousarray(cv2.cvtColor(a, cv2.COLOR_BGR2RGBA if a.shape[2] == 3 else cv2.COLOR_BGRA2RGBA))
        KEEP[name] = a
    a = KEEP[name]
    return Pic(a.ctypes.data, a.shape[1], a.shape[0]) if a is not None else Pic(None, 0, 0)
def rooms():
    return {m[0]: (m[1], m[2] == 'true', int(m[3]), int(m[4]), int(m[5]), float(m[6].rstrip('f')), int(m[7])) for m in re.findall(r'\{"([^"]+)", "([^"]+)", (true|false), (\d+), (\d+), (\d+), ([\d.]+f?), (-?\d+)\}', open(APP + 'ThemeRooms.h').read())}
def paint(name, look):
    """BGR, or BGRA with colours times alpha for the controller"""
    if name == 'PadGlass.png':
        h = LIB.pad_height(); o = np.zeros((h, 2560, 4), np.uint8); L = (Pic * 6)(*[pic('LayPad' + n) for n in ('Shape.png', 'Signs.png', 'Base.jpg', 'Plain.jpg', 'Metal.jpg', 'Held.jpg')])
        LIB.paint_pad(L, C.byref(look), pic('FilmRoom.png'), o.ctypes.data); return cv2.cvtColor(o, cv2.COLOR_RGBA2BGRA)
    r = rooms().get(name)
    if r:
        L = (Pic * 7)(*[pic(f'Lay{r[0]}{n}.jpg') for n in ('Base', 'Devices', 'Left', 'Right', 'Plain', 'Metal', 'Clear')]); o = np.zeros((L[0].h, L[0].w, 4), np.uint8)
        LIB.paint_room(L, r[2], r[3], r[5], C.byref(look), pic('FilmStudio.png' if r[1] else 'FilmRoom.png'), o.ctypes.data, r[4] or L[0].h, r[6]); return cv2.cvtColor(o, cv2.COLOR_RGBA2BGR)
    a = cv2.imread(APP + name, cv2.IMREAD_UNCHANGED); f = a.astype(np.float32); f[..., :3] *= f[..., 3:] / 255; o = np.ascontiguousarray(cv2.cvtColor(f.astype(np.uint8), cv2.COLOR_BGRA2RGBA))
    LIB.paint_tint(o.ctypes.data, o.shape[0] * o.shape[1], C.byref(look)); return cv2.cvtColor(o, cv2.COLOR_RGBA2BGRA)
if __name__ == '__main__':
    T = themes()
    if sys.argv[1] == 'tiles':
        x, y, w, h = 754, 200, 588, 441; out = [cv2.resize(paint('SceneLivingWide.jpg', t[3])[y:y + h, x:x + w], (272, 204), interpolation=cv2.INTER_AREA) for t in T]
        while len(out) % 5: out.append(out[0] * 0)
        cv2.imwrite(APP + 'ThemeTiles.jpg', np.vstack([np.hstack(out[i:i + 5]) for i in range(0, len(out), 5)]), [cv2.IMWRITE_JPEG_QUALITY, 88])
    else: cv2.imwrite(sys.argv[3], paint(sys.argv[1], next(t[3] for t in T if t[0] == sys.argv[2])))
