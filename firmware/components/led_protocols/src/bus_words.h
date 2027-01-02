// Internal: the outputs side by side, and the timings known when it compiles.

#pragma once

#include <stdint.h>

#include <array>

namespace pixfrog::led::detail {

// Bit k of the index in byte k: four bits of an output, spread so that the outputs
// stand side by side in each byte.
constexpr std::array<uint32_t, 16> make_spread() {
    std::array<uint32_t, 16> a{};
    for (uint32_t v = 0; v < 16; ++v)
        for (uint32_t k = 0; k < 4; ++k)
            a[v] |= ((v >> k) & 1u) << (8 * k);
    return a;
}
inline constexpr auto kSpread = make_spread();

// The same sample twice: a word of a block.
constexpr uint32_t twice(uint16_t w) {
    return w | static_cast<uint32_t>(w) << 16;
}

// High for a 0, high for a 1, the whole bit, in samples (docs/PROTOCOLS.md, Timings).
struct BitTiming {
    uint16_t t0h, t1h, bit;
};
inline constexpr BitTiming kWs2815{ 5, 15, 20 };   // and WS2814
inline constexpr BitTiming kWs2812b{ 6, 11, 20 };  // and WS2811
inline constexpr BitTiming kSk6812{ 5, 10, 19 };

}  // namespace pixfrog::led::detail
