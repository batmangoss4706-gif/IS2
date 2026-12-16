// Demo homebrew bundled with the app: a paddle-and-ball game running as MIPS
// code inside the emulated PS2 CPU. D-pad / left stick moves, X serves.
#include "ps2host.h"

#define W 320
#define H 224
static unsigned fb[W * H];

enum { UP = 1 << 4, RIGHT = 1 << 5, DOWN = 1 << 6, LEFT = 1 << 7, CROSS = 1 << 14, START = 1 << 3 };

static unsigned rgb(int r, int g, int b) { return 0xFF000000u | ((unsigned)b << 16) | ((unsigned)g << 8) | (unsigned)r; }

static void rect(int x, int y, int w, int h, unsigned c) {
    for (int j = y; j < y + h; ++j) {
        if (j < 0 || j >= H) continue;
        for (int i = x; i < x + w; ++i) if (i >= 0 && i < W) fb[j * W + i] = c;
    }
}

// 3x5 digit font, one 15-bit mask per digit.
static const unsigned short font[10] = {0x7B6F, 0x2C97, 0x73E7, 0x73CF, 0x5BC9, 0x79CF, 0x79EF, 0x7249, 0x7BEF, 0x7BCF};
static void digit(int x, int y, int d, int s, unsigned c) {
    for (int r = 0; r < 5; ++r) for (int col = 0; col < 3; ++col)
        if (font[d] & (1u << (14 - (r * 3 + col)))) rect(x + col * s, y + r * s, s, s, c);
}
static void number(int x, int y, int v, unsigned c) {
    char d[8]; int n = 0;
    do { d[n++] = (char)(v % 10); v /= 10; } while (v && n < 8);
    for (int i = n - 1; i >= 0; --i, x += 16) digit(x, y, d[i], 4, c);
}

int main(void) {
    ps2_print("PS2 demo homebrew running on the emulated Emotion Engine\n");
    int px = W / 2 - 24, score = 0, best = 0, serving = 1;
    int bx = 0, by = 0, vx = 0, vy = 0; // ball position and speed in 1/16 pixel units
    unsigned frame = 0;
    for (;;) {
        unsigned pad = ps2_read_pad();
        if (pad & LEFT) px -= 5;
        if (pad & RIGHT) px += 5;
        if (px < 0) px = 0;
        if (px > W - 48) px = W - 48;

        if (serving) {
            bx = (px + 20) * 16; by = (H - 30) * 16;
            if (pad & (CROSS | START | UP)) { serving = 0; vx = (frame & 1) ? 40 : -40; vy = -56; }
        } else {
            bx += vx; by += vy;
            if (bx < 0) { bx = 0; vx = -vx; }
            if (bx > (W - 8) * 16) { bx = (W - 8) * 16; vx = -vx; }
            if (by < 24 * 16) { by = 24 * 16; vy = -vy; }
            int x = bx / 16, y = by / 16;
            if (vy > 0 && y + 8 >= H - 20 && y + 8 <= H - 12 && x + 8 >= px && x <= px + 48) {
                vy = -vy - 2;                      // speeds up a little each hit
                vx += (x + 4 - (px + 24)) * 2;     // angle depends on where it hits
                ++score;
                ps2_print("hit!\n");
            }
            if (y > H) { if (score > best) best = score; score = 0; serving = 1; ps2_print("missed\n"); }
        }

        for (int y = 0; y < H; ++y) {              // animated gradient background
            unsigned c = rgb(10 + y / 8, 12 + ((y + frame) & 63) / 4, 40 + y / 3);
            for (int x = 0; x < W; ++x) fb[y * W + x] = c;
        }
        rect(0, 20, W, 2, rgb(90, 90, 140));
        number(8, 2, score, rgb(255, 255, 255));
        number(W - 70, 2, best, rgb(255, 200, 60));
        rect(px, H - 20, 48, 8, rgb(80, 200, 255));
        rect(bx / 16, by / 16, 8, 8, rgb(255, 90, 120));
        if (serving && (frame / 30) % 2) rect(W / 2 - 40, H / 2, 80, 6, rgb(255, 255, 255));

        ps2_present(fb, W, H);
        ++frame;
    }
    return 0;
}
