// Memory cards, emulated at the level of Sony's MCSERV RPC (the IOP memory card
// server): files and folders of each card are stored as ordinary host files under
// <root>/slot1 and <root>/slot2. Saves carry over between runs and can be copied out.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace ps2 {

class Snap;

class MemoryCards {
public:
    // The open files and folders. A card that has changed since (saves made after the state) counts as newly put in.
    void snapshot(Snap& s);
    std::string root;                       // host folder holding the cards (empty: no cards)
    // Folder (under root) of the card in each slot; empty = slot is empty. Each card is a
    // folder, so several cards can be kept and swapped (like real cards).
    std::string cardFolder[2] = {"slot1", ""};
    bool slotPresent[2] = {true, false};    // kept in step with cardFolder by insert()
    // Puts a card (folder name under root, or "" for none) in a slot. The game sees it as
    // a newly inserted card the next time it checks.
    void insert(int slot, const std::string& folder) {
        slot &= 1;
        cardFolder[slot] = folder;
        slotPresent[slot] = !folder.empty();
        infoSeen_[slot] = false;
        curDir_[slot] = "/";
        if (onInsert) onInsert(slot);
    }
    std::function<void(int slot)> onInsert;     // optional
    // The same card for games with a card driver of their own (rawcard.h): one file in its folder.
    std::string rawFile(int slot) const;
    bool changedSince[2] = {false, false};  // set by loading a state: not the card it was made with any more
    // EE memory access, supplied by System.
    std::function<uint8_t*(uint32_t addr, uint32_t size)> eeMemory;
    std::function<void(const std::string&)> log;

    void reset();
    // Games built with early libraries number the commands differently (0x70 to 0x80).
    static uint32_t commandNumber(uint32_t fn);
    // Handles one MCSERV RPC (either numbering). `payload` is what the EE sent;
    // the reply goes to `reply` (recvSize bytes). Returns false for unknown calls.
    bool call(uint32_t fn, const std::vector<uint8_t>& payload, std::vector<uint8_t>& reply);

private:
    struct Handle { int port = 0; std::string path; uint32_t pos = 0; bool write = false;
                    template <class S> void fields(S& s) { s.io(port, path, pos, write); } };
    uint64_t fingerprint(int slot) const;   // of what is on the card
    std::map<int, Handle> handles_;
    int nextFd_ = 1;
    size_t dirAt_ = 0;                      // how much of a folder's list has been given (getdir, mode 1)
    bool infoSeen_[2] = {false, false};
    std::string curDir_[2] = {"/", "/"};
    std::string hostPath(int port, const std::string& psPath) const;
    std::string resolve(int port, const std::string& name) const;
    void writeEe(uint32_t addr, const void* data, uint32_t size);
    bool readEe(uint32_t addr, void* data, uint32_t size);
};

} // namespace ps2
