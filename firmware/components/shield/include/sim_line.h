// RibBit lines that are not there, one per output: a bench without the boards, the
// emulator of the box and the test device of the page. They take the frames of
// docs/RIBBIT.md byte by byte, and answer as the cards would.

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "ribbit_logic.h"

namespace pixfrog::shield {

// The last supply that is on, from 1, on each output: they stay on.
inline size_t& sim_power(size_t output) {
    static size_t on[8]{};
    return on[output < 8 ? output : 7];
}

// The cards of each output. They keep their settings until the box restarts.
inline ribbit::Line& sim_cards(size_t output) {
    static ribbit::Line lines[8];
    static bool made = false;
    if (!made) {
        made           = true;
        const auto add = [](size_t out, size_t n, uint8_t model, uint16_t pixels, uint8_t strip,
                            uint16_t most) {
            ribbit::Line& l = lines[out];
            for (size_t i = 0; i < n; ++i) {
                ribbit::Card c{};
                c.model          = model;
                c.pixels         = pixels;
                c.strip          = strip;
                c.most           = most;
                c.kinds          = model == ribbit::kSupply ? 0x04 : 0x1D;
                c.serial[3]      = static_cast<uint8_t>(out + 1);
                c.serial[4]      = static_cast<uint8_t>(l.count + 1);
                c.fw[0]          = 1;
                l.cards[l.count] = c;
                ++l.count;
            }
        };
        const auto supply = [&](size_t out) { add(out, 1, ribbit::kSupply, 0, 0, 6700); };
        const auto rgb    = [&](size_t out, size_t n, uint16_t px) {
            add(out, n, ribbit::kBar, px, 0x13, 480);
        };
        const auto rgbw = [&](size_t out, size_t n, uint16_t px) {
            add(out, n, ribbit::kBar, px, 0x14, 480);
        };
        supply(0), rgbw(0, 8, 120);                          // all that an output sends
        supply(1), rgbw(1, 7, 120), rgbw(1, 1, 0);           // the last does not know its LEDs
        supply(2), rgbw(2, 2, 120), rgb(2, 2, 120);          // two kinds on one line
        supply(3), rgb(3, 3, 60), supply(3), rgb(3, 3, 60);  // a second supply
        supply(4), rgb(4, 4, 60);
        supply(5), rgbw(5, 10, 120);  // more than an output sends
        supply(6), rgb(6, 3, 120);    // the last cannot be read
        // nobody on the eighth
    }
    return lines[output < 8 ? output : 7];
}

class SimLine final : public ribbit::Wire {
  public:
    // `wait` and `progress` may be null: then it takes no time.
    SimLine(size_t output, void (*wait)(uint32_t ms), void (*progress)(size_t cards))
        : cards_(sim_cards(output)),
          on_(sim_power(output)),
          garbled_(output == 6 ? cards_.count : 0),
          wait_(wait),
          progress_(progress) {}

    void send(const uint8_t* f, size_t n) override {
        if (n < ribbit::kHeaderBytes || ribbit::crc8(f, 6) != f[6]) return;
        size_t at = ribbit::kHeaderBytes;
        for (size_t i = 0; i < cards_.count && at + ribbit::kSliceBytes <= n; ++i) {
            const size_t len = ribbit::le16(f + at + 1);
            if (at + ribbit::kSliceBytes + len > n) return;
            if (ribbit::crc16(f + at, 3 + len) == ribbit::le16(f + at + 3 + len))
                take(i, f[at], f + at + 3, len);
            at += ribbit::kSliceBytes + len;
        }
    }

    ribbit::Reply ask(const uint8_t* f, size_t n, uint8_t out[ribbit::kAnswerBytes]) override {
        send(f, n);
        const size_t who = f[2];
        if (!who || who > reached()) return ribbit::Reply::Silence;
        if (who == garbled_) return ribbit::Reply::Noise;
        const ribbit::Card& c = cards_.cards[who - 1];
        memset(out, 0, ribbit::kAnswerBytes);
        out[0] = f[3];
        out[1] = c.model;
        out[2] = 1;
        memcpy(out + 3, c.fw, sizeof(c.fw));
        out[5]  = static_cast<uint8_t>(c.pixels);
        out[6]  = static_cast<uint8_t>(c.pixels >> 8);
        out[7]  = c.kinds;
        out[8]  = c.strip;
        out[9]  = static_cast<uint8_t>(c.most);
        out[10] = static_cast<uint8_t>(c.most >> 8);
        memcpy(out + 11, c.serial, sizeof(c.serial));
        const uint16_t crc = ribbit::crc16(out, ribbit::kAnswerBytes - 2);
        out[16]            = static_cast<uint8_t>(crc);
        out[17]            = static_cast<uint8_t>(crc >> 8);
        return ribbit::Reply::Good;
    }

    void wait_ms(uint32_t ms) override {
        since_on_ += ms;
        if (wait_) wait_(ms);
    }
    void found(size_t cards) override {
        if (progress_) progress_(cards);
    }

  private:
    static constexpr uint32_t kStartMs = 300;  // from its 48 V to its first answer

    void take(size_t i, uint8_t kind, const uint8_t* data, size_t len) {
        ribbit::Card& c = cards_.cards[i];
        if (kind == ribbit::kKindOutput && len == 1 && c.model == ribbit::kSupply) {
            if (data[0] & ribbit::kOutputOn && i + 1 > on_) {
                on_       = i + 1;
                since_on_ = 0;
            }
        } else if (kind == ribbit::kKindSettings && i < reached() && ribbit::has_white(c)) {
            for (size_t k = 0; k + ribbit::kSettingBytes <= len; k += ribbit::kSettingBytes)
                if (data[k] == ribbit::kKeyWhite)
                    c.kinds = static_cast<uint8_t>((c.kinds & 0x3F) | data[k + 1] << 6);
        }
    }

    // How many cards have power and have started: up to the next supply that is
    // off, and that supply, which has its own.
    size_t reached() const {
        for (size_t i = on_; i < cards_.count; ++i)
            if (cards_.cards[i].model == ribbit::kSupply)
                return !on_ || since_on_ >= kStartMs ? i + 1 : on_;
        return !on_ || since_on_ >= kStartMs ? cards_.count : on_;
    }

    ribbit::Line& cards_;
    size_t& on_;
    size_t garbled_;
    void (*wait_)(uint32_t);
    void (*progress_)(size_t);
    uint32_t since_on_ = kStartMs;
};

}  // namespace pixfrog::shield
