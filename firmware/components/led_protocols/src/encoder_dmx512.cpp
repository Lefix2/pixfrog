#include <cstring>

#include "bus_words.h"
#include "dmx512.h"

namespace pixfrog::led::dmx512 {

namespace {
// The next slot of every port: `low` and `high` have four of its bits, the first in
// the first byte, a bit per port.
inline uint8_t* put(uint8_t* out, uint8_t mask, uint32_t low, uint32_t high) {
    const uint32_t all = mask * 0x01010101u;
    low                = all & ~low;
    high               = all & ~high;
    out[0]             = mask;
    std::memcpy(out + 1, &low, 4);
    std::memcpy(out + 5, &high, 4);
    out[9] = out[10] = 0;
    return out + kCharBits;
}
}  // namespace

void encode(const uint8_t* const* slots, uint8_t mask, uint8_t* out) {
    std::memset(out, mask, kBreak);
    std::memset(out + kBreak, 0, kMark);
    out = put(out + kBreak + kMark, mask, 0, 0);  // the start code of dimmer data
    for (size_t s = 0; s < kSlots; ++s) {
        uint32_t low = 0, high = 0;
        for (size_t p = 0; p < 8; ++p) {
            if (!((mask >> p) & 1)) continue;
            low  |= detail::kSpread[slots[p][s] & 15u] << p;
            high |= detail::kSpread[slots[p][s] >> 4] << p;
        }
        out = put(out, mask, low, high);
    }
}

}  // namespace pixfrog::led::dmx512
