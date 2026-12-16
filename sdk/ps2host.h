// Tiny homebrew API for this project's emulator core (see core/include/ps2core/system.h).
#pragma once
#ifndef NATIVE
static inline unsigned ps2_hostcall(unsigned n, unsigned a, unsigned b, unsigned c) {
    register unsigned v1 __asm__("$3") = 0xC0DE0000u | n;
    register unsigned a0 __asm__("$4") = a;
    register unsigned a1 __asm__("$5") = b;
    register unsigned a2 __asm__("$6") = c;
    register unsigned v0 __asm__("$2");
    __asm__ volatile("syscall" : "=r"(v0) : "r"(v1), "r"(a0), "r"(a1), "r"(a2) : "memory");
    return v0;
}
#else
#include <stdio.h>
static inline unsigned ps2_hostcall(unsigned n, unsigned a, unsigned b, unsigned c) {
    (void)c; if (n == 1) fwrite((const void*)(unsigned long)a, 1, b, stdout); return 0;
}
#endif

static inline unsigned ps2_strlen(const char* s) { unsigned n = 0; while (s[n]) ++n; return n; }
#ifdef NATIVE
static inline void ps2_print(const char* s) { fwrite(s, 1, ps2_strlen(s), stdout); }
#else
static inline void ps2_print(const char* s) { ps2_hostcall(1, (unsigned)(unsigned long)s, ps2_strlen(s), 0); }
#endif
static inline void ps2_present(const void* rgba, unsigned w, unsigned h) { ps2_hostcall(2, (unsigned)(unsigned long)rgba, w, h); }
static inline unsigned ps2_read_pad(void) { return ps2_hostcall(3, 0, 0, 0); }

static inline void ps2_print_int(long long v) {
    char buf[24]; int i = 23; int neg = v < 0; unsigned long long u = neg ? 0ull - (unsigned long long)v : (unsigned long long)v;
    buf[i] = 0;
    do { buf[--i] = (char)('0' + (int)(u % 10u)); u /= 10u; } while (u);
    if (neg) buf[--i] = '-';
    ps2_print(&buf[i]);
}
static inline void ps2_print_hex(unsigned long long v) {
    char buf[19]; int i = 18; buf[i] = 0;
    do { buf[--i] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v);
    buf[--i] = 'x'; buf[--i] = '0';
    ps2_print(&buf[i]);
}
