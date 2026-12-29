// SIO2: the serial port controllers and memory cards hang on, with a DualShock 2 in port 1.
//
// Most games use Sony's PADMAN, which kernel.cpp stands in for. Others bring drivers of
// their own (dbcman with sio2d and ds2u, for instance) that talk to the controller in
// packets; those run for real, and this is what answers them. They get here through the
// built-in sio2man library or through the chip's registers.
#pragma once
#include <cstdint>
#include <functional>
#include <vector>
#include "ps2core/rawcard.h"

namespace ps2 {

// One controller, as seen on the wire: a byte in, a byte out, state kept between packets.
class DualShock2 {
public:
    void reset();
    // Answers a packet (command[0] = 0x01, the controller's address) with `replySize` bytes.
    // `presses`: how hard the twelve buttons that can tell are pressed (null: all the way or not at all).
    void packet(const uint8_t* command, size_t size, uint8_t* reply, size_t replySize, uint32_t buttons, uint32_t sticks,
                const uint8_t* presses = nullptr);
    // What a packet does to the motors: the big one's speed in the low byte, the small one in bit 8; -1: nothing (not a poll).
    // (Nothing is kept of it: save states hold these objects as they are.)
    int32_t motorsOf(const uint8_t* command, size_t size) const;
    uint8_t mode() const;                       // 0x41 digital, 0x73 analogue, 0x79 with pressure

private:
    bool analog_ = false, config_ = false;
    uint32_t mask_ = 0x3F;                      // what a poll reports: 2 button bytes, 4 stick bytes, 12 pressures
    uint8_t motors_[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
};

class Snap;

class Sio2 {
public:
    void snapshot(Snap& s);
    void reset();

    // Buttons (1 = pressed) and sticks of the controller in a port; false: nothing plugged in.
    std::function<bool(int port, uint32_t& buttons, uint32_t& sticks)> readPad;
    std::function<void(int port, uint8_t* presses)> readPresses;      // optional
    std::function<void(int port, uint32_t motors)> motors;            // optional: a poll has set them

    // Memory cards, for games whose driver talks to them itself: the file of the one in a slot (empty: none).
    std::function<std::string(int slot)> cardFile;
    RawCard cards[2];

    uint32_t send3[16] = {}, ctrl1[4] = {}, ctrl2[4] = {};
    uint32_t control = 0x3BC, recv1 = 0, recv2 = 0xF, recv3 = 0, unk78 = 0, unk7c = 0, stat = 0;

    void clearFifos() { in_.clear(); out_.clear(); outPos_ = 0; inBlock_ = 0; }
    // The bytes come by DMA: each command then has a block of its own, whatever it doesn't fill is left out.
    void blocksIn(uint32_t bytes) { inBlock_ = in_.empty() ? bytes : 0; }
    // The same for the answers: byte `i` of blocks this long.
    uint8_t inBlocks(uint32_t i, uint32_t bytes) const {
        const size_t at = ends_.size() > i / bytes ? (i / bytes ? ends_[i / bytes - 1] : 0) + i % bytes : 0;
        return i / bytes < ends_.size() && at < ends_[i / bytes] ? out_[at] : 0;
    }
    void push(uint8_t v) { if (in_.size() < 4096) in_.push_back(v); }
    uint8_t pop() { return outPos_ < out_.size() ? out_[outPos_++] : 0; }
    // Runs the commands listed in send3 on the bytes pushed.
    void transfer();
    uint64_t transfers = 0;

    uint32_t read(uint32_t reg);                // register at 0x1F808200 + reg
    bool write(uint32_t reg, uint32_t value);   // true: a transfer ran, so an interrupt is due

private:
    DualShock2 pads_[2];
    std::vector<uint8_t> in_, out_;
    size_t outPos_ = 0;
    std::vector<uint32_t> ends_;                // where each command's answer ends in out_
    uint32_t inBlock_ = 0;
};

} // namespace ps2
