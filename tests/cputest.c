// CPU conformance test. The same file is compiled twice: for the PS2 core
// (MIPS) and natively for the PC. Both builds must print identical output.
#include "ps2host.h"

#define CHECK(label, expr) do { ps2_print(label ": "); ps2_print_int((long long)(expr)); ps2_print("\n"); } while (0)
#define CHECKX(label, expr) do { ps2_print(label ": "); ps2_print_hex((unsigned long long)(expr)); ps2_print("\n"); } while (0)

static volatile int vzero = 0;  // volatile stops the compiler folding everything at build time
static volatile int vi[8] = {7, -13, 100000, -2147483647 - 1, 3, 65535, -1, 12345678};
static volatile unsigned vu[4] = {0xDEADBEEFu, 0x80000000u, 0xFFFFFFFFu, 1u};
static volatile long long vl[4] = {0x123456789ABCDEFLL, -987654321012345LL, 3LL, -1LL};

struct __attribute__((packed)) Packed { char c; int i; short s; long long l; };

static int fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }

static unsigned crc32(const unsigned char* p, int n) {
    unsigned c = 0xFFFFFFFFu;
    for (int i = 0; i < n; ++i) {
        c ^= p[i];
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

static int classify(int x) {    // dense switch -> jump table
    switch (x) {
    case 0: return 11; case 1: return 22; case 2: return 33; case 3: return 44;
    case 4: return 55; case 5: return 66; case 6: return 77; case 7: return 88;
    default: return -1;
    }
}

typedef int (*binop)(int, int);
static int op_add(int a, int b) { return a + b; }
static int op_sub(int a, int b) { return a - b; }
static int op_mul(int a, int b) { return a * b; }

static void sort(int* a, int n) {
    for (int i = 1; i < n; ++i) { int v = a[i], j = i - 1; while (j >= 0 && a[j] > v) { a[j + 1] = a[j]; --j; } a[j + 1] = v; }
}

#ifndef NO_FLOAT
static float fsqrt_newton(float x) { float g = x; for (int i = 0; i < 20; ++i) g = 0.5f * (g + x / g); return g; }
#endif

int main(void) {
    ps2_print("== integer ==\n");
    CHECK("add", vi[0] + vi[1]);
    CHECK("sub_wrap", (int)((unsigned)vi[3] - 1u));
    CHECK("mul", vi[2] * vi[0]);
    CHECK("mul_neg", vi[1] * vi[2]);
    CHECK("div", vi[2] / vi[1]);
    CHECK("mod", vi[2] % vi[1]);
    CHECK("udiv", vu[0] / 7u);
    CHECK("umod", vu[0] % 7u);
    CHECK("sra", vi[1] >> 2);
    CHECKX("srl", vu[0] >> 9);
    CHECKX("sll", vu[0] << 5);
    CHECKX("shiftv", vu[0] >> (vi[4] + 2));
    CHECK("slt", vi[1] < vi[0]);
    CHECK("sltu", vu[1] < vu[3]);
    CHECKX("nor", ~(vu[0] | vu[3]));
    CHECKX("xor", vu[0] ^ vu[1]);
    CHECK("short", (short)vi[5]);
    CHECK("schar", (signed char)vi[2]);
    CHECK("uchar", (unsigned char)vi[1]);
    CHECK("mulhi", (int)(((long long)vi[2] * vi[7]) >> 32));
    CHECKX("umulhi", (unsigned)(((unsigned long long)vu[0] * vu[2]) >> 32));

    ps2_print("== 64-bit ==\n");
    CHECK("ladd", vl[0] + vl[1]);
    CHECK("lsub", vl[1] - vl[0]);
    CHECK("lmul", vl[1] * vl[2]);
    CHECK("ldiv", vl[0] / vl[2]);
    CHECK("lmod", vl[1] % 1000003LL);
    CHECKX("lshl", (unsigned long long)vl[0] << 13);
    CHECK("lsar", vl[1] >> 17);
    CHECK("lcmp", vl[1] < vl[3]);

    ps2_print("== memory ==\n");
    unsigned char buf[64];
    for (int i = 0; i < 64; ++i) buf[i] = (unsigned char)(i * 37 + 11);
    CHECKX("crc", crc32(buf, 64));
    struct Packed p;
    p.c = 'x'; p.i = vi[7]; p.s = (short)vi[1]; p.l = vl[1];
    volatile struct Packed* vp = &p;
    CHECK("packed_i", vp->i);
    CHECK("packed_s", vp->s);
    CHECK("packed_l", vp->l);
    unsigned w = 0;
    for (int off = 0; off < 4; ++off) {  // unaligned word loads via LWL/LWR
        unsigned v; __builtin_memcpy(&v, buf + 1 + off, 4); w = w * 31u + v;
    }
    CHECKX("unaligned", w);
    char s1[] = "Emotion Engine", s2[32];
    for (int i = 0; s1[i] || (s2[i] = 0); ++i) s2[i] = s1[i] ^ 0x20;
    ps2_print("str: "); ps2_print(s2); ps2_print("\n");

    ps2_print("== control ==\n");
    CHECK("fib20", fib(20));
    int sw = 0;
    for (int i = -1; i < 10; ++i) sw = sw * 3 + classify(i);
    CHECK("switch", sw);
    binop ops[3] = {op_add, op_sub, op_mul};
    int acc = 1;
    for (int i = 0; i < 9; ++i) acc = ops[i % 3](acc, vi[i % 8] & 0xFF);
    CHECK("fnptr", acc);
    int arr[10] = {5, -3, 99, 0, 42, -100, 7, 7, 64, 1};
    sort(arr, 10);
    int h = 0; for (int i = 0; i < 10; ++i) h = h * 17 + arr[i];
    CHECK("sort", h);

#ifndef NO_FLOAT
    ps2_print("== float ==\n");
    volatile float fa = 3.75f, fb = -1.25f, fc = 1000.0f;
    CHECK("fadd", (int)((fa + fb) * 1000.0f));
    CHECK("fmul", (int)(fa * fb * 1000.0f));
    CHECK("fdiv", (int)(fc / fa));
    CHECK("fcmp", (fa > fb) + 2 * (fb > fa) + 4 * (fa == fa));
    CHECK("fsqrt", (int)(fsqrt_newton(fc) * 1000.0f));
    CHECK("i2f2i", (int)((float)vi[2] * 0.5f));
    float sum = 0.f; for (int i = 1; i <= 100; ++i) sum += 1.0f / (float)i;
    CHECK("harmonic", (int)(sum * 100000.0f));
#endif
    ps2_print("done\n");
    return 0;
}
