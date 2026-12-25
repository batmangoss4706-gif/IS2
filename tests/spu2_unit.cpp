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
    // The chip records its own output at the start of the sound RAM. Vice City's sound driver plays a
    // steady tone on voice 23 of core 1 (volume 0xFF, pitch 0x3FFF) and waits until it finds it in
    // the ring at byte 0x3000, core 1's left output.
    auto ring = [&](uint32_t word) {
        int most = 0;
        for (uint32_t i = 0; i < 512; ++i) most = std::max(most, std::abs(static_cast<int>(static_cast<int16_t>(spu.ram()[(word + i) * 2] | spu.ram()[(word + i) * 2 + 1] << 8))));
        return most;
    };
    for (int i = 0; i < 1024; ++i) spu.tick();
    if (ring(0x1000) || ring(0x1800)) { std::printf("spu2 test FAILED: silence recorded as sound\n"); return 1; }
    const uint32_t v23 = 0x400 + 23 * 0x10, a23 = 0x400 + 0x1C0 + 23 * 0xC;
    w(a23, 0); w(a23 + 2, 0x2800);
    w(v23, 0x00FF); w(v23 + 2, 0); w(v23 + 4, 0x3FFF); w(v23 + 6, 0x000F); w(v23 + 8, 0x0005);
    w(0x400 + 0x188, 0xFFFF); w(0x400 + 0x18A, 0x00FF); w(0x400 + 0x190, 0xFFFF); w(0x400 + 0x192, 0x00FF);
    w(0x400 + 0x1A2, 0x0080);
    for (int i = 0; i < 1024; ++i) spu.tick();
    std::printf("recorded: left %d, right %d, core 0 %d\n", ring(0x1800), ring(0x1A00), ring(0x1000));
    if (ring(0x1800) < 100 || ring(0x1A00) || ring(0x1000)) { std::printf("spu2 test FAILED: output not recorded\n"); return 1; }
    // An IRQ address inside a ring: once for every 512 samples, when it is let through again.
    irqs = 0;
    w(0x400 + 0x19C, 0); w(0x400 + 0x19E, 0x1234); w(0x400 + 0x19A, 0x0040);
    for (int i = 0; i < 5120; ++i) { spu.tick(); if (spu.read16(0x7C2)) { w(0x400 + 0x19A, 0); w(0x400 + 0x19A, 0x0040); } }
    if (irqs != 10) { std::printf("spu2 test FAILED: %d interrupts from the recorded output\n", irqs); return 1; }
    std::printf("spu2 test passed\n");
    return 0;
}
