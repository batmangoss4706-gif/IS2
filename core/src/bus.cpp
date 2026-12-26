#include "ps2core/bus.h"
#include <algorithm>
#include <cstdio>

namespace ps2 {

Bus::Bus() : ram(kRamSize), scratch(kScratchSize), iopRam(kIopRamSize), vu0Code(4096), vu0Data(4096), vu1Code(16384), vu1Data(16384) {}

void Bus::reset() {
    for (uint32_t pg = 0; pg < kCodePages; ++pg) if (codePage[pg]) codeWritten(pg);
    std::fill(ram.begin(), ram.end(), 0);
    std::fill(scratch.begin(), scratch.end(), 0);
    std::fill(iopRam.begin(), iopRam.end(), 0);
    std::fill(vu0Code.begin(), vu0Code.end(), 0);
    std::fill(vu0Data.begin(), vu0Data.end(), 0);
    std::fill(vu1Code.begin(), vu1Code.end(), 0);
    std::fill(vu1Data.begin(), vu1Data.end(), 0);
    iopRamTouched.clear();
    loggedIo_.clear();
}

bool Bus::loadBios(const std::vector<uint8_t>& image) {
    if (image.empty() || image.size() > kBiosSize) return false;
    bios = image;
    bios.resize(kBiosSize, 0);
    return true;
}

uint8_t* Bus::resolve(uint32_t addr, uint32_t size, bool write) {
    // Scratchpad lives at a virtual address that is not translated through KSEG.
    if ((addr & 0xFFFFC000u) == 0x70000000u) {
        return scratch.data() + (addr & (kScratchSize - 1));
    }
    uint32_t phys;
    if (addr >= 0x20000000u && addr < 0x40000000u) {
        phys = addr & 0x0FFFFFFFu;            // uncached / uncached-accelerated RAM mirrors
    } else {
        phys = addr & 0x1FFFFFFFu;            // KUSEG/KSEG0/KSEG1
    }
    if (phys < 0x10000000u) {
        uint32_t off = phys & (kRamSize - 1);  // RAM mirrors every 32 MB
        if (off + size <= kRamSize) {
            if (write) noteRamWrite(off, size);
            return ram.data() + off;
        }
        return nullptr;
    }
    if ((phys & 0xFFFF8000u) == 0x11000000u && onVu0Access) onVu0Access();
    if ((phys & 0xFFFFF000u) == 0x11000000u) { if (onVuCode) onVuCode(0); return vu0Code.data() + (phys & 0xFFF); }   // VU0 micro memory
    if ((phys & 0xFFFFF000u) == 0x11004000u) return vu0Data.data() + (phys & 0xFFF);   // VU0 data memory
    if ((phys & 0xFFFF8000u) == 0x11008000u && onVu1Access) onVu1Access();
    if ((phys & 0xFFFFC000u) == 0x11008000u) { if (onVuCode) onVuCode(1); return vu1Code.data() + (phys & 0x3FFF); }  // VU1 micro memory
    if ((phys & 0xFFFFC000u) == 0x1100C000u) return vu1Data.data() + (phys & 0x3FFF);  // VU1 data memory
    if (phys >= 0x1C000000u && phys < 0x1C000000u + kIopRamSize) {   // IOP RAM
        uint32_t off = phys - 0x1C000000u;
        if (iopRamTouched.size() < 32) {
            uint32_t key = (off & ~15u) | (write ? 1u : 0u);
            if (std::find(iopRamTouched.begin(), iopRamTouched.end(), key) == iopRamTouched.end()) iopRamTouched.push_back(key);
        }
        if (off + size <= kIopRamSize) return iopRam.data() + off;
        return nullptr;
    }
    if (phys >= 0x1FC00000u && !bios.empty()) {
        if (write) return nullptr;             // ROM
        uint32_t off = phys - 0x1FC00000u;
        if (off + size <= kBiosSize) return bios.data() + off;
    }
    return nullptr;
}

void Bus::ioAccess(uint32_t addr, bool write) {
    uint32_t key = (addr & 0x1FFFFFFFu) | (write ? 0x80000000u : 0);
    if (std::find(loggedIo_.begin(), loggedIo_.end(), key) != loggedIo_.end()) return;
    if (loggedIo_.size() >= 64) {
        if (loggedIo_.size() == 64) {
            loggedIo_.push_back(0xFFFFFFFFu);
            if (log) log("more unhandled hardware accesses (not listed)");
        }
        return;
    }
    loggedIo_.push_back(key);
    if (log) {
        char buf[96];
        std::snprintf(buf, sizeof buf, "unhandled hardware %s at 0x%08X",
                      write ? "write" : "read", addr);
        log(buf);
    }
}

static bool isGsRegister(uint32_t phys) { return (phys & 0xFFFFE000u) == 0x12000000u; }

template <typename T> T Bus::readT(uint32_t addr) {
    if (uint8_t* p = resolve(addr, sizeof(T), false)) {
        T v; std::memcpy(&v, p, sizeof(T)); return v;
    }
    uint64_t v = 0;
    // The registers are 32 or 64 (GS) bits wide; a smaller read gets its own part of one. Crash Twinsanity
    // waits for the end of a transfer by looking at the second byte of D0_CHCR.
    const uint32_t phys = addr & 0x1FFFFFFFu, part = phys & (isGsRegister(phys) ? 7 : 3);
    if (ioRead && ioRead(phys - part, v)) return static_cast<T>(v >> (part * 8));
    ioAccess(addr, false);
    return 0;
}

template <typename T> void Bus::writeT(uint32_t addr, T v) {
    if (watchHi) {
        const uint32_t key = (addr >> 28) == 7 ? (0x70000000u | (addr & 0x3FFF)) : (addr & 0x1FFFFFFFu);
        if (key + sizeof(T) > watchLo && key < watchHi && onWatchWrite) onWatchWrite(key, sizeof(T), static_cast<uint64_t>(v));
    }
    if (uint8_t* p = resolve(addr, sizeof(T), true)) {
        std::memcpy(p, &v, sizeof(T)); return;
    }
    const uint32_t phys = addr & 0x1FFFFFFFu, part = phys & (isGsRegister(phys) ? 7 : 3);
    uint64_t whole = static_cast<uint64_t>(v);
    if (sizeof(T) < (isGsRegister(phys) ? 8 : 4) && !(phys >= 0x10004000u && phys < 0x10008000u)) {   // (not the FIFOs)
        // Part of a register: the rest keeps its value. Where writing a 1 does something, the rest gets zeros.
        const uint32_t reg = phys - part;
        uint64_t old = 0;
        const bool acts = reg == 0x1000E010u || (reg >= 0x1000F000u && reg < 0x1000F240u) || reg == 0x12001000u || reg == 0x12001080u;
        if (!acts && ioRead && ioRead(reg, old)) {
            if (reg >= 0x10000000u && reg < 0x10002000u && (reg & 0x7FF) == 0x10) old &= 0x3FF;      // timer mode: its two flags
        } else old = 0;
        const uint64_t mask = ((1ull << (sizeof(T) * 8 - 1) << 1) - 1) << (part * 8);
        whole = (old & ~mask) | (whole << (part * 8));
    }
    if (ioWrite && ioWrite(phys - part, whole)) return;
    ioAccess(addr, true);
}


uint8_t* Bus::hostPointer(uint32_t addr, uint32_t len) {
    if (len == 0) return nullptr;
    uint8_t* a = resolve(addr, 1, false);
    uint8_t* b = resolve(addr + len - 1, 1, false);
    if (!a || !b || b - a != static_cast<ptrdiff_t>(len - 1)) return nullptr;
    if (a >= ram.data() && a < ram.data() + ram.size()) noteRamWrite(static_cast<uint32_t>(a - ram.data()), len);
    return a;
}

void Bus::codeWritten(uint32_t page) {
    codePage[page] = 0;
    if (onCodeWrite) onCodeWrite(page);
}

} // namespace ps2

namespace ps2 {
template uint8_t Bus::readT<uint8_t>(uint32_t);
template uint16_t Bus::readT<uint16_t>(uint32_t);
template uint32_t Bus::readT<uint32_t>(uint32_t);
template uint64_t Bus::readT<uint64_t>(uint32_t);
template void Bus::writeT<uint8_t>(uint32_t, uint8_t);
template void Bus::writeT<uint16_t>(uint32_t, uint16_t);
template void Bus::writeT<uint32_t>(uint32_t, uint32_t);
template void Bus::writeT<uint64_t>(uint32_t, uint64_t);
}
