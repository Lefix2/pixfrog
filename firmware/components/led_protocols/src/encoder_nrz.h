// Internal: NRZ (1-wire) encoder + shared per-pixel transform helpers.

#pragma once

#include <array>

#include "led_protocols.h"

namespace pixfrog::led::detail {

// Reorder a raw RGB(W) triple/quad into the strip's wire order.
// `in` always carries R,G,B[,W] in source order; the strip protocol may want
// GRB or BGR. We resolve order at encode time so the upstream pipeline stays
// uniform (artnet → dmx_manager → encoder).
struct Reorder {
    uint8_t r, g, b, w;
};

// Per order, the source channel (0 R, 1 G, 2 B, 3 W) of each wire position,
// read off its name at compile time.
struct OrderSlots {
    uint8_t s[4];
};
constexpr OrderSlots order_slots_of(const char* name) {
    OrderSlots o{ { 0, 1, 2, 3 } };
    for (int k = 0; k < 4 && name[k]; ++k)
        o.s[k] = name[k] == 'R' ? 0 : name[k] == 'G' ? 1 : name[k] == 'B' ? 2 : 3;
    return o;
}
constexpr std::array<OrderSlots, static_cast<size_t>(ColorOrder::COUNT)> make_order_slots() {
    std::array<OrderSlots, static_cast<size_t>(ColorOrder::COUNT)> a{};
    for (size_t i = 0; i < a.size(); ++i)
        a[i] = order_slots_of(kColorOrderNames[i]);
    return a;
}
inline constexpr auto kOrderSlots = make_order_slots();
static_assert(kOrderSlots[static_cast<size_t>(ColorOrder::GRB)].s[0] == 1 &&
                  kOrderSlots[static_cast<size_t>(ColorOrder::WRGB)].s[0] == 3,
              "slots follow the names");

// The four bytes in wire order (a 3-byte protocol sends the first three).
inline Reorder apply_order(ColorOrder order, uint8_t r, uint8_t g, uint8_t b, uint8_t w) {
    const uint8_t src[4] = { r, g, b, w };
    const auto i         = static_cast<size_t>(order);
    if (i >= kOrderSlots.size()) return { r, g, b, w };
    const uint8_t* s = kOrderSlots[i].s;
    return { src[s[0]], src[s[1]], src[s[2]], src[s[3]] };
}

// Component `c` (0 R, 1 G, 2 B, 3 W) of the LED the walk is on: the gamma of the
// output, then the brightness and the white balance of the fixture.
inline uint8_t corrected(const ChannelDesc& desc, const Walk& walk, size_t c, uint8_t v) {
    if (desc.gamma) v = desc.gamma[v];
    return static_cast<uint8_t>((v * walk.gain(c)) >> 16);
}

// RGB source bytes of LED `led`, corrected, left in source order — clocked
// encoders assemble their own native wire order (APA102 BGR, LPD8806 GRB), so no
// colour-order remap here. Shared by encode_spi, the single-pass clocked sweep
// and the RibBit lines.
inline void transformed_rgb(const ChannelDesc& desc, Walk& walk, const uint8_t* pixels,
                            uint32_t led, uint8_t out3[3]) {
    const int32_t px = walk.pixel(led);
    if (px < 0) {
        out3[0] = out3[1] = out3[2] = 0;
        return;
    }
    const uint8_t* p = pixels + static_cast<size_t>(px) * 3;
    for (size_t c = 0; c < 3; ++c)
        out3[c] = corrected(desc, walk, c, p[c]);
}

// LED `led` as its corrected bytes in wire order. Shared by the per-channel NRZ
// encoder and the single-pass frame encoder so both emit identical streams.
inline void transformed_pixel_bytes(const ChannelDesc& desc, Walk& walk, const uint8_t* pixels,
                                    uint32_t led, uint8_t out_bytes[4]) {
    const size_t bytes_per_px = bytes_per_pixel(desc.protocol);
    const int32_t px          = walk.pixel(led);
    if (px < 0) {
        out_bytes[0] = out_bytes[1] = out_bytes[2] = out_bytes[3] = 0;
        return;
    }
    const uint8_t* p = pixels + static_cast<size_t>(px) * bytes_per_px;
    const uint8_t r  = corrected(desc, walk, 0, p[0]);
    const uint8_t g  = corrected(desc, walk, 1, p[1]);
    const uint8_t b  = corrected(desc, walk, 2, p[2]);
    const uint8_t w  = bytes_per_px == 4 ? corrected(desc, walk, 3, p[3]) : uint8_t{ 0 };

    const Reorder o = apply_order(desc.color_order, r, g, b, w);
    out_bytes[0]    = o.r;
    out_bytes[1]    = o.g;
    out_bytes[2]    = o.b;
    out_bytes[3]    = o.w;
}

size_t encode_nrz(const ChannelDesc& desc, const uint8_t* pixels, uint16_t* out_samples,
                  size_t out_samples_capacity);

}  // namespace pixfrog::led::detail
