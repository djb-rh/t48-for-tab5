#include "slip.h"

namespace espflash {

void slipEncode(const uint8_t* data, size_t len, std::vector<uint8_t>& out) {
    out.reserve(out.size() + len + len / 16 + 2);
    out.push_back(SLIP_END);
    for (size_t i = 0; i < len; ++i) {
        uint8_t b = data[i];
        if (b == SLIP_END) {
            out.push_back(SLIP_ESC);
            out.push_back(SLIP_ESC_END);
        } else if (b == SLIP_ESC) {
            out.push_back(SLIP_ESC);
            out.push_back(SLIP_ESC_ESC);
        } else {
            out.push_back(b);
        }
    }
    out.push_back(SLIP_END);
}

void SlipDecoder::reset() {
    state_ = State::Idle;
    buf_.clear();
}

bool SlipDecoder::push(uint8_t b) {
    switch (state_) {
        case State::Idle:
            // Anything outside a frame (boot log text, noise) is ignored.
            if (b == SLIP_END) {
                buf_.clear();
                state_ = State::InPacket;
            }
            return false;

        case State::InPacket:
            if (b == SLIP_END) {
                if (buf_.empty()) {
                    // Back-to-back delimiters: treat the second as a new frame start.
                    return false;
                }
                done_.swap(buf_);
                buf_.clear();
                state_ = State::Idle;
                return true;
            }
            if (b == SLIP_ESC) {
                state_ = State::Escape;
                return false;
            }
            break;

        case State::Escape:
            if (b == SLIP_ESC_END) {
                b = SLIP_END;
            } else if (b == SLIP_ESC_ESC) {
                b = SLIP_ESC;
            } else {
                ++errors_;
                reset();
                return false;
            }
            state_ = State::InPacket;
            break;
    }

    if (buf_.size() >= max_) {
        ++errors_;
        reset();
        return false;
    }
    buf_.push_back(b);
    return false;
}

}  // namespace espflash
