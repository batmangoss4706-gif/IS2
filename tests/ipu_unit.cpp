// IPU test: decodes the I-frame of a small MPEG-2 stream the way the PS2's MPEG
// library does (EE parses headers, IPU does FDEC/VDEC/IDEC per slice) and compares
// the picture with ffmpeg's decode of the same stream.
//   ipu_unit stream.m2v reference.rgb width height
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <vector>
#include "ps2core/ipu.h"

namespace {
struct Bits {
    const std::vector<uint8_t>& d; size_t pos;   // bit position
    uint32_t get(int n) { uint32_t v = 0; while (n--) { v = (v << 1) | ((d[pos >> 3] >> (7 - (pos & 7))) & 1); ++pos; } return v; }
};
const uint8_t kDefaultIntra[64] = {
    8, 16, 19, 22, 26, 27, 29, 34, 16, 16, 22, 24, 27, 29, 34, 37, 19, 22, 26, 27, 29, 34, 34, 38,
    22, 22, 26, 27, 29, 34, 37, 40, 22, 26, 27, 29, 32, 35, 40, 48, 26, 27, 29, 32, 35, 40, 48, 58,
    26, 27, 29, 34, 38, 46, 56, 69, 27, 29, 35, 38, 46, 56, 69, 83};
const uint8_t kZigzag[64] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
}

int main(int argc, char** argv) {
    if (argc < 5) { std::fprintf(stderr, "usage: ipu_unit stream.m2v ref.rgb w h\n"); return 2; }
    std::ifstream f(argv[1], std::ios::binary);
    std::vector<uint8_t> s((std::istreambuf_iterator<char>(f)), {});
    std::ifstream r(argv[2], std::ios::binary);
    std::vector<uint8_t> ref((std::istreambuf_iterator<char>(r)), {});
    const int W = std::atoi(argv[3]), H = std::atoi(argv[4]);
    s.resize(s.size() + 64, 0);
    s.insert(s.end(), {0, 0, 1, 0xB7});                      // keep a start code after the data
    s.resize((s.size() + 15) & ~size_t(15), 0xFF);

    uint8_t iq[64];
    for (int i = 0; i < 64; ++i) iq[i] = kDefaultIntra[kZigzag[i]];   // stream (zigzag) order
    int dcPrec = 0, qst = 0, ivf = 0, as = 0, fpfd = 1;
    std::vector<size_t> slices;
    for (size_t i = 0; i + 4 < s.size(); ++i) {
        if (s[i] || s[i + 1] || s[i + 2] != 1) continue;
        const uint8_t code = s[i + 3];
        Bits b{s, (i + 4) * 8};
        if (code == 0xB3) {                                   // sequence header
            b.get(12); b.get(12); b.get(4); b.get(4); b.get(18); b.get(1); b.get(10); b.get(1);
            if (b.get(1)) for (int k = 0; k < 64; ++k) iq[k] = static_cast<uint8_t>(b.get(8));
        } else if (code == 0xB5 && (s[i + 4] >> 4) == 8) {   // picture coding extension
            b.get(4); b.get(16);
            dcPrec = static_cast<int>(b.get(2)); b.get(2); b.get(1); fpfd = static_cast<int>(b.get(1)); b.get(1);
            qst = static_cast<int>(b.get(1)); ivf = static_cast<int>(b.get(1)); as = static_cast<int>(b.get(1));
        } else if (code >= 1 && code <= 0xAF) {
            slices.push_back(i);
        }
    }

        ps2::IPU ipu;
    auto waitIdle = [&]() { if (ipu.busy()) { std::printf("IPU still busy\n"); std::exit(1); } };
    auto feedFrom = [&](size_t byte) {                     // BCLR, then the stream from this byte
        const size_t q = byte & ~size_t(15);
        ipu.write(0x10002000, (0ull << 28) | ((byte - q) * 8));
        for (size_t k = q; k + 16 <= s.size(); k += 16) ipu.inputQword(&s[k]);
    };
    // SETIQ with the intra matrix (8 bytes per FIFO read, stream order)
    ipu.write(0x10002010, (static_cast<uint64_t>(dcPrec) << 16) | (static_cast<uint64_t>(as) << 20) |
                          (static_cast<uint64_t>(ivf) << 21) | (static_cast<uint64_t>(qst) << 22) | (1ull << 24));
    {
        std::vector<uint8_t> m(iq, iq + 64);
        ipu.write(0x10002000, 0);                          // BCLR
        for (int k = 0; k < 64; k += 16) ipu.inputQword(&m[k]);
        ipu.write(0x10002000, 5ull << 28);                 // SETIQ intra
        waitIdle();
    }

    std::vector<uint8_t> img(static_cast<size_t>(W) * H * 3, 0);
    const int mbw = W / 16;
    for (size_t sl : slices) {
        const int row = s[sl + 3] - 1;
        feedFrom(sl + 4);
        ipu.write(0x10002000, 4ull << 28);                 // FDEC: peek
        waitIdle();
        const uint32_t top = static_cast<uint32_t>(ipu.read(0x10002000));
        const uint32_t qsc = top >> 27;
        ipu.write(0x10002000, (3ull << 28) | (0ull << 26) | 6);   // VDEC MBAI, skip qsc + extra_bit_slice
        waitIdle();
        const int mba = static_cast<int>(ipu.read(0x10002000) & 0xFFFF);
        ipu.write(0x10002000, (1ull << 28) | (static_cast<uint64_t>(qsc) << 16) | (fpfd ? 0 : (1ull << 24)));   // IDEC, RGB32 (DTD: DCT type bits present)
        waitIdle();
        int col = mba - 1;
        uint32_t w[4];
        std::vector<uint32_t> px;
        while (ipu.outputQword(w)) px.insert(px.end(), w, w + 4);
        for (size_t m = 0; m + 256 <= px.size(); m += 256, ++col)
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < 16; ++x) {
                    const int X = (col % mbw) * 16 + x, Y = (row + col / mbw) * 16 + y;
                    if (X >= W || Y >= H) continue;
                    const uint32_t p = px[m + y * 16 + x];
                    uint8_t* d = &img[(static_cast<size_t>(Y) * W + X) * 3];
                    d[0] = p & 255; d[1] = (p >> 8) & 255; d[2] = (p >> 16) & 255;
                }
    }
    double se = 0;
    for (size_t i = 0; i < img.size() && i < ref.size(); ++i) { const double d = double(img[i]) - ref[i]; se += d * d; }
    const double mse = se / img.size();
    const double psnr = mse > 0 ? 10 * std::log10(255.0 * 255.0 / mse) : 99;
    std::printf("slices %zu, PSNR vs ffmpeg %.1f dB\n", slices.size(), psnr);
    if (argc > 5) {
        std::ofstream o(argv[5], std::ios::binary);
        o << "P6\n" << W << " " << H << "\n255\n";
        o.write(reinterpret_cast<const char*>(img.data()), img.size());
    }
    const bool ok = psnr > 30;
    std::printf("ipu test %s\n", ok ? "passed" : "FAILED");
    return ok ? 0 : 1;
}
