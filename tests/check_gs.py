#!/usr/bin/env python3
# Checks a few pixels of the gstest picture (PPM from ps2run --ppm).
import sys
data = open(sys.argv[1], 'rb').read()
parts = data.split(b'\n', 3)
w, h = map(int, parts[1].split()); pix = parts[3]
def px(x, y):
    i = (y * w + x) * 3
    return tuple(pix[i:i + 3])
checks = {(5, 5): (32, 32, 64), (11, 11): None, (141, 21): (0, 255, 0), (149, 21): (16, 239, 80),
          (141, 29): (64, 191, 0), (250, 120): (32, 32, 64), (220, 110): (255, 255, 0), (190, 100): (32, 32, 64)}
ok = (w, h) == (256, 128)
for (x, y), want in checks.items():
    got = px(x, y)
    if want is None:
        good = got[0] > 200 and got[2] < 60          # red corner of the gouraud triangle
    else:
        good = got == want
    print(f"pixel {x},{y}: {got} {'ok' if good else 'WRONG, want ' + str(want)}")
    ok = ok and good
print("gs test", "passed" if ok else "FAILED")
sys.exit(0 if ok else 1)
