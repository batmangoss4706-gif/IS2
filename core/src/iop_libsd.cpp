// Built-in libsd: Sony's sound library for the IOP, written on the host. Games that
// bring their own LIBSD.IRX use that instead; this is for games that load the BIOS
// copy (rom0:LIBSD), so their sound drivers work without a BIOS.
// Function numbers follow the libsd export table.
#include "ps2core/iop_kernel.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ps2 {

namespace {
// SPU2 register offsets
uint32_t coreBase(int core) { return static_cast<uint32_t>(core) * 0x400; }
uint32_t voiceParam(int core, int voice, int index) { return coreBase(core) + static_cast<uint32_t>(voice) * 0x10 + static_cast<uint32_t>(index) * 2; }
uint32_t voiceAddr(int core, int voice) { return coreBase(core) + 0x1C0 + static_cast<uint32_t>(voice) * 0xC; }
uint32_t masterParam(int core, int index) { return 0x760 + static_cast<uint32_t>(core) * 0x28 + static_cast<uint32_t>(index) * 2; }
const uint32_t kSwitchReg[9] = {0x180, 0x184, 0x1A0, 0x1A4, 0x340, 0x188, 0x18C, 0x190, 0x194};   // PMON..VMIXER
}

// Register for a SetParam/GetParam entry: SD_VOICE(core, v) | (index << 8) [| 0x80 for core params].
static uint32_t paramReg(uint32_t entry) {
    const int core = entry & 1, voice = (entry >> 1) & 0x1F, index = (entry >> 8) & 0xFF;
    if (index <= 7) return voiceParam(core, voice, index);
    if (index == 8) return coreBase(core) + 0x198;              // MMIX
    if (index >= 9 && index <= 0x12) return masterParam(core, index - 9);
    return 0xFFFF;
}

void IopKernel::libLibsd(int fn) {
    const uint32_t entry = arg(0) & 0xFFFF;
    const int core = entry & 1;
    switch (fn) {
    case 2: ret(0); break;                                      // sceSdQuit
    case 4: {                                                   // sceSdInit(flag)
        for (int c = 0; c < 2; ++c) {
            sdSetReg(coreBase(c) + 0x19A, 0x8000);              // ATTR: SPU2 on
            sdSetReg(coreBase(c) + 0x1A4, 0xFFFF); sdSetReg(coreBase(c) + 0x1A6, 0xFF);   // all keys off
            sdSetReg(coreBase(c) + 0x198, c ? 0x0FFC : 0x0FF0);   // MMIX
            for (int i = 0; i < 4; ++i) sdSetReg(coreBase(c) + 0x188 + static_cast<uint32_t>(i) * 4, 0), sdSetReg(coreBase(c) + 0x18A + static_cast<uint32_t>(i) * 4, 0);
            for (int i = 0; i < 8; ++i) sdSetReg(masterParam(c, i), c && (i == 4 || i == 5) ? 0x7FFF : 0);   // silent; core 0 goes into core 1 at full volume
        }
        sd_ = SdState{};
        ret(0); break; }
    case 5: { const uint32_t r = paramReg(entry); if (r != 0xFFFF) sdSetReg(r, static_cast<uint16_t>(arg(1))); ret(0); break; }   // SetParam
    case 6: { const uint32_t r = paramReg(entry); ret(r != 0xFFFF ? sdReg(r) : 0); break; }                                       // GetParam
    case 7: case 8: {                                           // SetSwitch(entry, value) / GetSwitch
        const int index = static_cast<int>((entry >> 8) & 0xFF) - 0x13;
        if (index < 0 || index > 8) { ret(0); break; }
        const uint32_t r = coreBase(core) + kSwitchReg[index];
        if (fn == 7) {
            if (index == 2 || index == 3) {                     // KON/KOFF: write high (voices 16-23) first is fine
                sdSetReg(r, static_cast<uint16_t>(arg(1)));
                sdSetReg(r + 2, static_cast<uint16_t>((arg(1) >> 16) & 0xFF));
            } else {
                sdSetReg(r, static_cast<uint16_t>(arg(1)));
                sdSetReg(r + 2, static_cast<uint16_t>((arg(1) >> 16) & 0xFF));
            }
            ret(0);
        } else ret(sdReg(r) | (static_cast<uint32_t>(sdReg(r + 2) & 0xFF) << 16));
        break; }
    case 9: case 10: {                                          // SetAddr(entry, bytes) / GetAddr
        const int index = static_cast<int>((entry >> 8) & 0xFF), voice = (entry >> 1) & 0x1F;
        uint32_t r = 0;
        switch (index) {
        case 0x1C: r = coreBase(core) + 0x2E0; break;           // ESA
        case 0x1D: r = coreBase(core) + 0x33C; break;           // EEA (high word only)
        case 0x1E: r = coreBase(core) + 0x1A8; break;           // TSA
        case 0x1F: r = coreBase(core) + 0x19C; break;           // IRQA
        case 0x20: r = voiceAddr(core, voice); break;           // SSA
        case 0x21: r = voiceAddr(core, voice) + 4; break;       // LSAX
        case 0x22: r = voiceAddr(core, voice) + 8; break;       // NAX
        default: ret(0); return;
        }
        if (fn == 9) {
            const uint32_t v = arg(1);
            sdSetReg(r, static_cast<uint16_t>(v >> 17));
            if (index != 0x1D) sdSetReg(r + 2, static_cast<uint16_t>((v >> 1) & 0xFFFF));
            ret(0);
        } else {
            uint32_t v = static_cast<uint32_t>(sdReg(r)) << 17;
            if (index != 0x1D) v |= static_cast<uint32_t>(sdReg(r + 2)) << 1;
            else v |= 0x1FFFF;
            ret(v);
        }
        break; }
    case 11: case 12: {                                         // SetCoreAttr / GetCoreAttr
        const uint32_t attrReg = coreBase(core) + 0x19A;
        uint16_t attr = sdReg(attrReg);
        int bit = -1, width = 1;
        switch (entry & ~1u) {
        case 2: bit = 7; break;                                 // effects
        case 4: bit = 6; break;                                 // IRQ
        case 6: bit = 14; break;                                // mute
        case 8: bit = 8; width = 6; break;                      // noise clock
        default: break;
        }
        if (bit < 0) { ret(0); break; }
        const uint16_t mask = static_cast<uint16_t>(((1u << width) - 1) << bit);
        if (fn == 11) {
            attr = static_cast<uint16_t>((attr & ~mask) | ((arg(1) << bit) & mask));
            sdSetReg(attrReg, attr);
            ret(0);
        } else ret((attr & mask) >> bit);
        break; }
    case 13: {                                                  // Note2Pitch(center_note, center_fine, note, fine)
        const double semis = (static_cast<int>(arg(2)) - static_cast<int>(arg(0))) +
                             (static_cast<int16_t>(arg(3)) - static_cast<int>(arg(1))) / 128.0;
        ret(static_cast<uint32_t>(std::clamp(4096.0 * std::pow(2.0, semis / 12.0), 0.0, 16383.0)));
        break; }
    case 14: {                                                  // Pitch2Note(center_note, center_fine, pitch)
        const double p = std::max<double>(arg(2), 1);
        const double semis = 12.0 * std::log2(p / 4096.0) + arg(0) + arg(1) / 128.0;
        const int note = static_cast<int>(std::floor(semis));
        ret(static_cast<uint32_t>((note << 8) | (static_cast<int>((semis - note) * 128) & 0x7F)));
        break; }
    case 15: case 16: {                                         // ProcBatch(batch, rets, num) / ProcBatchEx
        const uint32_t batch = arg(0), rets = arg(1), num = fn == 15 ? arg(2) : arg(2);
        const uint32_t saveA0 = cpu.gpr[4], saveA1 = cpu.gpr[5], saveRa = cpu.gpr[31];
        for (uint32_t i = 0; i < num && i < 512; ++i) {
            const uint32_t e = batch + i * 8;
            const uint16_t func = static_cast<uint16_t>(cpu.read32(e) & 0xFFFF), ent = static_cast<uint16_t>(cpu.read32(e) >> 16);
            const uint32_t value = cpu.read32(e + 4);
            cpu.gpr[4] = ent; cpu.gpr[5] = value;
            int sub = -1;
            switch (func) {
            case 1: sub = 5; break; case 2: sub = 7; break; case 3: sub = 9; break; case 4: sub = 11; break;
            case 0x11: sub = 6; break; case 0x12: sub = 8; break; case 0x13: sub = 10; break; case 0x14: sub = 12; break;
            case 5: cpu.write32(value, ent); break;             // write IOP memory
            default: break;
            }
            if (sub >= 0) libLibsd(sub);
            if (rets && sub >= 0 && (func & 0x10)) cpu.write32(rets + i * 4, cpu.gpr[2]);
        }
        cpu.gpr[4] = saveA0; cpu.gpr[5] = saveA1; cpu.gpr[31] = saveRa;
        ret(num); break; }
    case 17: {                                                  // VoiceTrans(channel, mode, iop, spu, size)
        const int ch = static_cast<int>(arg(0)) & 1;
        const uint32_t mode = arg(1), iop = arg(2) & 0x1FFFFF, spuAddr = arg(3), size = arg(4);
        std::vector<uint8_t>& ram = spu.ram();
        if ((mode & 3) == 2) { ret(0); break; }                 // stop
        for (uint32_t i = 0; i < size; ++i) {
            const uint32_t s = (spuAddr + i) & (static_cast<uint32_t>(ram.size()) - 1);
            if ((mode & 3) == 0) ram[s] = cpu.read8(iop + i);
            else cpu.write8(iop + i, ram[s]);
        }
        if ((mode & 3) == 0) spu.dmaWrote(ch, spuAddr, size);
        sd_.voiceTransPending[ch] = true;                       // completion handler runs from sdEvents
        ret(size); break; }
    case 18: {                                                  // BlockTrans(channel, mode, iop, size, [start])
        const int ch = static_cast<int>(arg(0)) & 1;
        const uint32_t mode = arg(1);
        if ((mode & 3) == 2) { sd_.blockOn[ch] = false; ret(0); break; }   // stop
        sd_.blockOn[ch] = true;
        sd_.blockLoop[ch] = mode & 0x10;
        sd_.blockAddr[ch] = arg(2) & 0x1FFFFF;
        sd_.blockSize[ch] = std::max<uint32_t>(arg(3), 0x400) & ~0x3FFu;
        sd_.blockPos[ch] = (mode & 3) == 3 ? std::min(((arg(4) & 0x1FFFFF) - sd_.blockAddr[ch]) & ~0x3FFu, sd_.blockSize[ch] - 0x400) : 0;
        ret(0); break; }
    case 19: ret(1); break;                                     // VoiceTransStatus: finished
    case 20: {                                                  // BlockTransStatus: (half << 24) | current address
        const int ch = static_cast<int>(arg(0)) & 1;
        const uint32_t half = sd_.blockPos[ch] >= sd_.blockSize[ch] / 2 ? 1 : 0;
        ret((half << 24) | ((sd_.blockAddr[ch] + sd_.blockPos[ch]) & 0xFFFFFF));
        break; }
    case 21: { const uint32_t old = sd_.transCallback[core]; sd_.transCallback[core] = arg(1); ret(old); break; }
    case 22: { const uint32_t old = sd_.irqCallback; sd_.irqCallback = arg(0); ret(old); break; }
    case 23: case 25: case 31: case 32: case 33: ret(0); break; // effects: not emulated
    case 24: for (int i = 0; i < 5; ++i) cpu.write32(arg(1) + static_cast<uint32_t>(i) * 4, 0); ret(0); break;
    case 26: {                                                  // SetTransIntrHandler(core, handler, arg)
        const int c = static_cast<int>(arg(0)) & 1;
        const uint32_t old = sd_.transHandler[c];
        sd_.transHandler[c] = arg(1); sd_.transArg[c] = arg(2); sd_.transGp[c] = cpu.gpr[28];
        ret(old); break; }
    case 27: {                                                  // SetSpu2IntrHandler(handler, arg)
        const uint32_t old = sd_.spu2Handler;
        sd_.spu2Handler = arg(0); sd_.spu2Arg = arg(1); sd_.spu2Gp = cpu.gpr[28];
        ret(old); break; }
    case 28: ret(sd_.transArg[arg(0) & 1]); break;
    case 29: ret(sd_.spu2Arg); break;
    case 30: { const int c = static_cast<int>(arg(0)) & 1; sd_.blockOn[c] = false; ret(0); break; }   // StopTrans
    default: unknownCalls_.push_back(0x1100 | fn); ret(0); break;
    }
}

void IopKernel::sdCallTransHandler(int c) {
    if (sd_.transHandler[c]) {
        const uint32_t h = sd_.transHandler[c], a = sd_.transArg[c], gp = sd_.transGp[c];
        deferredCalls_.push_back([this, h, a, gp, c] { callInInterrupt(h, static_cast<uint32_t>(c), a, 0, gp, nullptr); });
    } else if (sd_.transCallback[c]) {
        const uint32_t h = sd_.transCallback[c], gp = sd_.transGp[c];
        deferredCalls_.push_back([this, h, gp] { callInInterrupt(h, 0, 0, 0, gp, nullptr); });
    }
}

// Completion handlers for voice transfers and the block streams' half-buffer
// interrupts; the SPU2 IRQ goes to the libsd SPU2 handler.
void IopKernel::sdEvents() {
    if (!hostLibsdUsed_) return;
    if (!spu.coreInput) {
        spu.coreInput = [this](int c, int32_t& l, int32_t& r) {
            if (!sd_.blockOn[c]) return;
            // Layout: blocks of 512 bytes left (256 samples) then 512 bytes right.
            const uint32_t pos = sd_.blockPos[c], block = pos & ~0x3FFu, i = (pos & 0x3FF) / 2;
            if (i < 256) {
                const uint32_t base = sd_.blockAddr[c] + block;
                l += static_cast<int16_t>(cpu.read8(base + i * 2) | (cpu.read8(base + i * 2 + 1) << 8));
                r += static_cast<int16_t>(cpu.read8(base + 0x200 + i * 2) | (cpu.read8(base + 0x200 + i * 2 + 1) << 8));
            }
            uint32_t next = pos + 2;
            if ((next & 0x3FF) >= 0x200) next = (next & ~0x3FFu) + 0x400;   // finished this block's 256 samples
            const uint32_t half = sd_.blockSize[c] / 2;
            if ((pos < half && next >= half) || next >= sd_.blockSize[c]) sd_.blockIrqPending |= 1u << c;
            if (next >= sd_.blockSize[c]) {
                next = 0;
                if (!sd_.blockLoop[c]) sd_.blockOn[c] = false;
            }
            sd_.blockPos[c] = next;
        };
        spu.onIrq = [this] {
            raiseIrq(9);
            if (sd_.spu2Handler) {
                const uint32_t h = sd_.spu2Handler, a = sd_.spu2Arg, gp = sd_.spu2Gp;
                const uint32_t bits = (spu.read16(0x7C2) >> 2) & 3;
                deferredCalls_.push_back([this, h, a, gp, bits] { callInInterrupt(h, bits, a, 0, gp, nullptr); });
            }
        };
    }
    for (int c = 0; c < 2; ++c) {
        if (sd_.voiceTransPending[c]) { sd_.voiceTransPending[c] = false; sdCallTransHandler(c); }
        if (sd_.blockIrqPending & (1u << c)) { sd_.blockIrqPending &= ~(1u << c); sdCallTransHandler(c); }
    }
}

} // namespace ps2
