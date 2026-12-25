// SPU2 sound chip: ADPCM voices with ADSR envelopes, mixed to 48 kHz stereo.
// Not yet emulated: reverb, noise, pitch modulation, volume sweeps.
#include "ps2core/spu2.h"
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace ps2 {

namespace {
constexpr uint32_t kRamBytes = 2u * 1024 * 1024;
constexpr uint32_t kRamWordsMask = kRamBytes / 2 - 1;
// register offsets within a core (core 1 is +0x400)
constexpr uint32_t kVoiceAddr = 0x1C0, kAttr = 0x19A, kIrqa = 0x19C, kKon = 0x1A0, kKoff = 0x1A4, kTsa = 0x1A8,
                   kData = 0x1AC, kVmixl = 0x188, kVmixr = 0x190, kEndx = 0x340, kStatx = 0x344;
constexpr uint32_t kIrqInfo = 0x7C2;
constexpr int32_t kFilter[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};

int32_t fixedVolume(uint16_t v) {
    if (v & 0x8000) return 0x7FFF;                   // sweeping volume: approximated as full
    return static_cast<int16_t>(static_cast<uint16_t>(v << 1));
}
int32_t clamp16(int32_t v) { return std::clamp(v, -32768, 32767); }
}

Spu2::Spu2() { reset(); }

void Spu2::reset() {
    regs_.assign(0x800 / 2, 0);
    ram_.assign(kRamBytes, 0);
    for (Core& c : cores_) c = Core{};
    for (int c = 0; c < 2; ++c) { adma_[c].clear(); admaPos_[c] = 0; }
    statx_[0] = statx_[1] = 0;
    output.clear();
    samples_ = 0;
}

uint32_t Spu2::transferAddress(int core) const { return (reg32(core, kTsa) & kRamWordsMask) * 2; }

void Spu2::setTransferAddress(int core, uint32_t bytes) {
    const uint32_t w = (bytes / 2) & kRamWordsMask;
    regs_[(core * 0x400 + kTsa) / 2] = static_cast<uint16_t>(w >> 16);
    regs_[(core * 0x400 + kTsa + 2) / 2] = static_cast<uint16_t>(w);
}

uint16_t Spu2::read16(uint32_t off) {
    off &= 0x7FE;
    const int core = off >= 0x400 && off < 0x760 ? 1 : (off >= 0x788 && off < 0x7B0 ? 1 : 0);
    const uint32_t r = off < 0x760 ? off & 0x3FF : off;
    if (off < 0x760) {
        if (r < 0x180 && (r & 0xF) == 0xA) {                          // ENVX
            return static_cast<uint16_t>(cores_[core].voices[r >> 4].level);
        }
        if (r >= kVoiceAddr && r < kVoiceAddr + 24 * 0xC) {
            const int v = static_cast<int>((r - kVoiceAddr) / 0xC);
            const uint32_t field = (r - kVoiceAddr) % 0xC;
            if (field == 8) return static_cast<uint16_t>(cores_[core].voices[v].nax >> 16);     // NAX hi
            if (field == 0xA) return static_cast<uint16_t>(cores_[core].voices[v].nax);         // NAX lo
        }
        if (r == kEndx) return static_cast<uint16_t>(cores_[core].endx);
        if (r == kEndx + 2) return static_cast<uint16_t>(cores_[core].endx >> 16);
        if (r == kStatx) return statx_[core];
    }
    return regs_[off / 2];
}

void Spu2::write16(uint32_t off, uint16_t value) {
    off &= 0x7FE;
    const uint16_t old = regs_[off / 2];
    regs_[off / 2] = value;
    if (off >= 0x760) {
        if (off == kIrqInfo) regs_[off / 2] = old & value;            // writing clears bits
        return;
    }
    const int core = off >= 0x400 ? 1 : 0;
    const uint32_t r = off & 0x3FF;
    if (r >= kVoiceAddr && r < kVoiceAddr + 24 * 0xC) {
        const int v = static_cast<int>((r - kVoiceAddr) / 0xC);
        const uint32_t field = (r - kVoiceAddr) % 0xC;
        if (field == 4 || field == 6) {                               // LSAX: takes effect at once, also mid-sound
            Voice& vc = cores_[core].voices[v];
            vc.lsa = reg32(core, kVoiceAddr + static_cast<uint32_t>(v) * 0xC + 4) & kRamWordsMask & ~7u;
            vc.lsaSet = true;
        }
        return;
    }
    switch (r) {
    case kKon: keyOn(core, value); return;
    case kKon + 2: keyOn(core, static_cast<uint32_t>(value & 0xFF) << 16); return;
    case kKoff: keyOff(core, value); return;
    case kKoff + 2: keyOff(core, static_cast<uint32_t>(value & 0xFF) << 16); return;
    case kEndx: cores_[core].endx &= 0xFF0000; return;
    case kEndx + 2: cores_[core].endx &= 0xFFFF; return;
    case kAttr: {
        const uint16_t dmaMode = (value >> 4) & 3, oldDmaMode = (old >> 4) & 3;
        if (!dmaMode) statx_[core] &= static_cast<uint16_t>(~0x80u);
        else if (!oldDmaMode) statx_[core] |= 0x80;
        if ((old & 0x40) && !(value & 0x40)) regs_[kIrqInfo / 2] &= static_cast<uint16_t>(~(4u << core));
        return; }
    case kAdmas:
        if (!((value >> core) & 1)) { adma_[core].clear(); admaPos_[core] = 0; }   // stream stopped
        return;
    case kData: {                                                    // PIO write at TSA, which then advances
        uint32_t w = reg32(core, kTsa) & kRamWordsMask;
        ++pioWords;
        ram_[w * 2] = static_cast<uint8_t>(value);
        ram_[w * 2 + 1] = static_cast<uint8_t>(value >> 8);
        checkIrqRange(w, 1);
        w = (w + 1) & kRamWordsMask;
        regs_[(core * 0x400 + kTsa) / 2] = static_cast<uint16_t>(w >> 16);
        regs_[(core * 0x400 + kTsa + 2) / 2] = static_cast<uint16_t>(w);
        return; }
    default:
        return;
    }
}

void Spu2::dmaWrote(int, uint32_t startBytes, uint32_t bytes) { dmaBytes += bytes; checkIrqRange(startBytes / 2, bytes / 2); }

void Spu2::dmaFinished(int core) { statx_[core] |= 0x80; }

void Spu2::admaWrite(int core, const uint8_t* data, uint32_t bytes) {
    auto& q = adma_[core];
    if (admaPos_[core] > 48000) { q.erase(q.begin(), q.begin() + static_cast<std::ptrdiff_t>(admaPos_[core])); admaPos_[core] = 0; }
    for (uint32_t off = 0; off + 1024 <= bytes; off += 1024) {          // 512 bytes of left, then 512 of right
        for (int i = 0; i < 256; ++i) {
            int16_t l, r;
            std::memcpy(&l, data + off + i * 2, 2);
            std::memcpy(&r, data + off + 512 + i * 2, 2);
            q.emplace_back(l, r);
        }
    }
    dmaBytes += bytes;
}

std::string Spu2::describe() const {
    char b[400];
    std::string out;
    std::snprintf(b, sizeof b, " pio_words=%llu", static_cast<unsigned long long>(pioWords));
    out += b;
    for (int c = 0; c < 2; ++c) {
        const uint32_t mv = 0x760 + static_cast<uint32_t>(c) * 0x28;
        std::snprintf(b, sizeof b, " core%d[attr=%04X vmixl=%04X%04X vmixr=%04X%04X mmix=%04X mvol=%04X/%04X irqa=%05X]", c,
                      reg(c, kAttr), reg(c, kVmixl + 2), reg(c, kVmixl), reg(c, kVmixr + 2), reg(c, kVmixr), reg(c, 0x198),
                      regs_[mv / 2], regs_[(mv + 2) / 2], reg32(c, kIrqa));
        out += b;
    }
    out += " live voices:";
    for (int c = 0; c < 2; ++c)
        for (int v = 0; v < 24; ++v) {
            const Voice& vc = cores_[c].voices[v];
            if (!vc.on) continue;
            const uint32_t vb = static_cast<uint32_t>(v) * 0x10;
            std::snprintf(b, sizeof b, " [c%d v%d ssa=%05X nax=%05X lsa=%05X pitch=%04X vol=%04X/%04X adsr=%04X/%04X env=%04X ph=%d last=%d]",
                          c, v, vc.ssa, vc.nax, vc.lsa, reg(c, vb + 4), reg(c, vb), reg(c, vb + 2), reg(c, vb + 6), reg(c, vb + 8),
                          vc.level, static_cast<int>(vc.phase), vc.hist[1]);
            out += b;
        }
    return out;
}

int Spu2::activeVoices() const {
    int n = 0;
    for (const Core& c : cores_) for (const Voice& v : c.voices) n += v.on ? 1 : 0;
    return n;
}

void Spu2::keyOn(int core, uint32_t mask) {
    for (int v = 0; v < 24; ++v) {
        if (!(mask & (1u << v))) continue;
        ++keyOns;
        if (keyOns <= 6) {
            char b[200];
            const uint32_t vb = static_cast<uint32_t>(v) * 0x10, ab = kVoiceAddr + static_cast<uint32_t>(v) * 0xC;
            std::snprintf(b, sizeof b, " [c%d v%d ssa=%05X pitch=%04X vol=%04X/%04X adsr=%04X/%04X blk=%02X%02X]", core, v,
                          reg32(core, ab) & kRamWordsMask, reg(core, vb + 4), reg(core, vb), reg(core, vb + 2),
                          reg(core, vb + 6), reg(core, vb + 8), ram_[(reg32(core, ab) & kRamWordsMask) * 2],
                          ram_[(reg32(core, ab) & kRamWordsMask) * 2 + 1]);
            lastKeyOns += b;
        }
        Voice& vc = cores_[core].voices[v];
        const uint32_t base = kVoiceAddr + static_cast<uint32_t>(v) * 0xC;
        vc.ssa = reg32(core, base) & kRamWordsMask & ~7u;
        vc.lsa = reg32(core, base + 4) & kRamWordsMask & ~7u;
        vc.lsaSet = false;                                           // loop-start flags in the new sound count again
        vc.nax = vc.ssa;
        vc.on = true;
        vc.counter = 0;
        vc.decodedIndex = 28;
        vc.prev1 = vc.prev2 = 0;
        std::memset(vc.hist, 0, sizeof vc.hist);
        vc.phase = Voice::Attack;
        vc.level = 0;
        vc.envCounter = 0;
        cores_[core].endx &= ~(1u << v);
    }
}

void Spu2::keyOff(int core, uint32_t mask) {
    for (int v = 0; v < 24; ++v) {
        if (!(mask & (1u << v))) continue;
        Voice& vc = cores_[core].voices[v];
        if (vc.phase != Voice::Off) { vc.phase = Voice::Release; vc.envCounter = 0; }
    }
}

void Spu2::checkIrq(int core, uint32_t addrWords) {
    if (!(reg(core, kAttr) & 0x40)) return;
    const uint32_t irqa = reg32(core, kIrqa) & kRamWordsMask;
    if (irqa != addrWords) return;
    if (regs_[kIrqInfo / 2] & (4u << core)) return;
    regs_[kIrqInfo / 2] |= static_cast<uint16_t>(4u << core);
    ++irqsRaised;
    if (onIrq) onIrq();
}

void Spu2::checkIrqRange(uint32_t start, uint32_t words) {
    for (int core = 0; core < 2; ++core) {
        if (!(reg(core, kAttr) & 0x40)) continue;
        const uint32_t irqa = reg32(core, kIrqa) & kRamWordsMask;
        if (((irqa - start) & kRamWordsMask) < words) checkIrq(core, irqa);
    }
}

// Decodes the 16-byte ADPCM block at nax: 28 samples, plus loop flags.
void Spu2::decodeBlock(int core, int v) {
    Voice& vc = cores_[core].voices[v];
    const uint8_t* b = &ram_[(vc.nax & kRamWordsMask) * 2];
    checkIrqRange(vc.nax, 8);
    int shift = b[0] & 0xF;
    if (shift > 12) shift = 9;
    const int filter = std::min((b[0] >> 4) & 7, 4);
    if ((b[1] & 4) && !vc.lsaSet) vc.lsa = vc.nax;                    // loop start flag
    for (int i = 0; i < 28; ++i) {
        const int nibble = (b[2 + i / 2] >> ((i & 1) * 4)) & 0xF;
        int32_t s = static_cast<int16_t>(static_cast<uint16_t>(nibble << 12)) >> shift;
        s += (vc.prev1 * kFilter[filter][0] + vc.prev2 * kFilter[filter][1] + 32) >> 6;
        s = clamp16(s);
        vc.prev2 = vc.prev1;
        vc.prev1 = s;
        vc.decoded[i] = static_cast<int16_t>(s);
    }
    vc.decodedIndex = 0;
    // Where to read next once these samples are used up.
    const uint8_t flags = b[1];
    if (flags & 1) {                                                  // loop end
        cores_[core].endx |= 1u << v;
        if (flags & 2) vc.nax = vc.lsa;                               // repeat
        else { vc.nax = (vc.nax + 8) & kRamWordsMask; vc.blockEndsVoice = true; return; }
    } else {
        vc.nax = (vc.nax + 8) & kRamWordsMask;
    }
    vc.blockEndsVoice = false;
}

void Spu2::stepEnvelope(int core, int v) {
    Voice& vc = cores_[core].voices[v];
    const uint16_t a1 = reg(core, static_cast<uint32_t>(v) * 0x10 + 6), a2 = reg(core, static_cast<uint32_t>(v) * 0x10 + 8);
    bool exp = false, decr = false;
    int shift = 0, step = 0, target = 0;
    switch (vc.phase) {
    case Voice::Attack: exp = a1 & 0x8000; shift = (a1 >> 10) & 0x1F; step = 7 - ((a1 >> 8) & 3); target = 0x7FFF; break;
    case Voice::Decay: exp = true; decr = true; shift = (a1 >> 4) & 0xF; step = -8; target = ((a1 & 0xF) + 1) << 11; break;
    case Voice::Sustain:
        exp = a2 & 0x8000; decr = a2 & 0x4000; shift = (a2 >> 8) & 0x1F; step = 7 - ((a2 >> 6) & 3);
        if (decr) step = ~step;
        break;
    case Voice::Release: exp = a2 & 0x20; decr = true; shift = a2 & 0x1F; step = -8; target = 0; break;
    default: return;
    }
    uint32_t counterInc = 0x8000u >> std::max(0, shift - 11);
    int32_t levelInc = step << std::max(0, 11 - shift);
    if (exp) {
        if (!decr && vc.level > 0x6000) counterInc >>= 2;
        if (decr) levelInc = static_cast<int16_t>((levelInc * vc.level) >> 15);
    }
    counterInc = std::max<uint32_t>(1, counterInc);
    vc.envCounter += static_cast<int32_t>(counterInc);
    if (vc.envCounter >= 0x8000) {
        vc.envCounter = 0;
        vc.level = std::clamp(vc.level + levelInc, 0, 0x7FFF);
    }
    if (vc.phase == Voice::Sustain) return;
    if ((!decr && vc.level >= target) || (decr && vc.level <= target)) {
        if (vc.phase == Voice::Attack) vc.phase = Voice::Decay;
        else if (vc.phase == Voice::Decay) vc.phase = Voice::Sustain;
        else { vc.phase = Voice::Off; vc.on = false; vc.level = 0; }
    }
}

// The voice's next output sample (before volume), advancing by its pitch.
int32_t Spu2::voiceSample(int core, int v) {
    Voice& vc = cores_[core].voices[v];
    const uint32_t pitch = std::min<uint32_t>(reg(core, static_cast<uint32_t>(v) * 0x10 + 4), 0x3FFF);
    vc.counter += pitch;
    while (vc.counter >= 0x1000) {
        vc.counter -= 0x1000;
        if (vc.decodedIndex >= 28) {
            if (vc.blockEndsVoice) {                                  // played the last block, no loop
                vc.blockEndsVoice = false;
                vc.on = false; vc.phase = Voice::Off; vc.level = 0;
                return 0;
            }
            decodeBlock(core, v);
        }
        vc.hist[0] = vc.hist[1];
        vc.hist[1] = vc.decoded[vc.decodedIndex++];
    }
    // linear interpolation between the last two samples
    const int32_t frac = static_cast<int32_t>(vc.counter);
    return vc.hist[0] + (((vc.hist[1] - vc.hist[0]) * frac) >> 12);
}

// The chip keeps recording its own output into the start of the sound RAM: rings of 512
// samples per signal. Games read them back (Vice City's sound driver times its streams
// with a test tone it looks for there), or set an IRQ address inside one as a clock.
void Spu2::capture(uint32_t ringWords, int32_t v) {
    const uint32_t w = ringWords + (static_cast<uint32_t>(samples_) & 0x1FF);
    const auto s = static_cast<uint16_t>(static_cast<int16_t>(clamp16(v)));
    ram_[w * 2] = static_cast<uint8_t>(s);
    ram_[w * 2 + 1] = static_cast<uint8_t>(s >> 8);
}

// One sample's worth of the rings passed by: does an IRQ address lie there?
void Spu2::checkRingIrqs() {
    for (int core = 0; core < 2; ++core) {
        if (!(reg(core, kAttr) & 0x40)) continue;
        const uint32_t irqa = reg32(core, kIrqa) & kRamWordsMask;
        // 0x0400..0x1FFF: recorded output; 0x2000..0x27FF: the stream inputs, read while a stream plays
        if (irqa < 0x400 || irqa >= 0x2800 || (irqa & 0x1FF) != (samples_ & 0x1FF)) continue;
        if (irqa >= 0x2000 && !admaActive(irqa >= 0x2400 ? 1 : 0)) continue;
        checkIrq(core, irqa);
    }
}

void Spu2::tick() {
    int32_t outL = 0, outR = 0;
    checkRingIrqs();
    for (int core = 0; core < 2; ++core) {
        const uint32_t vmixl = reg(core, kVmixl) | (static_cast<uint32_t>(reg(core, kVmixl + 2)) << 16);
        const uint32_t vmixr = reg(core, kVmixr) | (static_cast<uint32_t>(reg(core, kVmixr + 2)) << 16);
        const uint32_t wetl = reg(core, kVmixl + 4) | (static_cast<uint32_t>(reg(core, kVmixl + 6)) << 16);
        const uint32_t wetr = reg(core, kVmixr + 4) | (static_cast<uint32_t>(reg(core, kVmixr + 6)) << 16);
        const uint32_t base = core ? 0x800 : 0;                        // where this core's rings start
        int32_t l = 0, r = 0, wl = 0, wr = 0, voice1 = 0, voice3 = 0;
        for (int v = 0; v < 24; ++v) {
            Voice& vc = cores_[core].voices[v];
            if (!vc.on) continue;
            const int32_t s = voiceSample(core, v);
            stepEnvelope(core, v);
            if (!vc.on) continue;
            const int32_t e = (s * vc.level) >> 15;
            const uint32_t vb = static_cast<uint32_t>(v) * 0x10, bit = 1u << v;
            const int32_t vl = (e * fixedVolume(reg(core, vb))) >> 15, vr = (e * fixedVolume(reg(core, vb + 2))) >> 15;
            if (vmixl & bit) l += vl;
            if (vmixr & bit) r += vr;
            if (wetl & bit) wl += vl;
            if (wetr & bit) wr += vr;
            if (v == 1) voice1 = e; else if (v == 3) voice3 = e;
        }
        capture(0x400 + base, voice1);
        capture(0x600 + base, voice3);
        capture(0x1000 + base, l);
        capture(0x1200 + base, r);
        capture(0x1400 + base, wl);
        capture(0x1600 + base, wr);
        if (coreInput) coreInput(core, l, r);
        if (admaPos_[core] < adma_[core].size()) {                   // AutoDMA stream input
            const auto& smp = adma_[core][admaPos_[core]++];
            l += smp.first; r += smp.second;
            ++admaSamples;
        }
        const uint32_t mv = 0x760 + static_cast<uint32_t>(core) * 0x28;
        const int32_t ml = (clamp16(l) * fixedVolume(regs_[mv / 2])) >> 15, mr = (clamp16(r) * fixedVolume(regs_[(mv + 2) / 2])) >> 15;
        if (core == 0) { capture(0x800, ml); capture(0xA00, mr); }    // core 0's output, on its way into core 1
        outL += ml;
        outR += mr;
    }
    output.push_back(static_cast<int16_t>(clamp16(outL)));
    output.push_back(static_cast<int16_t>(clamp16(outR)));
    if (output.size() > 48000 * 2 * 4) output.erase(output.begin(), output.begin() + 48000 * 2);   // keep at most ~4 s
    ++samples_;
}

} // namespace ps2
