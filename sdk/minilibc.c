// The few runtime helpers clang may call when there is no real C library.
typedef unsigned long size_t_;
void* memcpy(void* d, const void* s, unsigned long n) { char* a = d; const char* b = s; while (n--) *a++ = *b++; return d; }
void* memmove(void* d, const void* s, unsigned long n) {
    char* a = d; const char* b = s;
    if (a < b) while (n--) *a++ = *b++; else { a += n; b += n; while (n--) *--a = *--b; }
    return d;
}
void* memset(void* d, int c, unsigned long n) { char* a = d; while (n--) *a++ = (char)c; return d; }
int memcmp(const void* x, const void* y, unsigned long n) {
    const unsigned char* a = x; const unsigned char* b = y;
    for (; n; --n, ++a, ++b) if (*a != *b) return *a - *b;
    return 0;
}
#if !defined(__mips64) && !defined(NATIVE)
typedef unsigned long long u64; typedef long long s64;
static u64 udivmod(u64 n, u64 d, u64* rem) {
    u64 q = 0, r = 0;
    for (int i = 63; i >= 0; --i) { r = (r << 1) | ((n >> i) & 1); if (r >= d) { r -= d; q |= 1ull << i; } }
    if (rem) *rem = r;
    return q;
}
u64 __udivdi3(u64 n, u64 d) { return udivmod(n, d, 0); }
u64 __umoddi3(u64 n, u64 d) { u64 r; udivmod(n, d, &r); return r; }
s64 __divdi3(s64 n, s64 d) {
    int neg = (n < 0) ^ (d < 0);
    u64 q = udivmod(n < 0 ? -(u64)n : (u64)n, d < 0 ? -(u64)d : (u64)d, 0);
    return neg ? -(s64)q : (s64)q;
}
s64 __moddi3(s64 n, s64 d) {
    u64 r; udivmod(n < 0 ? -(u64)n : (u64)n, d < 0 ? -(u64)d : (u64)d, &r);
    return n < 0 ? -(s64)r : (s64)r;
}
#endif
