// Reads a disc image out of a compressed file and compares it with the plain one.
//   packed_unit plain.iso packed.(chd|cso|zso|zip|7z|gz)...
#include <chrono>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>
#include "ps2core/disc.h"
#include "ps2core/packed.h"

int main(int argc, char** argv) {
    if (argc < 3) { std::printf("packed_unit plain.iso packed...\n"); return 2; }
    int failed = 0;
    for (int a = 2; a < argc; ++a) {
        std::string path = argv[a], why, made;
        const auto t0 = std::chrono::steady_clock::now();
        if (ps2::needsUnpacking(path)) {
            made = ps2::unpackGame(path, "/tmp", nullptr, &why);
            if (made.empty()) { std::printf("%s: FAILED to unpack: %s\n", argv[a], why.c_str()); ++failed; continue; }
            path = made;
        }
        ps2::Disc plain, packed;
        std::string e;
        bool ok = plain.open(argv[1], &e) && packed.open(path, &e);
        if (!ok) { std::printf("%s: FAILED: %s\n", argv[a], e.c_str()); ++failed; }
        else {
            const uint32_t n = plain.sectorCount();
            ok = packed.sectorCount() >= n;
            std::vector<uint8_t> x(64 * 2048), y(64 * 2048);
            uint32_t at = 0;
            for (; ok && at < n; at += 64) {
                const uint32_t c = std::min(64u, n - at);
                ok = plain.readSectors(at, c, x.data()) && packed.readSectors(at, c, y.data()) && !std::memcmp(x.data(), y.data(), c * 2048ull);
            }
            std::mt19937 rng(1);
            for (int i = 0; ok && i < 500; ++i) {
                const uint32_t c = 1 + rng() % 16; at = rng() % (n - c);
                ok = plain.readSectors(at, c, x.data()) && packed.readSectors(at, c, y.data()) && !std::memcmp(x.data(), y.data(), c * 2048ull);
            }
            const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            if (ok) std::printf("%s: same (%s%s, %.0f MB/s)\n", argv[a], made.empty() ? "read in place" : "unpacked", *packed.packedFormat() ? (std::string(", ") + packed.packedFormat()).c_str() : "", n * 2048.0 / 1e6 / s);
            else { std::printf("%s: FAILED near sector %u (%u of %u sectors)\n", argv[a], at, packed.sectorCount(), n); ++failed; }
        }
        if (!made.empty()) std::remove(made.c_str());
    }
    return failed ? 1 : 0;
}
