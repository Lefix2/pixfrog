// The V2 shield, without the hardware: how it is told from a V1, the mode of its
// outputs, and what the cards of a RibBit line make of an output.

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "config_store.h"
#include "led_protocols.h"
#include "ribbit_logic.h"

namespace pixfrog::shield {

// Two TCA9535 on the I2C bus, where a V1 has nothing
// (hardware/pcb/V2/pixfrog_shield).
constexpr uint8_t kModesAddress = 0x20;  // the mode of each output
constexpr uint8_t kAuxAddress   = 0x21;  // the version, straps on P04 to P07
constexpr uint8_t kRegInput     = 0;     // each register is a pair: port 0, port 1
constexpr uint8_t kRegOutput    = 2;
constexpr uint8_t kRegDirection = 6;  // 0 = output
constexpr uint8_t kVersionV2    = 0x8;

constexpr bool is_v2(uint8_t aux_port0) {
    return (aux_port0 >> 4) == kVersionV2;
}

// The two ports of the mode expander: RS485_n on port 0, TXEN1_n on port 1. A
// RibBit line and a DMX512 port are RS-485 whose direction TXEN2 gives; a clocked
// strip has TXEN1.
struct Modes {
    uint8_t rs485;
    uint8_t txen1;
};
inline Modes modes_for(const led::Protocol* p, size_t n) {
    Modes m{};
    for (size_t i = 0; i < n && i < 8; ++i) {
        if (led::is_line(p[i]) || led::is_dmx(p[i]))
            m.rs485 = static_cast<uint8_t>(m.rs485 | (1u << i));
        if (led::is_clocked(p[i])) m.txen1 = static_cast<uint8_t>(m.txen1 | (1u << i));
    }
    return m;
}

// ── The cards of a line become the fixtures of its output ───────────────────

struct Setup {
    uint8_t supplies;
    uint8_t bars;
    uint8_t fixtures;  // bars the output has room for: 32, and 1024 LEDs in all
    uint8_t unset;     // bars whose LEDs nobody has counted yet: dark
    uint16_t leds;     // of all the bars
    bool white;        // one bar at least has white LEDs
};

// What there is on the line, its bars as the fixtures of the output. Without a
// bar the output stays as it was.
inline Setup configure(const ribbit::Line& line, config::ChannelConfig& c) {
    Setup s{};
    uint32_t leds = 0;
    for (size_t i = 0; i < line.count && i < ribbit::kCardsMax; ++i) {
        const ribbit::Card& card = line.cards[i];
        if (card.model == ribbit::kSupply) ++s.supplies;
        if (card.model != ribbit::kBar) continue;
        ++s.bars;
        if (!ribbit::lights(card)) {
            ++s.unset;
            continue;
        }
        leds    += card.pixels;
        s.white  = s.white || ribbit::has_white(card);
    }
    s.leds     = static_cast<uint16_t>(leds < 0xFFFF ? leds : 0xFFFF);
    s.fixtures = static_cast<uint8_t>(config::take_bars(c, line));
    return s;
}

// ── The last job on a line, as the consoles and the pages show it ───────────

enum class Step : uint8_t { Idle, Running, Done, Failed };

struct Search {
    Step step;
    uint8_t output;  // 0-based
    uint8_t cards;   // found so far
    bool setting;    // a setting was written in cards already known, nothing else
    ribbit::Found found;
    Setup setup;      // once Done
    const char* why;  // once Failed
};

// In one line of text.
inline void describe(const Search& s, char* out, size_t cap) {
    const auto plural = [](unsigned n) { return n == 1 ? "" : "s"; };
    if (s.step == Step::Idle) {
        snprintf(out, cap, "no search yet");
    } else if (s.setting && s.step != Step::Failed) {
        snprintf(out, cap, s.step == Step::Running ? "writing a setting" : "setting written");
    } else if (s.step == Step::Running) {
        snprintf(out, cap, "searching: %u card%s", s.cards, plural(s.cards));
    } else if (s.step == Step::Failed) {
        snprintf(out, cap, "%s", s.why ? s.why : "failed");
    } else if (!s.cards) {
        snprintf(out, cap, "%s",
                 s.found == ribbit::Found::Unread ? "answers that cannot be read"
                                                  : "no card answers");
    } else {
        const int n = snprintf(out, cap, "%u suppl%s, %u bar%s, %u LEDs", s.setup.supplies,
                               s.setup.supplies == 1 ? "y" : "ies", s.setup.bars,
                               plural(s.setup.bars), s.setup.leds);
        if (s.found == ribbit::Found::Unread && n > 0 && static_cast<size_t>(n) < cap)
            snprintf(out + n, cap - static_cast<size_t>(n), ", then a card that cannot be read");
    }
}

}  // namespace pixfrog::shield
