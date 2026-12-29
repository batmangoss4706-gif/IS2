#include "ps2core/sio2.h"
#include <algorithm>
#include <cstring>

namespace ps2 {

// ---------------------------------------------------------------- the controller

void DualShock2::reset() { *this = DualShock2(); }

int32_t DualShock2::motorsOf(const uint8_t* cmd, size_t size) const {
    if (size < 2 || cmd[1] != 0x42 || config_) return -1;
    int32_t v = 0;
    for (size_t i = 0; i < 6 && 3 + i < size; ++i) {
        if (motors_[i] == 0) v |= (cmd[3 + i] & 1) << 8; else if (motors_[i] == 1) v |= cmd[3 + i];
    }
    return v;
}

uint8_t DualShock2::mode() const { return !analog_ ? 0x41 : (mask_ & 0x3FFC0u) ? 0x79 : 0x73; }

void DualShock2::packet(const uint8_t* cmd, size_t size, uint8_t* reply, size_t replySize, uint32_t buttons, uint32_t sticks,
                        const uint8_t* presses) {
    uint8_t out[21];
    std::memset(out, 0, sizeof out);
    auto in = [&](size_t i) -> uint8_t { return i < size ? cmd[i] : 0; };
    const uint8_t command = in(1);
    const bool wasConfig = config_;
    out[0] = 0xFF; out[1] = wasConfig ? 0xF3 : mode(); out[2] = 0x5A;
    size_t length = 9;                                          // configuration packets are always this long
    auto put = [&](uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint8_t e, uint8_t f) {
        const uint8_t v[6] = {a, b, c, d, e, f};
        std::memcpy(out + 3, v, 6);
    };
    auto poll = [&] {
        out[3] = static_cast<uint8_t>(~buttons); out[4] = static_cast<uint8_t>(~buttons >> 8);
        for (int i = 0; i < 4; ++i) out[5 + i] = static_cast<uint8_t>(sticks >> (8 * i));
        static constexpr int order[12] = {5, 7, 4, 6, 12, 13, 14, 15, 10, 11, 8, 9};   // right left up down, shapes, L1 R1 L2 R2
        for (int i = 0; i < 12; ++i) out[9 + i] = !(buttons >> order[i] & 1) ? 0 : presses ? presses[i] : 0xFF;
    };
    if (command == 0x42) {                                      // read the buttons (bytes 3 and on drive the motors)
        poll();
        length = 3 + (out[1] & 0xFu) * 2u;
    } else if (command == 0x43) {                               // configuration on / off
        if (!wasConfig) { poll(); length = 3 + (out[1] & 0xFu) * 2u; }
        config_ = in(3) == 1;
    } else if (!wasConfig) {                                    // anything else only works in configuration mode
        std::memset(out + 1, 0xFF, sizeof out - 1);
    } else switch (command) {
    case 0x40: put(0, 0, 2, 0, 0, 0x5A); break;                 // pressure thresholds
    case 0x41:                                                  // which values a poll can report
        if (analog_) put(0xFF, 0xFF, 0x03, 0, 0, 0x5A);
        break;
    case 0x44:                                                  // digital / analogue, and whether the button may change it
        if (in(3) <= 1) { analog_ = in(3) == 1; mask_ = 0x3F; }
        break;
    case 0x45: put(3, 2, analog_ ? 1 : 0, 2, 1, 0); break;      // model: DualShock 2, two modes, two motors
    case 0x46:                                                  // the motors
        if (in(3) == 0) put(0, 0, 1, 2, 0, 0x0A);
        else if (in(3) == 1) put(0, 0, 1, 1, 1, 0x14);
        break;
    case 0x47: put(0, 0, 2, 0, 1, 0); break;                    // both at once
    case 0x4C: put(0, 0, 0, in(3) == 0 ? 4 : in(3) == 1 ? 7 : 0, 0, 0); break;   // the modes: 4 digital, 7 analogue
    case 0x4D:                                                  // which bytes of a poll drive which motor
        std::memcpy(out + 3, motors_, 6);
        for (size_t i = 0; i < 6; ++i) motors_[i] = in(3 + i);
        break;
    case 0x4F:                                                  // which values a poll reports
        mask_ = (in(3) | static_cast<uint32_t>(in(4)) << 8 | static_cast<uint32_t>(in(5)) << 16) & 0x3FFFFu;
        put(0, 0, 0, 0, 0, 0x5A);
        break;
    default: break;
    }
    for (size_t i = 0; i < replySize; ++i) reply[i] = i < length ? out[i] : 0xFF;
}

// ---------------------------------------------------------------- the port

void Sio2::reset() {
    std::memset(send3, 0, sizeof send3); std::memset(ctrl1, 0, sizeof ctrl1); std::memset(ctrl2, 0, sizeof ctrl2);
    control = 0x3BC; recv1 = 0; recv2 = 0xF; recv3 = unk78 = unk7c = stat = 0;
    clearFifos();
    for (DualShock2& p : pads_) p.reset();
}

void Sio2::transfer() {
    ++transfers;
    out_.clear(); outPos_ = 0; ends_.clear();
    size_t at = 0;
    uint32_t failed = 0;
    for (int i = 0; i < 16 && send3[i]; ++i) {
        const uint32_t port = send3[i] & 3, send = send3[i] >> 8 & 0x1FF, receive = send3[i] >> 18 & 0x1FF;
        std::vector<uint8_t> cmd(send, 0), reply(receive, 0xFF);
        if (inBlock_) at = static_cast<size_t>(i) * inBlock_;
        for (uint32_t k = 0; k < send && at < in_.size(); ++k) cmd[k] = in_[at++];
        uint32_t buttons = 0, sticks = 0x80808080u;
        // There is no multitap or remote control. What isn't there leaves the line high.
        const bool there = send && cmd[0] == 0x01 && port < 2 && readPad && readPad(static_cast<int>(port), buttons, sticks);
        if (there) {
            uint8_t presses[12];
            if (readPresses) readPresses(static_cast<int>(port), presses);
            if (const int32_t v = pads_[port].motorsOf(cmd.data(), cmd.size()); v >= 0 && motors) motors(static_cast<int>(port), static_cast<uint32_t>(v));
            pads_[port].packet(cmd.data(), cmd.size(), reply.data(), reply.size(), buttons, sticks, readPresses ? presses : nullptr);
        }
        else if (send && cmd[0] == 0x81 && port >= 2 && cardFile) {
            RawCard& card = cards[port - 2];
            card.insert(cardFile(static_cast<int>(port) - 2));
            if (!card.packet(cmd.data(), cmd.size(), reply.data(), reply.size())) failed |= 0x10000u << i;
        } else {
            failed |= 0x10000u << i;
            if (send && cmd[0] == 0x01 && port < 2) pads_[port].reset();      // unplugged: starts afresh
        }
        out_.insert(out_.end(), reply.begin(), reply.end());
        ends_.push_back(static_cast<uint32_t>(out_.size()));
    }
    in_.clear(); inBlock_ = 0;
    // Done, plus a flag for each command that nothing answered.
    recv1 = 0x1100u | failed | (failed ? 0xC000u : 0);
    recv2 = 0xF; recv3 = 0;
    stat |= 1;
}

uint32_t Sio2::read(uint32_t reg) {
    if (reg < 0x40) return send3[reg / 4];
    if (reg < 0x60) return reg & 4 ? ctrl2[(reg - 0x40) / 8] : ctrl1[(reg - 0x40) / 8];
    switch (reg) {
    case 0x64: return pop();
    case 0x68: return control;
    case 0x6C: return recv1;
    case 0x70: return recv2;
    case 0x74: return recv3;
    case 0x78: return unk78;
    case 0x7C: return unk7c;
    case 0x80: return stat;
    default: return 0;
    }
}

bool Sio2::write(uint32_t reg, uint32_t v) {
    if (reg < 0x40) { send3[reg / 4] = v; return false; }
    if (reg < 0x60) { (reg & 4 ? ctrl2 : ctrl1)[(reg - 0x40) / 8] = v; return false; }
    switch (reg) {
    case 0x60: push(static_cast<uint8_t>(v)); return false;
    case 0x68:
        control = v & ~1u;
        if ((v & 0xC) == 0xC && !(v & 1)) clearFifos();
        if (v & 1) { transfer(); return true; }
        return false;
    case 0x78: unk78 = v; return false;
    case 0x7C: unk7c = v; return false;
    case 0x80: stat &= ~v; return false;
    default: return false;
    }
}

} // namespace ps2
