// PS2 EE memory bus.
//
// Maps the Emotion Engine's address space onto host memory:
//   0x00000000-0x01FFFFFF  32 MB main RAM (also seen through KSEG0/KSEG1 and
//                          the 0x2xxxxxxx / 0x3xxxxxxx uncached mirrors)
//   0x70000000-0x70003FFF  16 KB scratchpad
//   0x1FC00000-0x1FFFFFFF  4 MB BIOS ROM (optional, user supplied)
//   0x10000000-0x13FFFFFF  hardware registers (stubbed for now)
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace ps2 {

class Bus {
public:
    static constexpr uint32_t kRamSize = 32u * 1024 * 1024;
    static constexpr uint32_t kScratchSize = 16u * 1024;
    static constexpr uint32_t kBiosSize = 4u * 1024 * 1024;
    static constexpr uint32_t kIopRamSize = 2u * 1024 * 1024;   // seen by the EE at 0x1C000000

    Bus();

    void reset();
    bool loadBios(const std::vector<uint8_t>& image);

    // Plain RAM (KUSEG / KSEG0 / KSEG1, the vast majority of accesses) is handled inline;
    // everything else goes through the full address decoder.
    uint8_t  read8(uint32_t addr)  { return readFast<uint8_t>(addr); }
    uint16_t read16(uint32_t addr) { return readFast<uint16_t>(addr); }
    uint32_t read32(uint32_t addr) { return readFast<uint32_t>(addr); }
    uint64_t read64(uint32_t addr) { return readFast<uint64_t>(addr); }
    // Diagnostics: report CPU writes that touch [watchLo, watchHi) (RAM addresses without
    // segment bits, or 0x70000000+ for scratchpad).
    uint32_t watchLo = 0, watchHi = 0;
    std::function<void(uint32_t addr, uint32_t size, uint64_t value)> onWatchWrite;
    void write8(uint32_t addr, uint8_t v)   { writeFast(addr, v); }
    void write16(uint32_t addr, uint16_t v) { writeFast(addr, v); }
    void write32(uint32_t addr, uint32_t v) { writeFast(addr, v); }
    void write64(uint32_t addr, uint64_t v) { writeFast(addr, v); }

    // Direct pointer into RAM/scratchpad, or nullptr if the range is not plain memory.
    // Callers may write through it: RAM pages holding translated code are reported as changed.
    uint8_t* hostPointer(uint32_t addr, uint32_t len);
    // Where that much of RAM or the scratchpad is, only to look at it (nothing is taken to have been written).
    const uint8_t* lookAt(uint32_t addr, uint32_t len) const {
        const uint32_t off = ramOffset(addr, len);
        if (off != ~0u) return ram.data() + off;
        return (addr & 0xFFFFC000u) == 0x70000000u && (addr & 0x3FFF) + len <= scratch.size() ? scratch.data() + (addr & 0x3FFF) : nullptr;
    }

    // Translated code (EE block engine): RAM pages (4 KB) that blocks were made from.
    // Any write to such a page reports it once to onCodeWrite (which clears the mark).
    static constexpr uint32_t kCodePageShift = 12;
    static constexpr uint32_t kCodePages = kRamSize >> kCodePageShift;
    uint8_t codePage[kCodePages] = {};
    // Which words of such a page were translated (a bit each). Many games keep data right beside code: only a write to
    // one of these counts. (Jak and Daxter's engine did 2,500 translations a picture without this.)
    std::vector<uint64_t> codeWords = std::vector<uint64_t>(kRamSize / 4 / 64);
    void markCode(uint32_t off) { codePage[off >> kCodePageShift] = 1; codeWords[off >> 8] |= 1ull << (off >> 2 & 63); }
    void forgetCode(uint32_t page) { codePage[page] = 0; std::fill_n(codeWords.begin() + page * 16, 16, 0ull); }
    // Whether [off, off+len), in one page, has a translated word.
    bool codeAt(uint32_t off, uint32_t len) const {
        for (uint32_t w = off >> 2, end = (off + len + 3) >> 2; w < end; ) {
            const uint32_t n = std::min(64 - (w & 63), end - w);
            if (codeWords[w >> 6] & ((n == 64 ? ~0ull : (1ull << n) - 1) << (w & 63))) return true;
            w += n;
        }
        return false;
    }
    std::function<void(uint32_t page)> onCodeWrite;
    uint64_t codeWritesHost = 0, codeWritesCpu = 0;   // stats: who rewrote code pages
    // True for plain RAM or scratchpad (reading it has no side effects).
    static bool plainMemory(uint32_t addr, uint32_t size) {
        return ramOffset(addr, size) != ~0u || (addr & 0xFFFFC000u) == 0x70000000u;
    }
    void noteRamWrite(uint32_t off, uint32_t len) {
        if (!len) return;
        for (uint32_t pg = off >> kCodePageShift; pg <= (off + len - 1) >> kCodePageShift && pg < kCodePages; ++pg) {
            if (!codePage[pg]) continue;
            const uint32_t from = std::max(off, pg << kCodePageShift), to = std::min(off + len, (pg + 1) << kCodePageShift);
            if (codeAt(from, to - from)) { ++codeWritesHost; codeWritten(pg); }
        }
    }

    // Called once per unknown hardware register touched (for diagnostics).
    std::function<void(const std::string&)> log;

    // Hardware registers emulated elsewhere. Return true if the address was handled.
    std::function<void()> onVu0Access;               // the EE or a DMA looks at VU0's memories
    std::function<bool(uint32_t addr, uint64_t& value)> ioRead;
    std::function<bool(uint32_t addr, uint64_t value)> ioWrite;
    // Called before the CPU reads or writes VU1 micro/data memory directly.
    std::function<void()> onVu1Access;
    std::function<void(int unit)> onVuCode;       // the EE is about to read or write a VU's program memory directly

    std::vector<uint8_t> ram;
    std::vector<uint8_t> scratch;
    std::vector<uint8_t> bios;
    std::vector<uint8_t> iopRam;
    std::vector<uint8_t> vu0Code, vu0Data;   // 4 KB each, at 0x11000000 / 0x11004000
    std::vector<uint8_t> vu1Code, vu1Data;   // 16 KB each, at 0x11008000 / 0x1100C000
    // First distinct IOP RAM addresses the EE touched (diagnostics).
    std::vector<uint32_t> iopRamTouched;

private:
    // Offset into RAM for 0x00000000-0x01FFFFFF and its KSEG0/KSEG1 mirrors, else ~0u.
    static uint32_t ramOffset(uint32_t addr, uint32_t size) {
        if (addr < kRamSize || (addr & 0xDE000000u) == 0x80000000u) {
            const uint32_t off = addr & (kRamSize - 1);
            if (off <= kRamSize - size) return off;
        }
        return ~0u;
    }
    template <typename T> T readFast(uint32_t addr) {
        const uint32_t off = ramOffset(addr, sizeof(T));
        if (off != ~0u) { T v; std::memcpy(&v, ram.data() + off, sizeof(T)); return v; }
        return readT<T>(addr);
    }
    void codeWritten(uint32_t page);
    template <typename T> void writeFast(uint32_t addr, T v) {
        const uint32_t off = watchHi ? ~0u : ramOffset(addr, sizeof(T));
        if (off != ~0u) {
            // (an unaligned store can reach into the next page)
            if (__builtin_expect(codePage[off >> kCodePageShift] | codePage[(off + sizeof(T) - 1) >> kCodePageShift], 0)) {
                ++codeWritesCpu; noteRamWrite(off, sizeof(T));
            }
            std::memcpy(ram.data() + off, &v, sizeof(T)); return;
        }
        writeT<T>(addr, v);
    }
    template <typename T> T readT(uint32_t addr);
    template <typename T> void writeT(uint32_t addr, T v);
    uint8_t* resolve(uint32_t addr, uint32_t size, bool write);
    void ioAccess(uint32_t addr, bool write);
    std::vector<uint32_t> loggedIo_;
};

} // namespace ps2
