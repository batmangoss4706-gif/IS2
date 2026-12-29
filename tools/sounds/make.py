#!/usr/bin/env python3
"""Makes the menu's sounds (ios/PS2Mobile/Menu*.wav) from nothing: filtered air and a few soft tones.
   make.py [FOLDER]"""
import os, sys, wave
import numpy as np
RATE = 44100
OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../ios/PS2Mobile')
rng = np.random.default_rng(12)
def time(s): return np.arange(int(s * RATE)) / RATE
def smooth(x): x = np.clip(x, 0, 1); return x * x * (3 - 2 * x)
def swell(t, up, length, curve=2.2):
    """in over `up` seconds, out until `length`"""
    return smooth(t / up) * np.clip(1 - (t - up) / (length - up), 0, 1) ** curve
def air(t, f0, f1, wide=0.9, bend=1.0):
    """noise through a band that glides from f0 to f1 Hz; a state variable filter, twice"""
    x = rng.standard_normal(len(t)); f = f0 * (f1 / f0) ** (np.clip(t / t[-1], 0, 1) ** bend)
    for _ in range(2):
        low = band = 0.0; y = np.empty_like(x); g = 2 * np.sin(np.pi * np.minimum(f, 9000) / RATE)
        for i in range(len(x)):
            low += g[i] * band; high = x[i] - low - wide * band; band += g[i] * high; y[i] = band
        x = y * wide
    return x / (np.abs(x).max() + 1e-9)
def tone(t, f0, f1=None, warm=0.18, start=0.0, fade=0.12, up=0.004):
    """a soft note, like a wooden bar with a felt mallet"""
    f1 = f1 or f0; u = np.maximum(t - start, 0); f = f0 + (f1 - f0) * smooth(u / max(fade, 1e-3)); p = 2 * np.pi * np.cumsum(f) / RATE
    env = (t >= start) * smooth(u / up) * np.exp(-u / fade)
    return env * (np.sin(p) + warm * np.sin(2 * p) * np.exp(-u / (fade * 0.5)) + warm * 0.35 * np.sin(3.98 * p) * np.exp(-u / (fade * 0.18)))
def room(x, amount=0.16, length=0.16):
    """a little space round it, different left and right"""
    n = int(length * RATE); out = []
    for _ in range(2):
        tail = rng.standard_normal(n) * np.exp(-np.arange(n) / (n * 0.24)); tail = np.convolve(tail, np.ones(9) / 9, 'same'); tail /= np.sqrt((tail ** 2).sum())
        y = np.concatenate([x, np.zeros(n)]); y[:len(x) + n - 1] += amount * np.convolve(x, tail); out.append(y)
    xy = np.stack(out, 1); e = np.sqrt((xy ** 2).mean(0)); return xy * (e.mean() / e)          # neither side louder
def pan(xy, a, b):
    """from side `a` to side `b` (-1...1)"""
    k = np.linspace(a, b, len(xy))[:, None]; return xy * np.concatenate([np.sqrt((1 - k) / 2), np.sqrt((1 + k) / 2)], 1) * np.sqrt(2)
def save(name, xy, peak):
    """`peak` in dB below full"""
    n = int(0.004 * RATE); xy[-n:] *= np.linspace(1, 0, n)[:, None]; xy = xy / np.abs(xy).max() * 10 ** (peak / 20)
    with wave.open(os.path.join(OUT, name + '.wav'), 'wb') as f:
        f.setnchannels(2); f.setsampwidth(2); f.setframerate(RATE); f.writeframes((xy * 32767 + rng.uniform(-0.5, 0.5, xy.shape)).round().astype('<i2').tobytes())
    print(f'{name}.wav {len(xy) / RATE:.2f} s')

t = time(0.075)                          # one game on: hardly more than a breath on glass
save('MenuMove', room(0.55 * tone(t, 1250, 1180, 0.10, 0, 0.014, 0.0015) + 0.30 * air(t, 3200, 5200) * swell(t, 0.008, 0.060), 0.10, 0.05), -14)
t = time(0.11)                           # nothing further that way
save('MenuEnd', room(tone(t, 260, 205, 0.12, 0, 0.030, 0.003) + 0.10 * air(t, 700, 400) * swell(t, 0.01, 0.09), 0.08, 0.05), -14)
t = time(0.26)                           # another tab
save('MenuTab', pan(room(0.9 * air(t, 900, 3400, 0.7) * swell(t, 0.085, 0.26) + 0.16 * tone(t, 740, 880, 0.05, 0.035, 0.07, 0.02)), -0.25, 0.25), -12)
t = time(0.62)                           # the camera goes down to the shelf...
save('MenuDown', room(air(t, 2600, 520, 0.75, 0.8) * swell(t, 0.20, 0.62, 1.8) + 0.12 * tone(t, 523, 392, 0.05, 0.10, 0.20, 0.08), 0.2, 0.22), -11)
t = time(0.62)                           # ...and back up to the TV
save('MenuUp', room(air(t, 520, 2800, 0.75, 0.9) * swell(t, 0.24, 0.62, 1.8) + 0.12 * tone(t, 392, 523, 0.05, 0.14, 0.20, 0.08), 0.2, 0.22), -11)
t = time(0.34)                           # a box comes off the shelf towards the player
save('MenuPull', room(air(t, 700, 3000, 0.65, 0.7) * swell(t, 0.11, 0.34) + 0.22 * tone(t, 587, 660, 0.08, 0.045, 0.09, 0.012) + 0.18 * tone(t, 180, 150, 0.2, 0, 0.020, 0.002)), -11)
t = time(0.30)                           # and goes back in
save('MenuPut', room(air(t, 2400, 600, 0.65) * swell(t, 0.07, 0.26) + 0.40 * tone(t, 190, 150, 0.25, 0.19, 0.022, 0.002) + 0.14 * tone(t, 587, 494, 0.05, 0.02, 0.08, 0.012)), -11)
t = time(0.32)                           # turned over
save('MenuTurn', pan(room(air(t, 800, 2300, 0.6, 0.6) * np.sin(np.pi * np.clip(t / 0.32, 0, 1)) ** 2.2), -0.6, 0.6), -12)
t = time(0.55)                           # a game is chosen
save('MenuStart', room(0.42 * tone(t, 659.3, None, 0.16, 0.0, 0.10) + 0.42 * tone(t, 987.8, None, 0.14, 0.085, 0.17) + 0.34 * air(t, 900, 4200, 0.7) * swell(t, 0.16, 0.5), 0.24, 0.26), -11)
t = time(0.75)                           # the console takes the disc: 0.55 s of sliding, then a soft catch
save('MenuDisc', room(0.30 * air(t, 1500, 700, 0.5) * smooth(t / 0.12) * smooth((0.60 - t) / 0.12) + 0.85 * tone(t, 150, 118, 0.35, 0.60, 0.024, 0.0015) + 0.10 * tone(t, 1900, 1700, 0.1, 0.605, 0.007, 0.001), 0.10, 0.09), -11)
t = time(0.62)                           # a controller is there
save('MenuPlug', room(0.30 * air(t, 700, 3600, 0.7) * swell(t, 0.13, 0.36) + 0.36 * tone(t, 587.3, None, 0.14, 0.05, 0.09) + 0.36 * tone(t, 784.0, None, 0.14, 0.13, 0.10) + 0.36 * tone(t, 1174.7, None, 0.10, 0.21, 0.17), 0.22, 0.26), -11)
t = time(0.48)                           # and gone
save('MenuUnplug', room(0.26 * air(t, 3000, 700, 0.7) * swell(t, 0.09, 0.34) + 0.36 * tone(t, 784.0, None, 0.12, 0.02, 0.09) + 0.36 * tone(t, 523.3, None, 0.12, 0.12, 0.13), 0.2, 0.22), -12)
t = time(0.26)                           # another channel: the switch, a breath of snow, the picture
snow = rng.standard_normal(len(t)); snow = np.convolve(snow, np.ones(5) / 5, 'same'); snow /= np.abs(snow).max()
save('MenuChannel', room(0.42 * tone(t, 210, 160, 0.3, 0, 0.012, 0.001) + 0.20 * snow * smooth((t - 0.012) / 0.02) * smooth((0.17 - t) / 0.09) + 0.14 * tone(t, 988, None, 0.05, 0.10, 0.05, 0.02), 0.08, 0.07), -13)
t = time(0.60)                           # a keepsake that is to go
save('MenuSad', room(0.42 * tone(t, 440, 415, 0.10, 0.0, 0.12, 0.012) + 0.42 * tone(t, 330, 294, 0.10, 0.17, 0.20, 0.012) + 0.10 * air(t, 900, 350, 0.7) * swell(t, 0.12, 0.5), 0.2, 0.24), -13)
t = time(0.30)                           # a page of the manual: thin paper bends, then lies down
crackle = rng.standard_normal(len(t)) * (rng.random(len(t)) < 0.012) * np.sin(np.pi * np.clip(t / 0.24, 0, 1)) ** 1.5; crackle = np.convolve(crackle, np.exp(-np.arange(60) / 9.0), 'same'); crackle /= np.abs(crackle).max()
save('MenuPage', pan(room(0.75 * air(t, 2600, 5600, 1.0, 0.7) * swell(t, 0.10, 0.27, 1.6) + 0.22 * crackle + 0.22 * air(t, 900, 500, 0.8) * smooth((t - 0.19) / 0.012) * np.exp(-np.maximum(t - 0.20, 0) / 0.022), 0.08, 0.07), 0.5, -0.4), -13)
