#include "frame_encoder.h"

#include <algorithm>
#include <cstring>
#include <utility>

#include "bus_words.h"
#include "encoder_nrz.h"

namespace pixfrog::led {

using detail::BitTiming;
using detail::kSpread;
using detail::twice;

// ── Strips ──────────────────────────────────────────────────────────────────

void FrameEncoder::load(Strip& s) {
    if (!is_clocked(s.desc->protocol)) {
        detail::transformed_pixel_bytes(*s.desc, *s.walk, s.pixels, s.led++, s.bytes);
        return;
    }
    // Their own order on the wire, whatever the colour order.
    uint8_t rgb[3];
    detail::transformed_rgb(*s.desc, *s.walk, s.pixels, s.led++, rgb);
    if (s.per_led == 4) {  // APA102, SK9822: full brightness, B, G, R
        s.bytes[0] = 0xFF;
        s.bytes[1] = rgb[2];
        s.bytes[2] = rgb[1];
        s.bytes[3] = rgb[0];
    } else {  // LPD8806: G, R, B on 7 bits, the top one at 1
        s.bytes[0] = static_cast<uint8_t>(0x80 | (rgb[1] >> 1));
        s.bytes[1] = static_cast<uint8_t>(0x80 | (rgb[0] >> 1));
        s.bytes[2] = static_cast<uint8_t>(0x80 | (rgb[2] >> 1));
    }
}

inline uint8_t FrameEncoder::next_byte(Strip& s) {
    const uint8_t b = s.bytes[s.at];
    --s.left;
    if (++s.at == s.per_led) {
        s.at = 0;
        if (s.left > s.tail) load(s);
    }
    return b;
}

inline uint8_t FrameEncoder::next_clocked_byte(Strip& s) {
    if (s.lead) {
        --s.lead;
        --s.left;
        return 0x00;
    }
    if (s.left > s.tail) return next_byte(s);
    --s.left;
    return s.per_led == 4 ? 0xFF : 0x00;  // the end frame, or the latch of an LPD8806
}

void FrameEncoder::add(const ChannelDesc& d, const uint8_t* pixels) {
    const Timing t     = timing_for(d.protocol, d.clock_hz);
    const bool clocked = is_clocked(d.protocol);
    const uint16_t bit = clocked ? t.samples_per_clock : t.samples_bit;

    Strip& s         = strips_[n_strips_];
    const uint32_t n = d.pixel_count;
    s.desc           = &d;
    s.walk.emplace(d);
    s.pixels  = pixels;
    s.led     = 0;
    s.at      = 0;
    s.lead    = 0;
    s.tail    = 0;
    s.clock   = clocked ? static_cast<uint16_t>(1u << d.bus_bit_clock) : uint16_t{ 0 };
    s.per_led = static_cast<uint8_t>(bytes_per_pixel(d.protocol));
    if (d.protocol == Protocol::LPD8806) {
        s.tail = (n + 31) / 32;
    } else if (clocked) {
        s.per_led = 4;
        s.lead    = 4;
        s.tail    = (n + 15) / 16 + 1;
    }
    s.left = s.lead + n * s.per_led + s.tail;
    load(s);

    size_t k = 0;
    while (k < n_groups_ && (groups_[k].t0h != t.samples_t0h || groups_[k].t1h != t.samples_t1h ||
                             groups_[k].bit != bit))
        ++k;
    Group& g = groups_[k];
    if (k == n_groups_) {
        ++n_groups_;
        g     = Group{};
        g.t0h = t.samples_t0h;
        g.t1h = t.samples_t1h;
        g.bit = bit;
    }
    g.of[g.n++] = static_cast<uint8_t>(n_strips_++);
    g.samples   = std::max(g.samples, s.left * 8 * bit);
}

void FrameEncoder::begin(const ChannelDesc* descs, const uint8_t* const* pixels, size_t channels,
                         const LineBytes* lines, size_t line_count) {
    n_strips_ = n_groups_ = n_lines_ = 0;
    std::memset(spill_, 0, sizeof(spill_));

    uint16_t bit_of[kLanes];
    for (size_t i = 0; i < channels && n_strips_ < kLanes; ++i) {
        const ChannelDesc& d = descs[i];
        if (!bytes_per_pixel(d.protocol) || is_line(d.protocol) || !pixels[i] || !d.pixel_count)
            continue;
        bit_of[n_strips_] = static_cast<uint16_t>(1u << d.bus_bit_data);
        add(d, pixels[i]);
    }
    size_t lanes = n_strips_;
    for (size_t i = 0; i < line_count && lanes < kLanes; ++i, ++lanes) {
        bit_of[lanes]         = static_cast<uint16_t>(1u << lines[i].bus_bit);
        lines_[n_lines_].lane = static_cast<uint8_t>(lanes);
        start_line(lines_[n_lines_++], lines[i]);
    }

    word_[0] = 0;
    for (size_t k = 0; k < lanes; ++k)
        for (size_t v = 0; v < (size_t{ 1 } << k); ++v)
            word_[(size_t{ 1 } << k) + v] = static_cast<uint16_t>(word_[v] | bit_of[k]);

    // The lines store when there are some: they hold the bus at 1 to the end. Else
    // the longest sweep does, and goes first.
    size_t longest = 0;
    for (size_t k = 1; k < n_groups_; ++k)
        if (groups_[k].samples > groups_[longest].samples) longest = k;
    if (longest) std::swap(groups_[0], groups_[longest]);
    for (size_t k = 0; k < n_groups_; ++k)
        groups_[k].sweep = sweep_for(groups_[k], k == 0 && n_lines_ == 0);
}

// The next byte of every strip of the group, a byte of the result for each bit: the
// first in the top byte of `first`, the last in the low one of `last`. Returns the
// lanes that had one.
template <typename Next>
inline uint32_t FrameEncoder::side_by_side(Group& g, Next next, uint32_t& first, uint32_t& last) {
    uint32_t on = 0;
    first = last = 0;
    for (size_t i = 0; i < g.n;) {
        const size_t lane  = g.of[i];
        Strip& s           = strips_[lane];
        const uint8_t b    = next(s);
        first             |= kSpread[b >> 4] << lane;
        last              |= kSpread[b & 15u] << lane;
        on                |= 1u << lane;
        if (s.left)
            ++i;
        else
            g.of[i] = g.of[--g.n];
    }
    return on;
}

// A byte that starts in the block and ends in the next one.
template <bool kStore>
void FrameEncoder::put_across(uint32_t* out, size_t at, const uint32_t* byte, size_t samples) {
    const size_t here = (kBlockSamples - at) / 2;
    for (size_t w = 0; w < here; ++w) {
        uint32_t& o = out[at / 2 + w];
        o           = kStore ? byte[w] : o | byte[w];
    }
    uint32_t* spill = spill_[turn_];
    for (size_t w = here; w < samples / 2; ++w)
        spill[w - here] |= byte[w];
}

namespace {

// Two bits of a strip, kBit words: what each holds is known when it compiles, so
// that a word is one store, or nothing at all.
template <unsigned kT0, unsigned kT1, unsigned kBit, bool kStore> struct TwoBits {
    enum Part { kAll, kOnes, kLow };
    static constexpr Part part(unsigned sample) {
        const unsigned k = sample % kBit;
        return k < kT0 ? kAll : k < kT1 ? kOnes : kLow;
    }
    template <size_t kWord> static void put(uint32_t* o, uint32_t all, uint32_t one, uint32_t two) {
        constexpr unsigned kA = 2 * kWord, kB = kA + 1;
        constexpr Part pa = part(kA), pb = part(kB);
        const uint32_t a    = pa == kAll ? all : pa == kLow ? 0 : kA < kBit ? one : two;
        const uint32_t b    = pb == kAll ? all : pb == kLow ? 0 : kB < kBit ? one : two;
        constexpr bool same = pa == pb && (pa != kOnes || (kA < kBit) == (kB < kBit));
        const uint32_t w    = same ? a : (a & 0x0000FFFFu) | (b & 0xFFFF0000u);
        if constexpr (kStore)
            o[kWord] = w;
        else if constexpr (pa != kLow || pb != kLow)
            o[kWord] |= w;
    }
    template <size_t... kWord>
    static void put_all(uint32_t* o, uint32_t all, uint32_t one, uint32_t two,
                        std::index_sequence<kWord...>) {
        (put<kWord>(o, all, one, two), ...);
    }
};

}  // namespace

template <unsigned kT0, unsigned kT1, unsigned kBit, bool kStore>
void FrameEncoder::sweep_strips(Group& g, uint32_t* out) {
    constexpr size_t kByte = 8 * kBit;  // samples
    static_assert(kByte / 2 <= kMaxSpill);
    const auto put_byte = [&](auto two_bits, uint32_t* o, uint32_t on, uint32_t first,
                              uint32_t last) {
        const uint32_t all = twice(word_[on]);
        for (const uint32_t four : { first, last })
            for (int shift = 24; shift > 0; shift -= 16, o += kBit)
                two_bits.put_all(o, all, twice(word_[(four >> shift) & 0xFFu]),
                                 twice(word_[(four >> (shift - 8)) & 0xFFu]),
                                 std::make_index_sequence<kBit>{});
    };

    size_t s = g.at;
    if (kStore) std::fill(out, out + s / 2, 0u);
    for (; g.n && s < kBlockSamples; s += kByte) {
        uint32_t first, last;
        const uint32_t on = side_by_side(g, [this](Strip& c) { return next_byte(c); }, first, last);
        if (s + kByte <= kBlockSamples) {
            put_byte(TwoBits<kT0, kT1, kBit, kStore>{}, out + s / 2, on, first, last);
        } else {
            uint32_t byte[kByte / 2];
            put_byte(TwoBits<kT0, kT1, kBit, true>{}, byte, on, first, last);
            put_across<kStore>(out, s, byte, kByte);
        }
    }
    if (kStore && s < kBlockSamples) std::fill(out + s / 2, out + kBlockSamples / 2, 0u);
    g.at = static_cast<uint16_t>(s > kBlockSamples ? s - kBlockSamples : 0);
}

// DATA holds its bit for a whole clock, low then high.
template <bool kStore> void FrameEncoder::sweep_clocked(Group& g, uint32_t* out) {
    const size_t half         = g.bit / 2u;  // samples
    const size_t byte_samples = 8u * g.bit;
    size_t s                  = g.at;
    if (kStore) std::fill(out, out + kBlockSamples / 2, 0u);
    for (; g.n && s < kBlockSamples; s += byte_samples) {
        uint32_t first, last;
        uint16_t clock = 0;  // of the strips that have a byte
        side_by_side(
            g,
            [&](Strip& c) {
                clock |= c.clock;
                return next_clocked_byte(c);
            },
            first, last);
        uint32_t byte[kMaxSpill];
        uint32_t* o = byte;
        for (const uint32_t four : { first, last })
            for (int shift = 24; shift >= 0; shift -= 8) {
                const uint32_t low  = twice(word_[(four >> shift) & 0xFFu]);
                const uint32_t high = low | twice(clock);
                for (size_t k = 0; k < half / 2; ++k)
                    *o++ = low;
                if (half & 1) *o++ = (low & 0x0000FFFFu) | (high & 0xFFFF0000u);
                for (size_t k = 0; k < half / 2; ++k)
                    *o++ = high;
            }
        if (s + byte_samples <= kBlockSamples) {
            for (size_t w = 0; w < byte_samples / 2; ++w)
                out[s / 2 + w] |= byte[w];
        } else {
            put_across<false>(out, s, byte, byte_samples);
        }
    }
    g.at = static_cast<uint16_t>(s > kBlockSamples ? s - kBlockSamples : 0);
}

FrameEncoder::Sweep FrameEncoder::sweep_for(const Group& g, bool store) {
    const auto is = [&](const BitTiming& t) {
        return g.t0h == t.t0h && g.t1h == t.t1h && g.bit == t.bit;
    };
    using detail::kSk6812;
    using detail::kWs2812b;
    using detail::kWs2815;
#define PIXFROG_SWEEP(t)                                                                           \
    (store ? &FrameEncoder::sweep_strips<(t).t0h, (t).t1h, (t).bit, true>                          \
           : &FrameEncoder::sweep_strips<(t).t0h, (t).t1h, (t).bit, false>)
    if (is(kWs2815)) return PIXFROG_SWEEP(kWs2815);
    if (is(kWs2812b)) return PIXFROG_SWEEP(kWs2812b);
    if (is(kSk6812)) return PIXFROG_SWEEP(kSk6812);
#undef PIXFROG_SWEEP
    return store ? &FrameEncoder::sweep_clocked<true> : &FrameEncoder::sweep_clocked<false>;
}

void FrameEncoder::block(uint32_t* out) {
    uint32_t* before  = spill_[turn_];
    turn_            ^= 1;
    if (n_lines_)
        sweep_lines(out);
    else if (!n_groups_)
        std::fill(out, out + kBlockSamples / 2, 0u);
    for (size_t k = 0; k < n_groups_; ++k) {
        Group& g = groups_[k];
        (this->*g.sweep)(g, out);
    }
    for (size_t w = 0; w < kMaxSpill; ++w) {
        out[w]    |= before[w];
        before[w]  = 0;
    }
}

}  // namespace pixfrog::led
