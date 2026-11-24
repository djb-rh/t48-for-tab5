// SLIP framing as used by the Espressif serial bootloader (RFC 1055 subset).
//
// Every bootloader packet travels as  0xC0 <escaped payload> 0xC0,
// with 0xC0 -> 0xDB 0xDC and 0xDB -> 0xDB 0xDD inside the payload.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace espflash {

constexpr uint8_t SLIP_END = 0xC0;
constexpr uint8_t SLIP_ESC = 0xDB;
constexpr uint8_t SLIP_ESC_END = 0xDC;
constexpr uint8_t SLIP_ESC_ESC = 0xDD;

// Appends the SLIP encoding of `data` (including both 0xC0 delimiters) to `out`.
void slipEncode(const uint8_t* data, size_t len, std::vector<uint8_t>& out);

// Incremental decoder. Feed bytes one at a time; when push() returns true a
// complete packet is available in packet() until the next push().
class SlipDecoder {
public:
    explicit SlipDecoder(size_t maxPacket = 4096) : max_(maxPacket) {}

    // Returns true when `b` completed a non-empty packet.
    bool push(uint8_t b);
    const std::vector<uint8_t>& packet() const { return done_; }
    void reset();

    // Number of malformed sequences seen (bad escapes, overruns). Diagnostics only.
    uint32_t errors() const { return errors_; }

private:
    enum class State { Idle, InPacket, Escape };
    State state_ = State::Idle;
    std::vector<uint8_t> buf_;
    std::vector<uint8_t> done_;
    size_t max_;
    uint32_t errors_ = 0;
};

}  // namespace espflash
