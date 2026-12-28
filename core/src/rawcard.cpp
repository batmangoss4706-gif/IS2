#include "ps2core/rawcard.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include "ps2core/snap.h"

namespace ps2 {

namespace fs = std::filesystem;

// Three bytes for every 128: parity of the columns and of the lines (Hamming, as the card library checks it).
void RawCard::ecc(const uint8_t* d, uint8_t* out) {
    static constexpr uint8_t masks[7] = {0x55, 0x33, 0x0F, 0x00, 0xAA, 0xCC, 0xF0};
    uint8_t column = 0x77, line0 = 0x7F, line1 = 0x7F;
    for (int i = 0; i < 128; ++i) {
        for (int k = 0; k < 7; ++k) column ^= static_cast<uint8_t>(__builtin_parity(d[i] & masks[k]) << k);
        if (__builtin_parity(d[i])) { line0 ^= static_cast<uint8_t>(~i); line1 ^= static_cast<uint8_t>(i); }
    }
    out[0] = column; out[1] = line0 & 0x7F; out[2] = line1;
}

// An empty, formatted card: superblock, the table of the table of clusters, that table, and the root folder.
void RawCard::format(std::vector<uint8_t>& im) {
    im.assign(static_cast<size_t>(kPages) * kRaw, 0xFF);
    constexpr uint32_t kClusters = 8192, kFirst = 41, kEnd = 8135, kIndirect = 8;
    uint8_t c[1024];
    auto put16 = [&](uint32_t at, uint32_t v) { c[at] = static_cast<uint8_t>(v); c[at + 1] = static_cast<uint8_t>(v >> 8); };
    auto put32 = [&](uint32_t at, uint32_t v) { put16(at, v); put16(at + 2, v >> 16); };
    auto write = [&](uint32_t cluster) {
        for (uint32_t p = 0; p < 2; ++p) {
            uint8_t* to = im.data() + static_cast<size_t>(cluster * 2 + p) * kRaw;
            std::memcpy(to, c + p * kPage, kPage);
            std::memset(to + kPage, 0, kSpare);
            for (uint32_t k = 0; k < 4; ++k) ecc(to + k * 128, to + kPage + k * 3);
        }
    };
    std::memset(c, 0, sizeof c);
    std::memcpy(c, "Sony PS2 Memory Card Format 1.2.0.0", 35);
    put16(0x28, kPage); put16(0x2A, 2); put16(0x2C, kBlockPages); put16(0x2E, 0xFF00);
    put32(0x30, kClusters); put32(0x34, kFirst); put32(0x38, kEnd); put32(0x3C, 0);
    put32(0x40, 1023); put32(0x44, 1022);
    put32(0x50, kIndirect);
    for (uint32_t i = 0; i < 32; ++i) put32(0xD0 + 4 * i, 0xFFFFFFFFu);
    c[0x150] = 2; c[0x151] = 0x2B;
    write(0);
    for (uint32_t i = 0; i < 256; ++i) put32(4 * i, i < 32 ? kIndirect + 1 + i : 0xFFFFFFFFu);
    write(kIndirect);
    for (uint32_t t = 0; t < 32; ++t) {
        for (uint32_t i = 0; i < 256; ++i) put32(4 * i, t == 0 && i == 0 ? 0xFFFFFFFFu : 0x7FFFFFFFu);
        write(kIndirect + 1 + t);
    }
    std::memset(c, 0, sizeof c);
    std::time_t now = std::time(nullptr) + 9 * 3600;             // (cards keep Japanese time)
    std::tm tm{};
    if (const std::tm* t = std::gmtime(&now)) tm = *t;
    for (uint32_t e = 0; e < 2; ++e) {
        const uint32_t at = e * 512;
        put16(at, e ? 0xA426 : 0x8427);
        put32(at + 4, e ? 0 : 2);
        for (uint32_t w : {8u, 24u}) {
            c[at + w + 1] = static_cast<uint8_t>(tm.tm_sec); c[at + w + 2] = static_cast<uint8_t>(tm.tm_min); c[at + w + 3] = static_cast<uint8_t>(tm.tm_hour);
            c[at + w + 4] = static_cast<uint8_t>(tm.tm_mday); c[at + w + 5] = static_cast<uint8_t>(tm.tm_mon + 1); put16(at + w + 6, static_cast<uint32_t>(tm.tm_year + 1900));
        }
        std::memcpy(c + at + 0x40, "..", e + 1);
    }
    write(kFirst);
}

void RawCard::insert(const std::string& path) {
    if (path == path_) return;
    path_ = path; image_.clear(); image_.shrink_to_fit();
    term_ = 0x55; page_ = at_ = 0; written_ = false; error.clear();
}

bool RawCard::load() {
    if (!image_.empty()) return true;
    if (path_.empty()) return false;
    const size_t all = static_cast<size_t>(kPages) * kRaw;
    std::ifstream f(path_, std::ios::binary);
    if (f) {
        image_.resize(all);
        f.read(reinterpret_cast<char*>(image_.data()), static_cast<std::streamsize>(all));
        if (static_cast<size_t>(f.gcount()) == all) return true;
        image_.clear();                                          // cut short: not a card
    }
    format(image_);
    std::error_code ec;
    fs::create_directories(fs::path(path_).parent_path(), ec);
    std::ofstream o(path_, std::ios::binary | std::ios::trunc);
    o.write(reinterpret_cast<const char*>(image_.data()), static_cast<std::streamsize>(all));
    if (!o) error = "the memory card couldn't be written";
    return true;
}

void RawCard::store(uint32_t page, uint32_t count) {
    std::fstream f(path_, std::ios::binary | std::ios::in | std::ios::out);
    f.seekp(static_cast<std::streamoff>(page) * kRaw);
    f.write(reinterpret_cast<const char*>(image_.data() + static_cast<size_t>(page) * kRaw), static_cast<std::streamsize>(count) * kRaw);
    if (!f) error = "the memory card couldn't be written";
}

bool RawCard::packet(const uint8_t* cmd, size_t size, uint8_t* reply, size_t replySize) {
    if (!load()) return false;
    std::memset(reply, 0, replySize);
    auto in = [&](size_t i) -> uint8_t { return i < size ? cmd[i] : 0; };
    auto end = [&] { if (replySize >= 2) { reply[replySize - 2] = 0x2B; reply[replySize - 1] = term_; } };   // "got it"
    const size_t total = image_.size();
    switch (in(1)) {
    case 0x21: case 0x22: case 0x23: {                          // the page to erase / write / read
        page_ = (in(2) | in(3) << 8 | in(4) << 16 | static_cast<uint32_t>(in(5)) << 24) % kPages;
        at_ = page_ * kRaw; written_ = false;
        end(); break; }
    case 0x26: {                                                // what kind of card
        const uint8_t v[] = {0x2B, kPage & 0xFF, kPage >> 8, kBlockPages, 0, kPages & 0xFF, kPages >> 8, 0, 0};
        uint8_t sum = 0;
        for (size_t i = 0; i < sizeof v; ++i) { if (2 + i < replySize) reply[2 + i] = v[i]; if (i) sum ^= v[i]; }
        if (replySize > 11) reply[11] = sum;
        if (replySize > 12) reply[12] = term_;
        break; }
    case 0x27: {                                                // how answers are to end from now on
        const uint8_t before = term_;
        end(); if (replySize) reply[replySize - 1] = before;
        term_ = in(2);
        break; }
    case 0x28:                                                  // how do they end?
        if (replySize > 4) { reply[2] = 0x2B; reply[3] = term_; reply[4] = 0x55; }
        break;
    case 0x42: {                                                // write a piece (bits can only be cleared until the block is erased)
        const uint32_t n = in(2);
        for (uint32_t i = 0; i < n && at_ < total; ++i, ++at_) image_[at_] &= in(3 + i);
        written_ = true;
        end(); break; }
    case 0x43: {                                                // read a piece
        const uint32_t n = in(2);
        uint8_t sum = 0;
        if (replySize > 3) reply[3] = 0x2B;
        for (uint32_t i = 0; i < n; ++i) {
            const uint8_t v = at_ < total ? image_[at_++] : 0xFF;
            sum ^= v;
            if (4 + i < replySize) reply[4 + i] = v;
        }
        if (4 + n < replySize) reply[4 + n] = sum;
        if (replySize) reply[replySize - 1] = term_;
        break; }
    case 0x81:                                                  // done reading or writing this page
        if (written_) store(page_, 1);
        written_ = false;
        end(); break;
    case 0x82: {                                                // erase the block the page is in
        const uint32_t first = page_ / kBlockPages * kBlockPages;
        std::memset(image_.data() + static_cast<size_t>(first) * kRaw, 0xFF, static_cast<size_t>(kBlockPages) * kRaw);
        store(first, kBlockPages);
        end(); break; }
    default:                                                    // is there a card, authentication and so on
        end(); break;
    }
    return true;
}

void RawCard::snapshot(Snap& s) { s.io(term_, page_, at_, written_); }

} // namespace ps2
