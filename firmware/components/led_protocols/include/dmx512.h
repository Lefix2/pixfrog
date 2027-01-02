// DMX512 as samples: the packet of eight ports side by side, a byte a bit time and
// a bit a port. They are made for a peripheral whose lines rest at 0 and are inverted
// on their way out: a 1 here is a 0 on the cable.

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace pixfrog::led::dmx512 {

constexpr uint32_t kBaud   = 250'000;
constexpr size_t kSlots    = 512;
constexpr size_t kBreak    = 44;  // bits: 176 µs at 0
constexpr size_t kMark     = 11;  // 44 µs at 1, before the start code
constexpr size_t kCharBits = 11;  // a start bit, eight of data, two stop bits
constexpr size_t kSamples  = kBreak + kMark + (1 + kSlots) * kCharBits;

// The same as an image, whose blanking falls between two slots, where the cable may
// rest as long as it likes.
constexpr size_t kLineSamples = 14 * kCharBits;
constexpr size_t kLines       = kSamples / kLineSamples;
static_assert(kLines * kLineSamples == kSamples);
static_assert((kBreak + kMark) % kCharBits == 0);

// The packet of the ports of `mask`, each from its 512 slots, into `out` (kSamples).
// The others rest.
void encode(const uint8_t* const* slots, uint8_t mask, uint8_t* out);

}  // namespace pixfrog::led::dmx512
