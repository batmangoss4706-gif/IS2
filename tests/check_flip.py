#!/usr/bin/env python3
# fliptest.elf drawn while the emulator is behind: every picture has to have all its parts.
import glob, sys
want = {(5, 5): (32, 64, 32), (40, 40): (64, 64, 192), (120, 40): (64, 192, 64), (200, 40): (255, 64, 64)}
files = sorted(glob.glob(sys.argv[1] + '/shot_*.ppm'))[2:]
bad = 0
for f in files:
    parts = open(f, 'rb').read().split(b'\n', 3)
    w = int(parts[1].split()[0])
    for (x, y), c in want.items():
        i = (y * w + x) * 3
        if tuple(parts[3][i:i + 3]) != c: bad += 1; print(f, (x, y), tuple(parts[3][i:i + 3]), 'want', c)
print(len(files), 'pictures', 'whole' if files and not bad else 'NOT WHOLE')
sys.exit(0 if files and not bad else 1)
