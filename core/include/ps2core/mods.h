// Mods. Two kinds: patch files, which turn the player's own copy of a game into another one
// (xdelta/VCDIFF, PPF, IPS), and codes that change the game's memory while it runs (.pnach files).
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ps2 {

// Whether the file is a patch applyPatch() knows ("xdelta", "PPF", "IPS"), a file of codes ("pnach"),
// or neither ("").
std::string modKind(const std::string& path);

// Makes a new disc image in `folder` from a game (any image the app can play) and a patch file, named
// after the patch. Returns its path, or "" and why. The game's own file is only read.
// `progress(done, total)` (total 0: not known); returning false stops the work.
std::string applyPatch(const std::string& patch, const std::string& game, const std::string& folder,
                       const std::function<bool(uint64_t done, uint64_t total)>& progress, std::string* error);

// ---- codes ----

struct ModCode {
    bool atStart = false, always = true;             // when it is written: once, before the game starts; at every picture
    bool iop = false;
    bool extended = false;                           // the kinds of a cheat device: `addr` starts with the kind
    uint32_t addr = 0;
    uint64_t data = 0;
    int size = 4;                                    // bytes, for a plain write
};
struct ModGroup {
    std::string name, author, description;           // name: empty for codes outside any section
    std::vector<ModCode> codes;
};
struct ModFile {
    std::string title;
    std::vector<ModGroup> groups;                    // only those with codes in them
    int unknown = 0;                                 // lines that couldn't be read
};
ModFile parsePnach(const std::string& text);

// What the codes work on.
struct ModMemory {
    std::function<uint8_t*(bool iop, uint32_t addr, uint32_t len)> at;            // to read; null: no such memory
    std::function<void(bool iop, uint32_t addr, uint32_t len)> changing;          // just before a write
};
// Writes the codes: those for the start, or those for every picture. Memory that holds the wanted value
// already isn't touched (a write into a program makes it be translated again).
void runCodes(const std::vector<ModCode>& codes, bool start, const ModMemory& memory);

// PCSX2's number for a game's program, which .pnach files are named after.
uint32_t programCrc(const std::vector<uint8_t>& elf);

} // namespace ps2
