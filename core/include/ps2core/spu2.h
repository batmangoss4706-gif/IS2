// SPU2: the PS2 sound chip. Two cores of 24 voices each play 4-bit ADPCM samples
// from 2 MB of sound RAM with ADSR envelopes, then mix to 48 kHz stereo.
// Registers live at 0x1F900000 (IOP address space); IOP DMA channels 4 and 7 fill RAM.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ps2 {

class Snap;

class Spu2 {
public:
    void snapshot(Snap& s);
    Spu2();
    void reset();

    uint16_t read16(uint32_t offset);               // offset from 0x1F900000, 0..0x7FF
    void write16(uint32_t offset, uint16_t value);

    // Sound RAM (2 MB, 1M 16-bit words). DMA addresses are in 16-bit words.
    std::vector<uint8_t>& ram() { return ram_; }
    uint32_t transferAddress(int core) const;      // TSA, in bytes
    void setTransferAddress(int core, uint32_t bytes);
    void dmaWrote(int core, uint32_t startBytes, uint32_t bytes);   // checks IRQ addresses
    void dmaFinished(int core);                    // STATX "ready" bit

    // AutoDMA: with a core's ADMAS bit set, DMA data is streamed PCM for that core's
    // input (blocks of 256 left then 256 right 16-bit samples), played at 48 kHz.
    bool admaActive(int core) const { return (reg(core, kAdmas) >> core) & 1; }
    void admaWrite(int core, const uint8_t* data, uint32_t bytes);
    size_t admaQueued(int core) const { return adma_[core].size() - admaPos_[core]; }   // stereo samples waiting
    uint64_t admaSamples = 0;

    // Produces one 48 kHz stereo sample; call 48000 times per emulated second.
    void tick();
    // Raised when a core's IRQ address is reached (IOP interrupt 9).
    std::function<void()> onIrq;
    // Streamed 16-bit PCM entering a core (AutoDMA / block transfers), one stereo sample per tick.
    std::function<void(int core, int32_t& l, int32_t& r)> coreInput;

    // Mixed output, interleaved L/R. Callers drain it.
    std::vector<int16_t> output;
    uint64_t samples() const { return samples_; }
    // diagnostics
    uint64_t keyOns = 0, dmaBytes = 0, irqsRaised = 0, pioWords = 0;
    int activeVoices() const;
    std::string describe() const;
    std::string lastKeyOns;

private:
    // A volume that glides by itself (volume registers with bit 15 set).
    struct Sweep { int32_t level = 0, counter = 0; };
    struct Voice {
        Sweep sweep[2];
        int32_t out = 0;                           // last sample after the envelope: bends the next voice's pitch (PMON)
        int32_t idle = 0;                          // silent voices: 1/4096 samples into the current block
        bool on = false;
        uint32_t ssa = 0, lsa = 0, nax = 0;        // in 16-bit words
        bool lsaSet = false;                       // LSAX written while it plays: loop-start flags don't move it (until the next key on)
        uint32_t counter = 0;                       // pitch counter, 12-bit fraction
        int16_t decoded[28] = {};
        int decodedIndex = 28;                      // 28 = need a new block
        int32_t prev1 = 0, prev2 = 0;
        int16_t hist[4] = {};                       // last samples, for interpolation
        // envelope
        enum Phase { Off, Attack, Decay, Sustain, Release } phase = Off;
        int32_t level = 0;
        int32_t envCounter = 0;
        bool blockEndsVoice = false;               // the current block ends the sound (no loop)
    };
    struct Core {
        Voice voices[24];
        uint32_t endx = 0;
        Sweep master[2];
        int32_t noise = 1, noiseTimer = 0;         // the noise generator, shared by the core's voices
        // effects (reverb): worked out for every second sample
        uint32_t effectAt = 0;
        int32_t effectIn[2] = {}, effectOut[2] = {}, effectBefore[2] = {};
    };
    Core cores_[2];
    static constexpr uint32_t kAdmas = 0x1B0;
    std::vector<std::pair<int16_t, int16_t>> adma_[2];   // queued stereo input samples
    size_t admaPos_[2] = {0, 0};
    std::vector<uint16_t> regs_;
    std::vector<uint8_t> ram_;
    uint16_t statx_[2] = {};
    uint64_t samples_ = 0;

    uint16_t reg(int core, uint32_t off) const { return regs_[(core * 0x400 + off) / 2]; }
    uint32_t reg32(int core, uint32_t hiOff) const { return (static_cast<uint32_t>(reg(core, hiOff)) << 16) | reg(core, hiOff + 2); }
    uint32_t reg32le(int core, uint32_t loOff) const { return reg(core, loOff) | (static_cast<uint32_t>(reg(core, loOff + 2)) << 16); }   // voice bit sets: low half first
    void keyOn(int core, uint32_t mask);
    void keyOff(int core, uint32_t mask);
    void decodeBlock(int core, int v);
    int32_t voiceSample(int core, int v);
    void stepEnvelope(int core, int v);
    int32_t volume(uint16_t r, Sweep& s) const;
    void setVolume(uint16_t old, uint16_t now, Sweep& s);
    void runSilentVoices();
    int32_t stepNoise(int core);
    void effects(int core, int32_t l, int32_t r, int32_t& outL, int32_t& outR);
    void checkIrq(int core, uint32_t addrWords);
    void checkIrqRange(uint32_t startWords, uint32_t words);
    void capture(uint32_t ringWords, int32_t v);
    void checkRingIrqs();
};

} // namespace ps2
