// IPU (MPEG-2 decoder) - see ipu.h.
#include "ps2core/ipu.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include "mpeg_vlc.h"

namespace ps2 {

using namespace mpeg;

namespace {
const uint8_t kScanNorm[64] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
const uint8_t kScanAlt[64] = {
    0, 8, 16, 24, 1, 9, 2, 10, 17, 25, 32, 40, 48, 56, 57, 49,
    41, 33, 26, 18, 3, 11, 4, 12, 19, 27, 34, 42, 50, 58, 35, 43,
    51, 59, 20, 28, 5, 13, 6, 14, 21, 29, 36, 44, 52, 60, 37, 45,
    53, 61, 22, 30, 7, 15, 23, 31, 38, 46, 54, 62, 39, 47, 55, 63};

// Position of each raster coefficient in zigzag order: quantiser matrices are
// stored in zigzag order whatever scan the picture uses.
struct ZigInv { uint8_t v[64]; ZigInv() { for (int i = 0; i < 64; ++i) v[kScanNorm[i]] = static_cast<uint8_t>(i); } };
const ZigInv kZigInv;

enum : uint32_t { BCLR = 0, IDEC = 1, BDEC = 2, VDEC = 3, FDEC = 4, SETIQ = 5, SETVQ = 6, CSC = 7, PACK = 8, SETTH = 9 };

inline void saturate(int& v) { if (v > 2047) v = 2047; else if (v < -2048) v = -2048; }

struct IdctTable {
    double c[8][8];
    IdctTable() {
        for (int x = 0; x < 8; ++x)
            for (int u = 0; u < 8; ++u)
                c[x][u] = (u == 0 ? std::sqrt(0.125) : 0.5) * std::cos((2 * x + 1) * u * 3.14159265358979323846 / 16.0);
    }
};
const IdctTable kIdct;
}

void IPU::reset() {
    held_.clear();
    out_.clear();
    bp_ = 0; cur_ = 0;
    cmd_ = data_ = top_ = ctrl_ = 0;
    busy_ = irq_ = false;
    std::fill(std::begin(iq_), std::end(iq_), 16);
    std::fill(std::begin(niq_), std::end(niq_), 16);
    thresh_[0] = thresh_[1] = 0;
    dcPred_[0] = dcPred_[1] = dcPred_[2] = 128;
    cbp_ = 0;
}

// ---------------------------------------------------------------- registers

uint64_t IPU::read(uint32_t addr) {
    const size_t fp = std::min<size_t>(2, held_.size());
    const size_t ifc = std::min<size_t>(8, held_.size() - fp);
    switch (addr & 0xF0) {
    case 0x00: {                                                // IPU_CMD
        const uint32_t c = cmd_ >> 28;
        if (!busy_ && c != FDEC && c != VDEC) {
            cur_ = bp_;
            try { data_ = peek(32); } catch (NeedData&) {}
        }
        return data_ | (busy_ ? (1ull << 63) : 0);
    }
    case 0x10: {                                                // IPU_CTRL
        uint32_t v = (ctrl_ & ~0x80003FFFu) | static_cast<uint32_t>(ifc) |
                     (static_cast<uint32_t>(std::min<size_t>(8, out_.size() / 4)) << 4) | ((cbp_ & 0x3F) << 8);
        if (busy_) v |= 0x80000000u;
        return v;
    }
    case 0x20:                                                  // IPU_BP
        return (bp_ & 0x7F) | (static_cast<uint32_t>(ifc) << 8) | (static_cast<uint32_t>(fp) << 16);
    case 0x30:                                                  // IPU_TOP
        return top_ | (busy_ ? (1ull << 63) : 0);
    default:
        return 0;
    }
}

void IPU::write(uint32_t addr, uint64_t value) {
    const uint32_t v = static_cast<uint32_t>(value);
    switch (addr & 0xF0) {
    case 0x00: {                                                // IPU_CMD: start a command
        cmd_ = v;
        ctrl_ &= ~0xC000u;                                      // ECD, SCD
        const uint32_t c = v >> 28;
        ++stats.commands[c & 15];
        if (c == BCLR) {
            held_.clear();
            bp_ = v & 0x7F;
            busy_ = false; irq_ = true;
            return;
        }
        if (c == SETTH) {
            thresh_[0] = v & 0x1FF; thresh_[1] = (v >> 16) & 0x1FF;
            busy_ = false; irq_ = true;
            return;
        }
        if (c == IDEC || c == BDEC || c == VDEC || c == FDEC || c == SETIQ) advanceNow(v & 0x3F);
        busy_ = true;
        retry();
        return;
    }
    case 0x10:                                                  // IPU_CTRL
        if (v & 0x40000000u) {                                  // RST
            held_.clear(); out_.clear(); bp_ = 0;
            thresh_[0] = thresh_[1] = 0;
            cbp_ = 0; busy_ = false; data_ = top_ = 0;
            ctrl_ = 0;
            dcPred_[0] = dcPred_[1] = dcPred_[2] = 128;
            irq_ = true;
            return;
        }
        ctrl_ = (ctrl_ & ~0x07F30000u) | (v & 0x07F30000u);
        if (((ctrl_ >> 16) & 3) == 3) ctrl_ = (ctrl_ & ~0x30000u) | 0x10000u;
        return;
    default:
        return;
    }
}

void IPU::inputQword(const uint8_t* qw) {
    QW q; std::memcpy(q.data(), qw, 16);
    held_.push_back(q);
    retry();
}

bool IPU::outputQword(uint32_t* words) {
    if (out_.size() < 4) return false;
    for (int i = 0; i < 4; ++i) { words[i] = out_.front(); out_.pop_front(); }
    return true;
}

// ---------------------------------------------------------------- bitstream

void IPU::ensure(uint32_t bits) {
    while (static_cast<uint64_t>(held_.size()) * 128 < cur_ + bits) {
        QW q;
        if (!pullInput || !pullInput(q.data())) throw NeedData{};
        held_.push_back(q);
    }
}

uint32_t IPU::peek(uint32_t bits) {
    ensure(bits);
    const uint64_t start = cur_ >> 3;
    uint64_t acc = 0;
    for (int i = 0; i < 5; ++i) {
        const uint64_t b = start + i;
        const size_t qi = static_cast<size_t>(b >> 4);
        acc = (acc << 8) | (qi < held_.size() ? held_[qi][b & 15] : 0);
    }
    const uint32_t shift = 40 - static_cast<uint32_t>(cur_ & 7) - bits;
    return static_cast<uint32_t>((acc >> shift) & ((bits == 32) ? 0xFFFFFFFFull : ((1ull << bits) - 1)));
}

int32_t IPU::speek(uint32_t bits) {
    const uint32_t v = peek(bits);
    return static_cast<int32_t>(v << (32 - bits)) >> (32 - bits);
}

void IPU::commitCursor() {
    const uint64_t whole = std::min<uint64_t>(cur_ / 128, held_.size());
    for (uint64_t i = 0; i < whole; ++i) held_.pop_front();
    bp_ = static_cast<uint32_t>(cur_ - whole * 128);
}

void IPU::advanceNow(uint32_t bits) {
    bp_ += bits;
    while (bp_ >= 128 && !held_.empty()) { held_.pop_front(); bp_ -= 128; }
}

// ---------------------------------------------------------------- command driver

void IPU::retry() {
    if (!busy_) return;
    cur_ = bp_;
    int savedDc[3]; std::memcpy(savedDc, dcPred_, sizeof savedDc);
    std::vector<uint32_t> produced;
    const uint32_t c = cmd_ >> 28;
    try {
        switch (c) {
        case IDEC: cmdIdec(produced); break;
        case BDEC: cmdBdec(produced); break;
        case VDEC: cmdVdec(); break;
        case FDEC: cmdFdec(); break;
        case SETIQ: cmdSetIq(); break;
        case SETVQ: cmdSetVq(); break;
        case CSC: cmdCsc(produced); break;
        case PACK: {                                            // RGB32 -> RGB16 (indexed output not supported)
            const uint32_t mbc = cmd_ & 0x7FF;
            for (uint32_t m = 0; m < mbc; ++m)
                for (int i = 0; i < 128; ++i) {
                    uint32_t px[2];
                    for (int k = 0; k < 2; ++k) {
                        const uint32_t p = static_cast<uint32_t>(get(8)) | (get(8) << 8) | (get(8) << 16) | (get(8) << 24);
                        px[k] = ((p >> 3) & 31) | (((p >> 11) & 31) << 5) | (((p >> 19) & 31) << 10) | ((p >> 31) << 15);
                    }
                    produced.push_back(px[0] | (px[1] << 16));
                }
            break; }
        default: break;
        }
    } catch (NeedData&) {
        std::memcpy(dcPred_, savedDc, sizeof savedDc);
        ++stats.retries;
        return;
    }
    commitCursor();
    for (uint32_t w : produced) out_.push_back(w);
    busy_ = false;
    irq_ = true;
}

// ---------------------------------------------------------------- simple commands

void IPU::cmdFdec() {
    data_ = peek(32);
    top_ = data_;
}

void IPU::cmdVdec() {
    switch ((cmd_ >> 26) & 3) {
    case 0:
        dec_.mpeg1 = (ctrl_ >> 23) & 1;
        data_ = static_cast<uint32_t>(mbaIncrement());
        break;
    case 1: {
        const uint32_t pct = (ctrl_ >> 24) & 7;
        dec_.codingType = pct ? static_cast<int>(pct) : 1;
        data_ = static_cast<uint32_t>(macroblockModes(true));
        break; }
    case 2: {                                                   // motion code
        const uint32_t code = peek(16);
        if (code & 0x8000) { skip(1); data_ = 0x00010000; break; }
        const MVtab* tab = ((code & 0xF000) || (code & 0xFC00) == 0x0C00) ? &MV_4[peek(4)] : &MV_10[peek(10)];
        const int delta = tab->delta + 1;
        skip(tab->len);
        const int sign = speek(1);
        skip(1);
        data_ = static_cast<uint32_t>(((delta ^ sign) - sign) | (tab->len << 16));
        break; }
    default: {                                                  // dual-prime vector
        const DMVtab* tab = &DMV_2[peek(2)];
        skip(tab->len);
        data_ = static_cast<uint32_t>(tab->dmv | (tab->len << 16));
        break; }
    }
    if (data_ == 0) ctrl_ |= 0x4000u; // ECD
    // The upper half of a VDEC result is what the game sees as the code's length. Games'
    // MPEG players only need it non-zero (zero makes them skip pictures), and PCSX2,
    // which plays them, reports 1 for every table: macroblock types here had 0.
    data_ = (data_ & 0xFFFFu) | 0x10000u;
    try { top_ = peek(32); } catch (NeedData&) { top_ = 0; }
}

void IPU::cmdSetIq() {
    uint8_t* m = ((cmd_ >> 27) & 1) ? niq_ : iq_;
    uint8_t tmp[64];
    for (int i = 0; i < 64; ++i) tmp[i] = static_cast<uint8_t>(get(8));
    std::memcpy(m, tmp, 64);
}

void IPU::cmdSetVq() {
    uint8_t tmp[32];
    for (int i = 0; i < 32; ++i) tmp[i] = static_cast<uint8_t>(get(8));
    std::memcpy(vqclut_, tmp, 32);
}

void IPU::cmdCsc(std::vector<uint32_t>& out) {
    const uint32_t mbc = cmd_ & 0x7FF;
    const bool ofm = (cmd_ >> 27) & 1, dte = (cmd_ >> 26) & 1;
    uint8_t mb8[384];
    uint32_t rgb32[256];
    uint16_t rgb16[256];
    for (uint32_t m = 0; m < mbc; ++m) {
        for (int i = 0; i < 384; ++i) mb8[i] = static_cast<uint8_t>(get(8));
        csc(mb8, rgb32, false);
        if (ofm) {
            dither(rgb32, rgb16, dte);
            for (int i = 0; i < 256; i += 2) out.push_back(rgb16[i] | (static_cast<uint32_t>(rgb16[i + 1]) << 16));
        } else {
            out.insert(out.end(), rgb32, rgb32 + 256);
        }
    }
}

// ---------------------------------------------------------------- VLC helpers

int IPU::mbaIncrement() {
    const uint32_t code = peek(16);
    const MBAtab* mba;
    if (code >= 4096) mba = &MBA.mba5[peek(5) - 2];
    else if (code >= 768) mba = &MBA.mba11[peek(11) - 24];
    else switch (peek(11)) {
        case 8: skip(11); return 0xB0023;                       // macroblock_escape
        case 15: if (dec_.mpeg1) { skip(11); return 0xB0022; } return 0;
        default: return 0;
    }
    skip(mba->len);
    return (mba->mba + 1) | (mba->len << 16);
}

int IPU::macroblockModes(bool framePredFrameDct) {
    int modes;
    const MBtab* tab;
    switch (dec_.codingType) {
    case 1:                                                     // I
        modes = static_cast<int>(peek(2));
        if (!modes) return 0;
        tab = &MB_I[modes >> 1];
        skip(tab->len);
        modes = tab->modes;
        if (!framePredFrameDct) modes |= static_cast<int>(get(1)) * DCT_TYPE_INTERLACED;
        return modes;
    case 2:                                                     // P
        modes = static_cast<int>(peek(6));
        if (!modes) return 0;
        tab = &MB_P[modes >> 1];
        skip(tab->len);
        modes = tab->modes;
        if (framePredFrameDct) {
            if (modes & MACROBLOCK_MOTION_FORWARD) modes |= MC_FRAME;
            return modes;
        }
        if (modes & MACROBLOCK_MOTION_FORWARD) modes |= static_cast<int>(get(2)) * MOTION_TYPE_BASE;
        if (modes & (MACROBLOCK_INTRA | MACROBLOCK_PATTERN)) modes |= static_cast<int>(get(1)) * DCT_TYPE_INTERLACED;
        return modes;
    case 3: {                                                   // B
        modes = static_cast<int>(peek(6));
        if (!modes) return 0;
        tab = &MB_B[modes];
        skip(tab->len);
        modes = tab->modes;
        if (framePredFrameDct) return (modes | MC_FRAME) | (tab->len << 16);
        if (!(modes & MACROBLOCK_INTRA)) modes |= static_cast<int>(get(2)) * MOTION_TYPE_BASE;
        if (modes & (MACROBLOCK_INTRA | MACROBLOCK_PATTERN)) modes |= static_cast<int>(get(1)) * DCT_TYPE_INTERLACED;
        return modes | (tab->len << 16); }
    case 4:                                                     // D
        if (!get(1)) return 0;
        return MACROBLOCK_INTRA | (1 << 16);
    default:
        return 0;
    }
}

int IPU::lumaDcDiff() {
    uint32_t code = peek(5);
    int size;
    if (code < 31) { size = DCtable.lum0[code].size; skip(DCtable.lum0[code].len); }
    else { code = peek(9) - 0x1F0; size = DCtable.lum1[code].size; skip(DCtable.lum1[code].len); }
    if (!size) return 0;
    int diff = static_cast<int>(get(size));
    if (!(diff & (1 << (size - 1)))) diff -= (1 << size) - 1;
    return diff;
}

int IPU::chromaDcDiff() {
    uint32_t code = peek(5);
    int size;
    if (code < 31) { size = DCtable.chrom0[code].size; skip(DCtable.chrom0[code].len); }
    else { code = peek(10) - 0x3E0; size = DCtable.chrom1[code].size; skip(DCtable.chrom1[code].len); }
    if (!size) return 0;
    int diff = static_cast<int>(get(size));
    if (!(diff & (1 << (size - 1)))) diff -= (1 << size) - 1;
    return diff;
}

// ---------------------------------------------------------------- DCT blocks

void IPU::intraBlock(int16_t* block) {
    const uint8_t* scan = dec_.altScan ? kScanAlt : kScanNorm;
    const bool vlcA = dec_.intraVlc && !dec_.mpeg1;
    const int qs = dec_.quantizerScale;
    for (int i = 1;; ++i) {
        const uint32_t code = peek(16);
        const DCTtab* tab;
        if (code >= 16384 && !vlcA) tab = &DCT.next[(code >> 12) - 4];
        else if (code >= 1024) tab = vlcA ? &DCT.tab0a[(code >> 8) - 4] : &DCT.tab0[(code >> 8) - 4];
        else if (code >= 512) tab = vlcA ? &DCT.tab1a[(code >> 6) - 8] : &DCT.tab1[(code >> 6) - 8];
        else if (code >= 256) tab = &DCT.tab2[(code >> 4) - 16];
        else if (code >= 128) tab = &DCT.tab3[(code >> 3) - 16];
        else if (code >= 64) tab = &DCT.tab4[(code >> 2) - 16];
        else if (code >= 32) tab = &DCT.tab5[(code >> 1) - 16];
        else if (code >= 16) tab = &DCT.tab6[code - 16];
        else return;                                            // invalid code: end the block
        skip(tab->len);
        if (tab->run == 64) return;                             // end of block
        i += (tab->run == 65) ? static_cast<int>(get(6)) : tab->run;
        if (i >= 64) return;
        int val;
        if (tab->run == 65) {                                   // escape
            if (!dec_.mpeg1) { val = (speek(12) * qs * iq_[kZigInv.v[scan[i]]]) >> 4; skip(12); }
            else {
                val = speek(8); skip(8);
                if (!(val & 0x7F)) val = static_cast<int>(get(8)) + 2 * val;
                val = (val * qs * iq_[kZigInv.v[scan[i]]]) >> 4;
                val = (val + ~(val >> 31)) | 1;
            }
        } else {
            val = (tab->level * qs * iq_[kZigInv.v[scan[i]]]) >> 4;
            if (dec_.mpeg1) val = (val - 1) | 1;
            const int s = speek(1);
            val = (val ^ s) - s;
            skip(1);
        }
        saturate(val);
        block[scan[i]] = static_cast<int16_t>(val);
    }
}

void IPU::nonIntraBlock(int16_t* block) {
    const uint8_t* scan = dec_.altScan ? kScanAlt : kScanNorm;
    const int qs = dec_.quantizerScale;
    for (int i = 0;; ++i) {
        const uint32_t code = peek(16);
        const DCTtab* tab;
        if (code >= 16384) tab = i == 0 ? &DCT.first[(code >> 12) - 4] : &DCT.next[(code >> 12) - 4];
        else if (code >= 1024) tab = &DCT.tab0[(code >> 8) - 4];
        else if (code >= 512) tab = &DCT.tab1[(code >> 6) - 8];
        else if (code >= 256) tab = &DCT.tab2[(code >> 4) - 16];
        else if (code >= 128) tab = &DCT.tab3[(code >> 3) - 16];
        else if (code >= 64) tab = &DCT.tab4[(code >> 2) - 16];
        else if (code >= 32) tab = &DCT.tab5[(code >> 1) - 16];
        else if (code >= 16) tab = &DCT.tab6[code - 16];
        else return;
        skip(tab->len);
        if (tab->run == 64) return;
        i += (tab->run == 65) ? static_cast<int>(get(6)) : tab->run;
        if (i >= 64) return;
        int val;
        if (tab->run == 65) {
            if (!dec_.mpeg1) {
                val = ((2 * (speek(12) + speek(1)) + 1) * qs * niq_[kZigInv.v[scan[i]]]) >> 5;
                skip(12);
            } else {
                val = speek(8); skip(8);
                if (!(val & 0x7F)) val = static_cast<int>(get(8)) + 2 * val;
                val = ((2 * (val + (val >> 31)) + 1) * qs * niq_[kZigInv.v[scan[i]]]) / 32;
                val = (val + ~(val >> 31)) | 1;
            }
        } else {
            const int s = speek(1);
            val = ((2 * tab->level + 1) * qs * niq_[kZigInv.v[scan[i]]]) >> 5;
            val = (val ^ s) - s;
            skip(1);
        }
        saturate(val);
        block[scan[i]] = static_cast<int16_t>(val);
    }
}

void IPU::idct(int16_t* block) {
    double tmp[64];
    for (int y = 0; y < 8; ++y)                                 // rows
        for (int x = 0; x < 8; ++x) {
            double s = 0;
            for (int u = 0; u < 8; ++u) s += kIdct.c[x][u] * block[y * 8 + u];
            tmp[y * 8 + x] = s;
        }
    for (int x = 0; x < 8; ++x)                                 // columns
        for (int y = 0; y < 8; ++y) {
            double s = 0;
            for (int v = 0; v < 8; ++v) s += kIdct.c[y][v] * tmp[v * 8 + x];
            int r = static_cast<int>(std::lround(s));
            if (r > 2047) r = 2047; else if (r < -2048) r = -2048;
            block[y * 8 + x] = static_cast<int16_t>(r);
        }
}

void IPU::intraDct(int cc, uint8_t* dest, int stride) {
    int16_t block[64] = {};
    dcPred_[cc] += cc == 0 ? lumaDcDiff() : chromaDcDiff();
    block[0] = static_cast<int16_t>(dcPred_[cc] << (3 - dec_.dcPrecision));
    intraBlock(block);
    idct(block);
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x) {
            const int v = block[y * 8 + x];
            dest[y * stride + x] = static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v);
        }
}

void IPU::nonIntraDct(int16_t* dest, int stride) {
    int16_t block[64] = {};
    nonIntraBlock(block);
    idct(block);
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x) dest[y * stride + x] = block[y * 8 + x];
}

// Decodes the six blocks of an intra macroblock into Y[16][16], Cb[8][8], Cr[8][8].
void IPU::decodeIntraMb(uint8_t* mb8, bool interlaced) {
    const int off = interlaced ? 16 : 16 * 8, stride = interlaced ? 32 : 16;
    intraDct(0, mb8, stride);
    intraDct(0, mb8 + 8, stride);
    intraDct(0, mb8 + off, stride);
    intraDct(0, mb8 + off + 8, stride);
    intraDct(1, mb8 + 256, 8);
    intraDct(2, mb8 + 320, 8);
}

void IPU::findStartCode() {
    // After a macroblock: if the next byte is zero, align and look for a start code.
    if (peek(8) != 0) return;
    cur_ = (cur_ + 7) & ~7ull;
    for (;;) {
        const uint32_t v = peek(24);
        if (v) { ctrl_ |= (v == 1) ? 0x8000u : 0x4000u; return; }   // SCD / ECD
        skip(8);
    }
}

void IPU::cmdBdec(std::vector<uint32_t>& out) {
    dec_.mpeg1 = (ctrl_ >> 23) & 1;
    dec_.qScaleType = (ctrl_ >> 22) & 1;
    dec_.intraVlc = (ctrl_ >> 21) & 1;
    dec_.altScan = (ctrl_ >> 20) & 1;
    dec_.dcPrecision = (ctrl_ >> 16) & 3;
    const uint32_t qsc = (cmd_ >> 16) & 31;
    dec_.quantizerScale = dec_.qScaleType ? kNonLinearQuantizerScale[qsc] : static_cast<int>(qsc << 1);
    const bool interlaced = (cmd_ >> 25) & 1, dcr = (cmd_ >> 26) & 1, intra = (cmd_ >> 27) & 1;
    if (dcr) dcPred_[0] = dcPred_[1] = dcPred_[2] = 128 << dec_.dcPrecision;
    top_ = 0;

    int16_t mb16[384] = {};
    uint32_t cbp;
    if (intra) {
        uint8_t mb8[384] = {};
        decodeIntraMb(mb8, interlaced);
        for (int i = 0; i < 384; ++i) mb16[i] = mb8[i];
        cbp = 0x3F;
    } else {
        const uint32_t code = peek(16);
        const CBPtab* tab = code >= 0x2000 ? &CBP_7[peek(7) - 16] : &CBP_9[peek(9)];
        skip(tab->len);
        cbp = tab->cbp;
        const int off = interlaced ? 16 : 16 * 8, stride = interlaced ? 32 : 16;
        if (cbp & 0x20) nonIntraDct(mb16, stride);
        if (cbp & 0x10) nonIntraDct(mb16 + 8, stride);
        if (cbp & 0x08) nonIntraDct(mb16 + off, stride);
        if (cbp & 0x04) nonIntraDct(mb16 + off + 8, stride);
        if (cbp & 0x02) nonIntraDct(mb16 + 256, 8);
        if (cbp & 0x01) nonIntraDct(mb16 + 320, 8);
    }
    lookAhead();
    cbp_ = cbp;
    for (int i = 0; i < 384; i += 2)
        out.push_back(static_cast<uint16_t>(mb16[i]) | (static_cast<uint32_t>(static_cast<uint16_t>(mb16[i + 1])) << 16));
    ++stats.macroblocks;
}

void IPU::cmdIdec(std::vector<uint32_t>& out) {
    ctrl_ = (ctrl_ & ~0x07000000u) | (1u << 24);                // PCT = I
    dec_.codingType = 1;
    dec_.mpeg1 = (ctrl_ >> 23) & 1;
    dec_.qScaleType = (ctrl_ >> 22) & 1;
    dec_.intraVlc = (ctrl_ >> 21) & 1;
    dec_.altScan = (ctrl_ >> 20) & 1;
    dec_.dcPrecision = (ctrl_ >> 16) & 3;
    const uint32_t qsc = (cmd_ >> 16) & 31;                     // quantiser_scale_code, as in BDEC
    dec_.quantizerScale = dec_.qScaleType ? kNonLinearQuantizerScale[qsc] : static_cast<int>(qsc << 1);
    const bool dtd = (cmd_ >> 24) & 1, sgn = (cmd_ >> 25) & 1, dte = (cmd_ >> 26) & 1, ofm = (cmd_ >> 27) & 1;
    dcPred_[0] = dcPred_[1] = dcPred_[2] = 128 << dec_.dcPrecision;
    top_ = 0;

    uint8_t mb8[384];
    uint32_t rgb32[256];
    uint16_t rgb16[256];
    for (int mbs = 0; mbs < 100000; ++mbs) {
        const int modes = macroblockModes(!dtd);
        if (modes & MACROBLOCK_QUANT) {
            const uint32_t q = get(5);
            dec_.quantizerScale = dec_.qScaleType ? kNonLinearQuantizerScale[q] : static_cast<int>(q << 1);
        }
        std::memset(mb8, 0, sizeof mb8);
        decodeIntraMb(mb8, (modes & DCT_TYPE_INTERLACED) != 0);
        csc(mb8, rgb32, sgn);
        if (ofm) {
            dither(rgb32, rgb16, dte);
            for (int i = 0; i < 256; i += 2) out.push_back(rgb16[i] | (static_cast<uint32_t>(rgb16[i + 1]) << 16));
        } else {
            out.insert(out.end(), rgb32, rgb32 + 256);
        }
        ++stats.macroblocks;

        // Next macroblock address increment; a zero code ends the slice.
        int increment = 0;
        bool end = false;
        for (;;) {
            const uint32_t code = peek(16);
            const MBAtab* mba;
            if (code >= 0x1000) mba = &MBA.mba5[peek(5) - 2];
            else if (code >= 0x0300) mba = &MBA.mba11[peek(11) - 24];
            else {
                const uint32_t c11 = peek(11);
                if (c11 == 8) { increment += 33; skip(11); continue; }
                if (c11 == 15) { skip(11); continue; }
                end = true;
                break;
            }
            skip(mba->len);
            increment += mba->mba;
            break;
        }
        if (end) break;
        if (increment) dcPred_[0] = dcPred_[1] = dcPred_[2] = 128 << dec_.dcPrecision;
    }
    cbp_ = 0x3F;
    lookAhead();
}

// After a decode: start-code detection and TOP. These only look at what is already in
// the FIFO; real hardware finishes the command without waiting for more data, and games
// often send the next chunk only once the command is done.
void IPU::lookAhead() {
    try {
        findStartCode();
        top_ = peek(32);
    } catch (NeedData&) {
        const uint64_t start = cur_ >> 3;                   // TOP from what's there, zero padded
        uint64_t acc = 0;
        for (int i = 0; i < 5; ++i) {
            const uint64_t b = start + i;
            const size_t qi = static_cast<size_t>(b >> 4);
            acc = (acc << 8) | (qi < held_.size() ? held_[qi][b & 15] : 0);
        }
        top_ = static_cast<uint32_t>(acc >> (8 - (cur_ & 7)));
    }
}

// ---------------------------------------------------------------- colour conversion

void IPU::csc(const uint8_t* mb8, uint32_t* rgb32, bool sgn) const {
    const uint8_t* Y = mb8;
    const uint8_t* Cb = mb8 + 256;
    const uint8_t* Cr = mb8 + 320;
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) {
            const int cb = Cb[(y >> 1) * 8 + (x >> 1)] - 128, cr = Cr[(y >> 1) * 8 + (x >> 1)] - 128;
            const int lum = (0x95 * std::max(0, Y[y * 16 + x] - 16)) >> 6;
            const int rcr = (0xCC * cr) >> 6, gcr = (-0x68 * cr) >> 6, gcb = (-0x32 * cb) >> 6, bcb = (0x102 * cb) >> 6;
            const int r = std::clamp((lum + rcr + 1) >> 1, 0, 255);
            const int g = std::clamp((lum + gcr + gcb + 1) >> 1, 0, 255);
            const int b = std::clamp((lum + bcb + 1) >> 1, 0, 255);
            uint32_t a = 0x80;
            const uint32_t t0 = thresh_[0], t1 = thresh_[1];
            if (t0 > 0 && static_cast<uint32_t>(r) < t0 && static_cast<uint32_t>(g) < t0 && static_cast<uint32_t>(b) < t0) {
                rgb32[y * 16 + x] = sgn ? 0x808080 : 0;
                continue;
            }
            if (t1 > 0 && static_cast<uint32_t>(r) < t1 && static_cast<uint32_t>(g) < t1 && static_cast<uint32_t>(b) < t1) a = 0x40;
            uint32_t px = static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8) | (static_cast<uint32_t>(b) << 16) | (a << 24);
            if (sgn) px ^= 0x808080;
            rgb32[y * 16 + x] = px;
        }
}

void IPU::dither(const uint32_t* rgb32, uint16_t* rgb16, bool dte) {
    static const int kDither[4][4] = {{-4, 0, -3, 1}, {2, -2, 3, -1}, {-3, 1, -4, 0}, {3, -1, 2, -2}};
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) {
            const uint32_t p = rgb32[y * 16 + x];
            const int d = dte ? kDither[y & 3][x & 3] : 0;
            const int r = std::clamp(static_cast<int>(p & 255) + d, 0, 255);
            const int g = std::clamp(static_cast<int>((p >> 8) & 255) + d, 0, 255);
            const int b = std::clamp(static_cast<int>((p >> 16) & 255) + d, 0, 255);
            rgb16[y * 16 + x] = static_cast<uint16_t>((r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10) | (((p >> 24) == 0x40) ? 0x8000 : 0));
        }
}

} // namespace ps2
