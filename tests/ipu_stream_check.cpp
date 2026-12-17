// IPU bitstream check: runs a whole MPEG-2 video stream through the IPU the way a
// PS2 MPEG player does (EE parses headers and fixed fields, IPU does VDEC for the
// variable-length fields and BDEC for the blocks), and checks after every slice that
// the IPU ended exactly where the next start code is. The first slice that doesn't
// is where the IPU misreads the stream.
//   ipu_stream_check stream.m2v [max_pictures]
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <vector>
#include "ps2core/ipu.h"

namespace {
enum { MB_INTRA = 1, MB_PATTERN = 2, MB_BACK = 4, MB_FWD = 8, MB_QUANT = 16 };

struct Checker {
    std::vector<uint8_t> s;
    ps2::IPU ipu;
    size_t base = 0, pulled = 0;           // input: qwords from byte `base` on
    uint32_t pend = 0;                     // bits to skip with the next command's FB field
    uint64_t cmds = 0;

    Checker() {
        ipu.pullInput = [this](uint8_t* q) {
            const size_t at = base + pulled * 16;
            if (at + 16 > s.size()) return false;
            std::memcpy(q, &s[at], 16);
            ++pulled;
            return true;
        };
    }
    uint32_t run(uint64_t cmd) {
        ++cmds;
        ipu.write(0x10002000, cmd);
        if (ipu.busy()) { std::printf("IPU stuck (needs data) on cmd %08llx\n", (unsigned long long)cmd); std::exit(2); }
        return static_cast<uint32_t>(ipu.read(0x10002000));
    }
    void start(size_t byte) {              // BCLR at this byte
        base = byte & ~size_t(15); pulled = 0; pend = 0;
        run(static_cast<uint64_t>((byte - base) * 8));
    }
    uint32_t fb() { const uint32_t f = pend; pend = 0; return f; }
    uint32_t peek32() { return run((4ull << 28) | fb()); }               // FDEC
    uint32_t bits(int n) { const uint32_t v = peek32() >> (32 - n); pend = static_cast<uint32_t>(n); return v; }
    uint32_t vdec(int tbl) { return run((3ull << 28) | (static_cast<uint64_t>(tbl) << 26) | fb()); }
    void bdec(bool intra, bool dcr, bool dt, uint32_t qsc) {
        run((2ull << 28) | (uint64_t(intra) << 27) | (uint64_t(dcr) << 26) | (uint64_t(dt) << 25) | (uint64_t(qsc) << 16) | fb());
        uint32_t w[4];
        while (ipu.outputQword(w)) {}
    }
    // Absolute bit position of the IPU's cursor (plus bits still pending).
    uint64_t pos() { return (base + (pulled - ipu.heldQwords()) * 16) * 8 + ipu.bitPos() + pend; }
};

struct Bits {
    const std::vector<uint8_t>& d; size_t pos;
    uint32_t get(int n) { uint32_t v = 0; while (n--) { v = (v << 1) | ((d[pos >> 3] >> (7 - (pos & 7))) & 1); ++pos; } return v; }
};
}

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: ipu_stream_check stream.m2v [max_pictures]\n"); return 2; }
    Checker c;
    {
        std::ifstream f(argv[1], std::ios::binary);
        c.s.assign((std::istreambuf_iterator<char>(f)), {});
    }
    const long maxPics = argc > 2 ? std::atol(argv[2]) : -1;
    std::vector<uint8_t>& s = c.s;
    s.resize(s.size() + 64, 0);
    s.insert(s.end(), {0, 0, 1, 0xB7});
    s.resize((s.size() + 15) & ~size_t(15), 0xFF);

    // Start codes in order.
    std::vector<size_t> sc;
    for (size_t i = 0; i + 4 < s.size(); ++i) if (!s[i] && !s[i + 1] && s[i + 2] == 1) sc.push_back(i);

    int pct = 1, dcPrec = 0, picStruct = 3, fpfd = 1, qst = 0, ivf = 0, as = 0, cmv = 0;
    int fcode[2][2] = {{15, 15}, {15, 15}};
    long pic = -1, badSlices = 0, slicesChecked = 0;
    const char* typeName = "?IPB";
    for (size_t k = 0; k < sc.size(); ++k) {
        const size_t at = sc[k];
        const uint8_t code = s[at + 3];
        Bits b{s, (at + 4) * 8};
        if (code == 0x00) {                                        // picture header
            if (maxPics >= 0 && pic + 1 >= maxPics) break;
            ++pic;
            b.get(10); pct = static_cast<int>(b.get(3));
        } else if (code == 0xB5 && (s[at + 4] >> 4) == 8) {        // picture coding extension
            b.get(4);
            fcode[0][0] = b.get(4); fcode[0][1] = b.get(4); fcode[1][0] = b.get(4); fcode[1][1] = b.get(4);
            dcPrec = static_cast<int>(b.get(2)); picStruct = static_cast<int>(b.get(2)); b.get(1);
            fpfd = static_cast<int>(b.get(1)); cmv = static_cast<int>(b.get(1));
            qst = static_cast<int>(b.get(1)); ivf = static_cast<int>(b.get(1)); as = static_cast<int>(b.get(1));
            c.ipu.write(0x10002010, (uint64_t(dcPrec) << 16) | (uint64_t(as) << 20) | (uint64_t(ivf) << 21) |
                                    (uint64_t(qst) << 22) | (uint64_t(pct) << 24));
        } else if (code >= 1 && code <= 0xAF && pic >= 0) {        // slice
            const size_t next = k + 1 < sc.size() ? sc[k + 1] : s.size();
            c.start(at + 4);
            uint32_t qsc = c.bits(5);
            if (c.bits(1)) { std::printf("extra_bit_slice set\n"); }
            bool prevIntra = false;
            int mbIndex = 0, lastModes = 0, lastMotion = 0;
            bool first = true, bad = false;
            for (;;) {
                // macroblock_address_increment (escapes add 33)
                int inc = 0;
                for (;;) {
                    const uint32_t v = c.vdec(0) & 0xFFFF;
                    if (v == 0) { bad = true; break; }
                    if (v == 0x23) { inc += 33; continue; }
                    inc += static_cast<int>(v);
                    break;
                }
                if (bad) { std::printf("pic %ld (%c) slice row %d mb %d: bad macroblock_address_increment\n", pic, typeName[pct & 3], code, mbIndex); break; }
                if (!first && inc > 1) prevIntra = false;           // skipped macroblocks reset the DC predictors
                first = false;
                const int modes = static_cast<int>(c.vdec(1) & 0xFFFF);
                if (!(modes & (MB_INTRA | MB_PATTERN | MB_FWD | MB_BACK | MB_QUANT))) { std::printf("pic %ld slice row %d mb %d: bad macroblock_type\n", pic, code, mbIndex); bad = true; break; }
                int motionType = 2, dct = 0;
                if (picStruct == 3 && !fpfd) {
                    if (modes & (MB_FWD | MB_BACK)) motionType = static_cast<int>(c.bits(2));
                    if (modes & (MB_INTRA | MB_PATTERN)) dct = static_cast<int>(c.bits(1));
                }
                if (modes & MB_QUANT) qsc = c.bits(5);
                auto vector = [&](int sdir, bool dual) {
                    for (int t = 0; t < 2; ++t) {
                        const int mc = static_cast<int16_t>(c.vdec(2) & 0xFFFF);
                        if (fcode[sdir][t] != 1 && mc != 0) c.bits(fcode[sdir][t] - 1);
                        if (dual) c.vdec(3);
                    }
                };
                for (int sdir = 0; sdir < 2; ++sdir) {
                    if (!(modes & (sdir == 0 ? MB_FWD : MB_BACK))) continue;
                    if (motionType == 1) { for (int r = 0; r < 2; ++r) { c.bits(1); vector(sdir, false); } }
                    else vector(sdir, motionType == 3);
                }
                if ((modes & MB_INTRA) && cmv) { vector(0, false); c.bits(1); }
                if (modes & MB_INTRA) { c.bdec(true, !prevIntra, dct != 0, qsc); prevIntra = true; }
                else { if (modes & MB_PATTERN) c.bdec(false, false, dct != 0, qsc); prevIntra = false; }
                lastModes = modes; lastMotion = motionType;
                ++mbIndex;
                if ((c.peek32() >> 9) == 0) break;                  // 23 zero bits: end of slice
            }
            ++slicesChecked;
            // The cursor must be in the zero padding before the next start code.
            const uint64_t p = c.pos();
            const size_t byte = static_cast<size_t>((p + 7) / 8);
            bool zeros = byte <= next;
            for (size_t i = static_cast<size_t>(p / 8); zeros && i < next; ++i) if (s[i] && i != p / 8) zeros = false;
            if (bad || !zeros) {
                if (badSlices < 12)
                    std::printf("MISMATCH pic %ld (%c) slice row %d: %d macroblocks, ended at bit %llu, next start code at byte %zu (off by %lld bits) last modes %02x motion %d\n",
                                pic, typeName[pct & 3], code, mbIndex, (unsigned long long)p, next,
                                static_cast<long long>(p) - static_cast<long long>(next) * 8, lastModes, lastMotion);
                ++badSlices;
            }
        }
    }
    std::printf("pictures %ld, slices %ld, bad slices %ld, IPU commands %llu\n", pic + 1, slicesChecked, badSlices, (unsigned long long)c.cmds);
    return badSlices ? 1 : 0;
}
