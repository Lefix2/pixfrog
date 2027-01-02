// RibBit on the 16-bit bus: the image of a line as bytes, then the bytes of every
// line as samples.

#include <algorithm>
#include <array>

#include "bus_words.h"
#include "encoder_nrz.h"
#include "frame_encoder.h"
#include "ribbit_logic.h"

namespace pixfrog::led {

static_assert(ribbit::kLedsMax == kMaxPixelsPerChannel, "a line takes what an output can send");

size_t encode_image(const ChannelDesc& desc, const uint8_t* pixels, uint8_t* out, size_t capacity) {
    if (!is_line(desc.protocol) || !desc.line || !pixels) return 0;
    const ribbit::Line& line = *desc.line;
    if (ribbit::image_bytes(line) > capacity) return 0;
    const size_t served = ribbit::cards_served(line);
    size_t n            = ribbit::kHeaderBytes;
    uint32_t px         = 0;  // the cards share the LEDs of the output, in order
    Walk walk(desc);
    for (size_t i = 0; i < line.count && i < ribbit::kCardsMax; ++i) {
        const ribbit::Card& c = line.cards[i];
        uint8_t* slice        = out + n;
        if (c.model == ribbit::kSupply) {
            slice[3]  = ribbit::kOutputOn;
            n        += ribbit::close_slice(slice, ribbit::kKindOutput, 1);
            continue;
        }
        if (!ribbit::lights(c) || i >= served) {
            n += ribbit::close_slice(slice, ribbit::kKindNone, 0);
            continue;
        }
        uint8_t* d = slice + 3;
        // R, G, B: the card puts them in the order of its strip.
        for (size_t k = 0; k < c.pixels; ++k, ++px, d += ribbit::kPixelBytes) {
            if (px < desc.pixel_count)
                detail::transformed_rgb(desc, walk, pixels, px, d);
            else
                d[0] = d[1] = d[2] = 0;  // past the end of the output: dark
        }
        n += ribbit::close_slice(slice, ribbit::kKindPixels, c.pixels * ribbit::kPixelBytes);
    }
    ribbit::put_header(out, 0, 0, n - ribbit::kHeaderBytes);
    return n;
}

namespace {

constexpr uint32_t kIdle = (1u << ribbit::kStepTicks) - 1;

// Every bit of the index twice: the slow rate holds each for two ticks.
constexpr std::array<uint16_t, 32> make_twice() {
    std::array<uint16_t, 32> a{};
    for (uint32_t v = 0; v < 32; ++v)
        for (uint32_t k = 0; k < 5; ++k)
            a[v] = static_cast<uint16_t>(a[v] | (((v >> k) & 1u) * 3u) << (2 * k));
    return a;
}
constexpr auto kTwice = make_twice();

uint32_t symbol(uint8_t b) {
    return 0x200u | (static_cast<uint32_t>(b) << 1);
}

// The BREAK, then the mark, end with the last of the `leads` first steps.
uint32_t lead_in(int step, int leads, bool slow) {
    const int per   = slow ? 2 : 1;
    const int ticks = static_cast<int>(ribbit::kStepTicks);
    const int first = leads * ticks -
                      static_cast<int>(ribbit::kBreakBits + ribbit::kMarkBits) * per;
    const int last = first + static_cast<int>(ribbit::kBreakBits) * per;
    uint32_t v     = kIdle;
    for (int t = 0; t < ticks; ++t)
        if (step * ticks + t >= first && step * ticks + t < last) v &= ~(1u << t);
    return v;
}

}  // namespace

void FrameEncoder::start_line(Line& line, const LineBytes& l) {
    line.p     = l.bytes;
    line.end   = l.bytes + l.count;
    line.slow  = l.baud != ribbit::kFastBaud;
    line.leads = line.slow ? 3 : 2;
    line.lead  = line.leads;
}

// The next 20 ticks, the first in bit 0. A tick is a bit of the fast rate; the slow
// one holds each of its bits for two.
inline uint32_t FrameEncoder::Line::next() {
    if (lead) {
        const int step = leads - lead;
        --lead;
        return lead_in(step, leads, slow);
    }
    if (p >= end) return kIdle;
    const uint32_t a = symbol(*p++);
    if (slow) return kTwice[a & 31u] | static_cast<uint32_t>(kTwice[a >> 5]) << 10;
    return a | (p < end ? symbol(*p++) : 0x3FFu) << 10;
}

void FrameEncoder::sweep_lines(uint32_t* out) {
    static_assert(kPclkHz / ribbit::kFastBaud == 2, "a tick is a word");
    static_assert(kBlockSamples % (2 * ribbit::kStepTicks) == 0, "whole steps");
    uint32_t ones = 0;
    bool idle     = true;
    for (size_t i = 0; i < n_lines_; ++i) {
        ones |= 1u << lines_[i].lane;
        idle  = idle && !lines_[i].lead && lines_[i].p >= lines_[i].end;
    }
    if (idle) {  // a line is short beside a strip: most of the blocks
        std::fill(out, out + kBlockSamples / 2, detail::twice(word_[ones]));
        return;
    }
    for (size_t step = 0; step < kBlockSamples / (2 * ribbit::kStepTicks); ++step) {
        uint32_t at[ribbit::kStepTicks / 4] = {};  // a byte per tick, a bit per line
        for (size_t i = 0; i < n_lines_; ++i) {
            uint32_t v = lines_[i].next();
            for (uint32_t& four : at) {
                four  |= detail::kSpread[v & 15u] << lines_[i].lane;
                v    >>= 4;
            }
        }
        for (uint32_t four : at)
            for (int t = 0; t < 4; ++t, four >>= 8)
                *out++ = detail::twice(word_[four & 0xFFu]);
    }
}

}  // namespace pixfrog::led
