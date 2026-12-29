// A memory card as it is on the wire: pages of 512 + 16 bytes that are read, written and erased with commands over
// the controller port. Games with Sony's card library (MCMAN / MCSERV, or LIBMC2's server for them) never get this
// far: memcard.h keeps their saves as ordinary files. Some bring a card driver of their own (Shadow of the
// Colossus' MC2_D.IRX), and that one wants to see a real card. It gets an 8 MB card in one file, inside the folder
// of the card in that slot, formatted when it is first looked at.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ps2 {

class Snap;

class RawCard {
public:
    static constexpr uint32_t kPage = 512, kSpare = 16, kRaw = kPage + kSpare, kPages = 16384, kBlockPages = 16;

    // The file it is kept in; empty: no card. Another one than before counts as a card just put in.
    void insert(const std::string& path);
    bool present() const { return !path_.empty(); }
    // A command (command[0] = 0x81) and as many bytes back. False: nothing there.
    bool packet(const uint8_t* command, size_t size, uint8_t* reply, size_t replySize);
    void swapped() { term_ = 0x55; }            // the driver will take it for a card that has just been put in
    void renew() { image_.clear(); written_ = false; swapped(); }     // its file was changed from outside: read it again
    void snapshot(Snap& s);
    std::string error;                          // the file couldn't be written

    static void format(std::vector<uint8_t>& image);
    static void ecc(const uint8_t* data128, uint8_t* out3);

private:
    bool load();
    void store(uint32_t page, uint32_t count);
    std::string path_;
    std::vector<uint8_t> image_;                // kPages * kRaw bytes, once something was asked for
    uint8_t term_ = 0x55;                       // how it ends its answers: 0x55 until the driver says otherwise
    uint32_t page_ = 0, at_ = 0;                // where the next piece is read or written
    bool written_ = false;                      // that page
};

} // namespace ps2
