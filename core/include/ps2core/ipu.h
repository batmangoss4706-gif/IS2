// Image Processing Unit: the PS2's MPEG-2 decoder, used for the games' movies.
//
// The EE parses MPEG headers itself and uses the IPU commands for the heavy work:
// VDEC/FDEC read variable/fixed-length codes, BDEC decodes one macroblock's DCT
// blocks to raw 16-bit samples, IDEC decodes a whole intra slice straight to RGB,
// CSC converts raw 8-bit YCbCr macroblocks to RGB. Data arrives through the input
// FIFO (toIPU DMA) and leaves through the output FIFO (fromIPU DMA).
//
// A command runs as soon as it is written. If the bitstream runs dry the command
// stays busy and is restarted from its beginning when more data arrives, so no
// partial results are ever exposed.
#pragma once
#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <vector>

namespace ps2 {

class Snap;

class IPU {
public:
    void snapshot(Snap& s);
    IPU() { reset(); }
    void reset();

    uint64_t read(uint32_t addr);               // 0x10002000..0x10002030
    void write(uint32_t addr, uint64_t value);
    void inputQword(const uint8_t* qw);          // IN_FIFO write (0x10007010)
    bool outputQword(uint32_t* words);           // pops one quadword of output, if any
    size_t outputQwords() const { return out_.size() / 4; }
    void retry();                                // more input became available

    // Pulls one more quadword from the toIPU DMA channel; false if there is none.
    std::function<bool(uint8_t* qw)> pullInput;
    bool takeIrq() { bool i = irq_; irq_ = false; return i; }
    bool busy() const { return busy_; }
    size_t heldQwords() const { return held_.size(); }
    uint32_t command() const { return cmd_; }
    uint32_t bitPos() const { return bp_; }

    struct Stats { uint64_t commands[16] = {}; uint64_t macroblocks = 0, retries = 0; } stats;

private:
    struct NeedData {};
    using QW = std::array<uint8_t, 16>;
    std::deque<QW> held_;          // internal buffer + input FIFO
    uint32_t bp_ = 0;              // bit position within held_[0]
    uint64_t cur_ = 0;             // read cursor (bits from start of held_[0]) during a command
    std::deque<uint32_t> out_;     // output FIFO, in 32-bit words

    // registers
    uint32_t cmd_ = 0, data_ = 0, top_ = 0, ctrl_ = 0;
    bool busy_ = false, irq_ = false;
    uint8_t iq_[64], niq_[64];
    uint16_t vqclut_[16] = {};
    uint32_t thresh_[2] = {0, 0};
    int dcPred_[3] = {128, 128, 128};
    uint32_t cbp_ = 0;

    // bitstream access (throws NeedData)
    void ensure(uint32_t bits);
    uint32_t peek(uint32_t bits);
    int32_t speek(uint32_t bits);
    void skip(uint32_t bits) { cur_ += bits; }
    uint32_t get(uint32_t bits) { const uint32_t v = peek(bits); cur_ += bits; return v; }
    void commitCursor();
    void advanceNow(uint32_t bits);

    // command implementations: return normally when done, throw NeedData otherwise
    void cmdVdec();
    void cmdFdec();
    void cmdSetIq();
    void cmdSetVq();
    void cmdCsc(std::vector<uint32_t>& out);
    void cmdIdec(std::vector<uint32_t>& out);
    void cmdBdec(std::vector<uint32_t>& out);
    void findStartCode();
    void lookAhead();

    // decoding helpers
    struct Dec {
        int quantizerScale = 0;
        bool intraVlc = false, altScan = false, mpeg1 = false, qScaleType = false;
        int dcPrecision = 0;
        int codingType = 1;
    } dec_;
    int macroblockModes(bool framePredFrameDct);
    int mbaIncrement();
    int lumaDcDiff();
    int chromaDcDiff();
    void intraBlock(int16_t* block);
    void nonIntraBlock(int16_t* block);
    void intraDct(int cc, uint8_t* dest, int stride);
    void nonIntraDct(int16_t* dest, int stride);
    void decodeIntraMb(uint8_t* mb8, bool interlaced);
    static void idct(int16_t* block);
    void csc(const uint8_t* mb8, uint32_t* rgb32, bool sgn) const;
    static void dither(const uint32_t* rgb32, uint16_t* rgb16, bool dte);
};

} // namespace ps2
