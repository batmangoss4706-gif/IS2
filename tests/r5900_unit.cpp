// Hand-encoded checks for R5900-only instructions that stock compilers never emit.
#include <cstdio>
#include <cstring>
#include "ps2core/system.h"
using namespace ps2;

static uint32_t R(uint32_t op, uint32_t rs, uint32_t rt, uint32_t rd, uint32_t sa, uint32_t fn) {
    return (op << 26) | (rs << 21) | (rt << 16) | (rd << 11) | (sa << 6) | fn; }
static uint32_t I(uint32_t op, uint32_t rs, uint32_t rt, uint16_t imm) { return (op << 26) | (rs << 21) | (rt << 16) | imm; }

static int failures = 0;
static void expect(const char* name, uint64_t got, uint64_t want) {
    bool ok = got == want; failures += !ok;
    std::printf("%-22s %s  got 0x%016llx want 0x%016llx\n", name, ok ? "ok  " : "FAIL",
                (unsigned long long)got, (unsigned long long)want);
}

static void run(EE& ee, Bus& bus, std::initializer_list<uint32_t> code) {
    uint32_t a = 0x1000;
    for (uint32_t w : code) { bus.write32(a, w); a += 4; }
    bus.write32(a, 0x0000000D); // BREAK ends the test
    ee.reset(0x1000);
    ee.gpr[8].lo = 0x2000;      // t0 = data pointer
    ee.run(1000);
}

int main() {
    System sys; Bus& bus = sys.bus(); EE& ee = sys.cpu();
    // LQ / SQ: 128-bit load/store
    bus.write64(0x2000, 0x1111222233334444ull); bus.write64(0x2008, 0x5555666677778888ull);
    run(ee, bus, { I(0x1E, 8, 9, 0x0004), I(0x1F, 8, 9, 0x0010) });   // lq t1,4(t0) (aligned down); sq t1,16(t0)
    expect("LQ lo", ee.gpr[9].lo, 0x1111222233334444ull);
    expect("LQ hi", ee.gpr[9].hi, 0x5555666677778888ull);
    expect("SQ hi", bus.read64(0x2018), 0x5555666677778888ull);
    // PCPYLD / PCPYUD / POR
    run(ee, bus, { I(0x1E, 8, 9, 0), R(0x1C, 9, 9, 10, 0x0E, 0x09),     // pcpyld t2,t1,t1
                   R(0x1C, 9, 9, 11, 0x0E, 0x29),                       // pcpyud t3,t1,t1
                   R(0x1C, 9, 0, 12, 0x12, 0x29) });                    // por t4,t1,zero (128-bit move)
    expect("PCPYLD hi", ee.gpr[10].hi, 0x1111222233334444ull);
    expect("PCPYUD lo", ee.gpr[11].lo, 0x5555666677778888ull);
    expect("POR hi", ee.gpr[12].hi, 0x5555666677778888ull);
    // MULT with rd (R5900 three-operand form) and MULT1/MFLO1 pipeline
    run(ee, bus, { I(0x09, 0, 9, 0xFFF9), I(0x09, 0, 10, 1000),           // t1=-7, t2=1000
                   R(0, 9, 10, 11, 0, 0x18),                             // mult t3,t1,t2
                   R(0x1C, 9, 9, 12, 0, 0x18),                           // mult1 t4,t1,t1
                   R(0x1C, 0, 0, 13, 0, 0x12) });                        // mflo1 t5
    expect("MULT rd", ee.gpr[11].lo, (uint64_t)-7000);
    expect("MULT1 rd", ee.gpr[12].lo, 49);
    expect("MFLO1", ee.gpr[13].lo, 49);
    // BEQL not taken must skip (nullify) its delay slot
    run(ee, bus, { I(0x09, 0, 9, 1), I(0x14, 0, 9, 4), I(0x09, 0, 10, 0x55), I(0x09, 0, 11, 0x66) });
    expect("BEQL nullify", ee.gpr[10].lo, 0);
    expect("BEQL falls thru", ee.gpr[11].lo, 0x66);
    // CVT.W.S truncates toward zero
    run(ee, bus, { I(0x0F, 0, 9, 0xC0F0), R(0x11, 4, 9, 1, 0, 0),         // lui t1,0xC0F0 (-7.5f); mtc1 t1,f1
                   R(0x11, 0x10, 0, 1, 2, 0x24), R(0x11, 0, 12, 2, 0, 0) }); // cvt.w.s f2,f1; mfc1 t4,f2
    expect("CVT.W.S -7.5", ee.gpr[12].lo, (uint64_t)-7);
    // PLZCW counts leading sign bits minus one, per word
    run(ee, bus, { I(0x09, 0, 9, 1), R(0x1C, 9, 0, 10, 0, 0x04) });
    expect("PLZCW", ee.gpr[10].lo, 30ull | (31ull << 32));
    // ---- MMI set. t1/t2 come from memory at 0x2000/0x2010.
    auto setq = [&](uint32_t a, uint64_t lo, uint64_t hi) { bus.write64(a, lo); bus.write64(a + 8, hi); };
    auto mmi = [&](uint32_t sub, uint32_t fn) { return R(0x1C, 9, 10, 11, sub, fn); };  // op t3, t1, t2
    auto runMmi = [&](uint32_t insn) {
        run(ee, bus, { I(0x1E, 8, 9, 0), I(0x1E, 8, 10, 0x10), insn });
        return ee.gpr[11];
    };
    setq(0x2000, 0x7FFFFFFF00000005ull, 0x8000000000010000ull);   // words: 5, 0x7FFFFFFF, 0x10000, 0x80000000
    setq(0x2010, 0x0000000100000003ull, 0xFFFFFFFF00000002ull);   // words: 3, 1, 2, 0xFFFFFFFF
    u128 r = runMmi(mmi(0x10, 0x08));                              // PADDSW: 8, sat max, 0x10002, 0x7FFFFFFF+...
    expect("PADDSW lo", r.lo, 0x7FFFFFFF00000008ull);
    expect("PADDSW hi", r.hi, 0x8000000000010002ull);              // 0x80000000 + -1 saturates to INT_MIN
    r = runMmi(mmi(0x10, 0x28));                                    // PADDUW: unsigned saturate
    expect("PADDUW hi", r.hi, 0xFFFFFFFF00010002ull);
    r = runMmi(mmi(0x13, 0x08));                                    // PPACW {t.w0, t.w2, s.w0, s.w2}
    expect("PPACW lo", r.lo, 0x0000000200000003ull);
    expect("PPACW hi", r.hi, 0x0001000000000005ull);
    r = runMmi(mmi(0x02, 0x08));                                    // PCGTW s > t (signed)
    expect("PCGTW lo", r.lo, 0xFFFFFFFFFFFFFFFFull);
    expect("PCGTW hi", r.hi, 0x00000000FFFFFFFFull);
    r = runMmi(mmi(0x1E, 0x29));                                    // PEXCW t: {w0,w2,w1,w3}
    expect("PEXCW lo", r.lo, 0x0000000200000003ull);
    expect("PEXCW hi", r.hi, 0xFFFFFFFF00000001ull);
    r = runMmi(mmi(0x0E, 0x29));                                    // PCPYUD {s.d1, t.d1}
    expect("PCPYUD", r.lo, 0x8000000000010000ull);
    setq(0x2000, 0x0004000300020001ull, 0x0008000700060005ull);    // halfwords 1..8
    setq(0x2010, 0x0002000200020002ull, 0x0002000200020002ull);    // all 2
    r = runMmi(mmi(0x1C, 0x09));                                    // PMULTH -> rd {lo.w0, hi.w0, lo.w2, hi.w2} = {2,6,10,14}
    expect("PMULTH lo", r.lo, 0x0000000600000002ull);
    expect("PMULTH hi", r.hi, 0x0000000E0000000Aull);
    expect("PMULTH LO", ee.lo.lo, 0x0000000400000002ull);           // lo.w0=2, lo.w1=4
    r = runMmi(mmi(0x11, 0x09));                                    // PHMADH {1*2+2*2, 3*2+4*2, ...} = {6,14,22,30}
    expect("PHMADH lo", r.lo, 0x0000000E00000006ull);
    expect("PHMADH hi", r.hi, 0x0000001E00000016ull);
    r = runMmi(mmi(0x1B, 0x09));                                    // PREVH on t... t is all 2s; use s via PEXEH check below
    r = runMmi(R(0x1C, 0, 9, 11, 0x1A, 0x09));                      // PEXEH t1: {h2,h1,h0,h3,h6,h5,h4,h7}
    expect("PEXEH lo", r.lo, 0x0004000100020003ull);
    r = runMmi(R(0x1C, 0, 9, 11, 3, 0x34));                         // PSLLH by 3
    expect("PSLLH", r.lo, 0x0020001800100008ull);
    // QFSRV with SA = 4 bytes: (rs:rt) >> 32 bits
    run(ee, bus, { I(0x1E, 8, 9, 0), I(0x1E, 8, 10, 0x10), I(0x09, 0, 12, 4), I(0x01, 12, 0x18, 0),
                   R(0x1C, 9, 10, 11, 0x1B, 0x28) });
    expect("QFSRV lo", ee.gpr[11].lo, 0x0002000200020002ull);
    expect("QFSRV hi", ee.gpr[11].hi, 0x0002000100020002ull);
    // PEXT5 / PPAC5 round trip
    setq(0x2010, 0x0000FFFF00007C1Full, 0x00008000000003E0ull);
    r = runMmi(R(0x1C, 0, 10, 11, 0x1E, 0x08));
    expect("PEXT5 lo", r.lo, 0x80F8F8F800F800F8ull);   // 0x7C1F: red 0x1F, blue 0x1F
    run(ee, bus, { I(0x1E, 8, 10, 0x10), R(0x1C, 0, 10, 11, 0x1E, 0x08), R(0x1C, 0, 11, 12, 0x1F, 0x08) });
    expect("PPAC5 round trip lo", ee.gpr[12].lo, 0x0000FFFF00007C1Full);
    expect("PPAC5 round trip hi", ee.gpr[12].hi, 0x00008000000003E0ull);
    // ---- VU0 macro mode
    {
        auto f2u = [](float f) { uint32_t u; std::memcpy(&u, &f, 4); return (uint64_t)u; };
        auto pair = [&](float a, float b) { return f2u(a) | (f2u(b) << 32); };
        auto M = [](uint32_t dest, uint32_t ft, uint32_t fs, uint32_t fd, uint32_t funct) {
            return (0x12u << 26) | (1u << 25) | (dest << 21) | (ft << 16) | (fs << 11) | (fd << 6) | funct; };
        auto M2 = [](uint32_t dest, uint32_t ft, uint32_t fs, uint32_t idx) {
            return (0x12u << 26) | (1u << 25) | (dest << 21) | (ft << 16) | (fs << 11) | ((idx >> 2) << 6) | 0x3Cu | (idx & 3); };
        auto QMFC2 = [](uint32_t rt, uint32_t vf) { return (0x12u << 26) | (0x01u << 21) | (rt << 16) | (vf << 11); };
        auto CFC2 = [](uint32_t rt, uint32_t id) { return (0x12u << 26) | (0x02u << 21) | (rt << 16) | (id << 11); };
        const uint32_t XYZW = 15, XYZ = 14;
        bus.write64(0x2000, pair(1, 2)); bus.write64(0x2008, pair(3, 4));       // vf1 = (1,2,3,4)
        bus.write64(0x2010, pair(4, 5)); bus.write64(0x2018, pair(6, 7));       // vf2 = (4,5,6,7)
        bus.write64(0x2030, pair(5, -5)); bus.write64(0x2038, pair(0.5f, 1));   // vf8 = (5,-5,0.5,1)
        run(ee, bus, {
            I(0x36, 8, 1, 0x00), I(0x36, 8, 2, 0x10), I(0x36, 8, 8, 0x30),       // lqc2
            M(XYZW, 2, 1, 3, 0x28),                    // vadd vf3 = vf1 + vf2
            M(XYZW, 1, 2, 4, 0x19),                    // vmuly vf4 = vf2 * vf1.y
            M2(XYZ, 2, 1, 0x2E),                       // vopmula ACC = vf1 x vf2 (part 1)
            M(XYZ, 1, 2, 5, 0x2E),                     // vopmsub vf5 = cross(vf1, vf2)
            M2(0, 1, 2, 0x38) | (0u << 21) | (1u << 23),  // vdiv Q = vf2.x / vf1.y
            M2(XYZW, 6, 1, 0x14),                      // vftoi0 vf6 = int(vf1)
            M2(XYZW, 7, 6, 0x10),                      // vitof0 vf7 = float(vf6)
            M2(XYZ, 8, 8, 0x1F),                       // vclipw.xyz vf8, vf8
            (0x3Eu << 26) | (8u << 21) | (3u << 16) | 0x20,   // sqc2 vf3, 0x20(t0)
            M(0, 1, 0, 5, 0x32),                       // viaddi vi1, vi0, 5
            M2(XYZW, 9, 1, 0x3D),                      // vmfir vf9, vi1
            QMFC2(11, 3), QMFC2(12, 4), QMFC2(13, 5), QMFC2(14, 6), QMFC2(15, 7), QMFC2(16, 9),
            CFC2(17, 22), CFC2(18, 18), CFC2(19, 1),
        });
        expect("VADD", ee.gpr[11].lo, pair(5, 7));
        expect("VMULy", ee.gpr[12].lo, pair(8, 10));
        expect("cross xy", ee.gpr[13].lo, pair(-3, 6));
        expect("cross z", ee.gpr[13].hi & 0xFFFFFFFF, f2u(-3));
        expect("VDIV Q", ee.gpr[17].lo, f2u(2));
        expect("VFTOI0", ee.gpr[14].lo, 1ull | (2ull << 32));
        expect("VITOF0", ee.gpr[15].hi, pair(3, 4));
        expect("VCLIP", ee.gpr[18].lo, 9);
        expect("SQC2", bus.read64(0x2020), pair(5, 7));
        expect("VIADDI", ee.gpr[19].lo, 5);
        expect("VMFIR", ee.gpr[16].lo & 0xFFFFFFFF, 5);
    }
    std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures != 0;
}
