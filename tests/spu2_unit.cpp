// SPU2 self-test: a looping ADPCM square wave on core 0 voice 0 must come out at
// the right pitch and level, stop after key-off, and hit the IRQ address.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include "ps2core/spu2.h"

int main() {
    ps2::Spu2 spu;
    int irqs = 0;
    spu.onIrq = [&] { ++irqs; };
    // One 16-byte block at word 0x2800: filter 0, shift 0, flags = loop start|repeat|end.
    // 28 samples: 14 high (nibble 7), 14 low (nibble 8 = -8) -> square wave, period 28 samples.
    uint8_t* b = &spu.ram()[0x2800 * 2];
    b[0] = 0x00; b[1] = 0x07;
    for (int i = 0; i < 14; ++i) {
        const int n0 = i < 7 ? 7 : 8, n1 = i < 7 ? 7 : 8;
        b[2 + i] = static_cast<uint8_t>(n0 | (n1 << 4));
    }
    auto w = [&](uint32_t off, uint16_t v) { spu.write16(off, v); };
    w(0x1C0, 0x0000); w(0x1C2, 0x2800);            // SSA
    w(0x004, 0x1000);                               // pitch 1.0 (48 kHz)
    w(0x006, 0x000F); w(0x008, 0x1FC0);             // fast attack, sustain level max, slow release... 
    w(0x000, 0x3FFF); w(0x002, 0x3FFF);             // voice volume
    w(0x188, 0x0001); w(0x190, 0x0001);             // dry mix voice 0
    w(0x760, 0x3FFF); w(0x762, 0x3FFF);             // core 0 master volume
    w(0x19C, 0x0000); w(0x19E, 0x2800); w(0x19A, 0x0040);   // IRQ at the block, enabled
    w(0x1A0, 0x0001);                               // key on
    for (int i = 0; i < 4800; ++i) spu.tick();
    int peak = 0, crossings = 0, prev = 0;
    for (size_t i = 2400 * 2; i < spu.output.size(); i += 2) {
        const int s = spu.output[i];
        peak = std::max(peak, std::abs(s));
        if ((prev < 0) != (s < 0)) ++crossings;
        prev = s;
    }
    // 2400 samples / 28-sample period = ~86 periods -> ~171 sign changes
    std::printf("peak %d, sign changes %d, irqs %d\n", peak, crossings, irqs);
    if (peak < 4000 || crossings < 150 || crossings > 190 || irqs != 1) { std::printf("spu2 test FAILED\n"); return 1; }
    w(0x1A4, 0x0001);                               // key off -> release
    spu.output.clear();
    for (int i = 0; i < 48000; ++i) spu.tick();
    int tail = 0;
    for (size_t i = spu.output.size() - 200; i < spu.output.size(); ++i) tail = std::max(tail, std::abs(static_cast<int>(spu.output[i])));
    if (tail != 0) { std::printf("spu2 test FAILED: still sounding after key-off (%d)\n", tail); return 1; }
    std::printf("spu2 test passed\n");
    return 0;
}
