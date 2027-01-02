// Host-side unit tests for led_protocols.
// Verify that timings derived from PCLK = 16 MHz match docs/PROTOCOLS.md
// and that encode_channel correctly OR-s into the destination buffer.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <vector>

#include "dmx512.h"
#include "led_protocols.h"
#include "whole_frame.h"

#include "encoder_nrz.h"

using namespace pixfrog::led;

static int g_pass = 0;
static int g_fail = 0;

#define EXPECT_EQ(a, b)                                                                            \
    do {                                                                                           \
        long long va = static_cast<long long>(a);                                                  \
        long long vb = static_cast<long long>(b);                                                  \
        if (va == vb) {                                                                            \
            g_pass++;                                                                              \
        } else {                                                                                   \
            g_fail++;                                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s != %s (%lld vs %lld)\n", __FILE__, __LINE__, #a,  \
                         #b, va, vb);                                                              \
        }                                                                                          \
    } while (0)

#define EXPECT_TRUE(a)                                                                             \
    do {                                                                                           \
        if (a) {                                                                                   \
            g_pass++;                                                                              \
        } else {                                                                                   \
            g_fail++;                                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #a);                      \
        }                                                                                          \
    } while (0)

// ── Timings ─────────────────────────────────────────────────────────────────

static void test_timing_ws2815() {
    const auto t = timing_for(Protocol::WS2815);
    EXPECT_EQ(t.samples_t0h, 5);
    EXPECT_EQ(t.samples_t1h, 15);
    EXPECT_EQ(t.samples_bit, 20);
    EXPECT_EQ(t.samples_reset, 4480);
}

static void test_timing_ws2812b() {
    const auto t = timing_for(Protocol::WS2812B);
    EXPECT_EQ(t.samples_t0h, 6);
    EXPECT_EQ(t.samples_t1h, 11);
    EXPECT_EQ(t.samples_bit, 20);
}

static void test_timing_apa102_clock() {
    // 4 MHz CLOCK → samples_per_clock = 4 at PCLK=16MHz.
    auto t = timing_for(Protocol::APA102, 4'000'000);
    EXPECT_EQ(t.samples_per_clock, 4);

    // 8 MHz CLOCK → samples_per_clock = 2.
    t = timing_for(Protocol::APA102, 8'000'000);
    EXPECT_EQ(t.samples_per_clock, 2);

    // 1 MHz CLOCK → samples_per_clock = 16.
    t = timing_for(Protocol::APA102, 1'000'000);
    EXPECT_EQ(t.samples_per_clock, 16);
}

// ── Bytes per pixel ─────────────────────────────────────────────────────────

static void test_bytes_per_pixel() {
    EXPECT_EQ(bytes_per_pixel(Protocol::WS2815), 3);
    EXPECT_EQ(bytes_per_pixel(Protocol::WS2812B), 3);
    EXPECT_EQ(bytes_per_pixel(Protocol::SK6812), 4);
    EXPECT_EQ(bytes_per_pixel(Protocol::WS2814), 4);
    EXPECT_EQ(bytes_per_pixel(Protocol::Off), 0);  // disabled → no bytes
}

// ── Off (disabled channel) ──────────────────────────────────────────────────

static void test_off_produces_nothing() {
    EXPECT_TRUE(is_off(Protocol::Off));
    EXPECT_TRUE(!is_off(Protocol::WS2815));

    ChannelDesc d{};
    d.protocol    = Protocol::Off;
    d.pixel_count = 144;  // stale pixel_count must be ignored when Off
    EXPECT_EQ(encoded_size_samples(d), 0);

    uint16_t out[8]     = { 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF };
    const uint8_t px[1] = { 0xAB };
    EXPECT_EQ(encode_channel(d, px, out, 8), 0);  // writes nothing
    EXPECT_EQ(out[0], 0xFFFF);                    // buffer untouched
}

// ── NRZ encoder: one pixel, verify exact bit layout ────────────────────────

static void test_nrz_one_pixel_ws2815() {
    ChannelDesc d{};
    d.protocol      = Protocol::WS2815;
    d.color_order   = ColorOrder::RGB;
    d.pixel_count   = 1;
    d.bus_bit_data  = 0;
    d.bus_bit_clock = 1;

    const uint8_t pixels[3] = { 0x80, 0x00, 0x00 };  // R=128, G=B=0
    const size_t cap        = encoded_size_samples(d);
    std::vector<uint16_t> out(cap, 0);
    const size_t written = encode_channel(d, pixels, out.data(), cap);

    EXPECT_EQ(written, cap);

    // R=0x80 = 0b10000000 → first bit '1', next 7 bits '0'
    // Each bit takes 20 samples (samples_bit). Bit '1' → 15 high, 5 low.
    // We check the first 20 samples (bit 7 of R).
    int high_count = 0;
    for (int i = 0; i < 20; ++i)
        high_count += (out[i] & 1) ? 1 : 0;
    EXPECT_EQ(high_count, 15);  // T1H = 15 samples

    // Bits 6..0 of R are '0' → 5 high, 15 low each.
    high_count = 0;
    for (int i = 20; i < 40; ++i)
        high_count += (out[i] & 1) ? 1 : 0;
    EXPECT_EQ(high_count, 5);  // T0H = 5 samples

    // CLOCK bit (bit 1) must stay 0 on all samples for 1-wire.
    for (size_t i = 0; i < cap; ++i)
        EXPECT_EQ(out[i] & 2, 0);
}

// ── Pixel gaps ───────────────────────────────────────────────────────────────

static void test_gap_helpers() {
    PixelGap g[kMaxPixelGaps] = { { 300, 2 }, { 0, 1 }, { 0, 0 }, { 301, 3 }, { 10, 0 } };
    EXPECT_EQ(normalize_gaps(g, kMaxPixelGaps), 2);  // sorted, 300+2 and 301+3 merged
    EXPECT_EQ(g[0].pos, 0);
    EXPECT_EQ(g[0].len, 1);
    EXPECT_EQ(g[1].pos, 300);
    EXPECT_EQ(g[1].len, 4);
    EXPECT_EQ(g[2].len, 0);
    EXPECT_EQ(gap_count(g, kMaxPixelGaps), 2);

    // 500 live pixels: head gap (1) + mid gap (4, starts inside) → 505 physical.
    EXPECT_EQ(physical_count(500, g, 2), 505);
    // 299 live: the mid gap would start at 300 = the end of the line → outside.
    EXPECT_EQ(physical_count(299, g, 2), 300);
    EXPECT_EQ(live_within(505, g, 2), 500);
    EXPECT_EQ(live_within(302, g, 2), 299);  // 300..301 dead of the first 302
    EXPECT_EQ(live_index(0, g, 2), -1);
    EXPECT_EQ(live_index(1, g, 2), 0);
    EXPECT_EQ(live_index(299, g, 2), 298);
    EXPECT_EQ(live_index(303, g, 2), -1);
    EXPECT_EQ(live_index(304, g, 2), 299);
    EXPECT_EQ(physical_count(7, g, 0), 7);  // no gap: identity
}

// Recover the bytes of physical pixel `pi` from a single-channel NRZ stream
// (bit 0 of the bus, WS2815 timing: '1' = 15 high samples, '0' = 5).
static void nrz_pixel_bytes(const std::vector<uint16_t>& s, size_t pi, uint8_t out[3]) {
    for (size_t b = 0; b < 3; ++b) {
        uint8_t v = 0;
        for (size_t bit = 0; bit < 8; ++bit) {
            const size_t base = ((pi * 3 + b) * 8 + bit) * 20;
            int high          = 0;
            for (size_t k = 0; k < 20; ++k)
                high += s[base + k] & 1;
            v = static_cast<uint8_t>((v << 1) | (high > 10 ? 1 : 0));
        }
        out[b] = v;
    }
}

// A fixture: `len` LEDs from `pos` (0-based).
static Fixture bar(int pos, int len, bool reversed = false, int grouping = 1) {
    return Fixture{ static_cast<uint16_t>(pos),
                    static_cast<uint16_t>(len),
                    255,
                    { 255, 255, 255 },
                    static_cast<uint8_t>(grouping),
                    0,
                    0,
                    reversed };
}
template <size_t N> static void give(ChannelDesc& d, const Fixture (&f)[N]) {
    d.fixtures      = f;
    d.fixture_count = N;
}

static void test_nrz_gaps_and_reversed() {
    const PixelGap gaps[1] = { { 1, 1 } };  // physical LED 2 is dead
    ChannelDesc d{};
    d.protocol            = Protocol::WS2815;
    d.color_order         = ColorOrder::RGB;
    d.pixel_count         = 3;  // physical: live, dead, live
    d.gaps                = gaps;
    d.gap_count           = 1;
    const Fixture there[] = { bar(0, 3) };
    give(d, there);
    const uint8_t live[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
    const size_t cap      = encoded_size_samples(d);
    std::vector<uint16_t> out(cap, 0);
    encode_channel(d, live, out.data(), cap);
    uint8_t px[3];
    nrz_pixel_bytes(out, 0, px);
    EXPECT_EQ(px[0], 0x11);
    nrz_pixel_bytes(out, 1, px);
    EXPECT_EQ(px[0] | px[1] | px[2], 0);  // the gap is black
    nrz_pixel_bytes(out, 2, px);
    EXPECT_EQ(px[2], 0x66);

    // Mounted the other way round: the live pixels turn, the gap stays where it is wired.
    const Fixture back[] = { bar(0, 3, true) };
    give(d, back);
    std::fill(out.begin(), out.end(), 0);
    encode_channel(d, live, out.data(), cap);
    nrz_pixel_bytes(out, 0, px);
    EXPECT_EQ(px[0], 0x44);
    nrz_pixel_bytes(out, 1, px);
    EXPECT_EQ(px[0] | px[1] | px[2], 0);
    nrz_pixel_bytes(out, 2, px);
    EXPECT_EQ(px[0], 0x11);
}

// ── Fixtures: which pixel each LED shows ────────────────────────────────────

// Walk against the same rules written the long way: the live LEDs of each
// fixture listed, turned round, cut into groups.
static std::vector<int32_t> by_hand(const ChannelDesc& d) {
    std::vector<int32_t> shows(d.pixel_count, -1);
    int32_t first = 0;
    for (size_t k = 0; k < d.fixture_count; ++k) {
        const Fixture& f = d.fixtures[k];
        std::vector<size_t> live;
        for (size_t p = f.pos; p < size_t{ f.pos } + f.len && p < shows.size(); ++p) {
            bool dead = false;
            for (size_t g = 0; g < d.gap_count; ++g)
                dead |= p >= d.gaps[g].pos && p < size_t{ d.gaps[g].pos } + d.gaps[g].len;
            if (!dead) live.push_back(p);
        }
        if (f.reversed) std::reverse(live.begin(), live.end());
        for (size_t i = 0; i < live.size(); ++i)
            shows[live[i]] = first + static_cast<int32_t>(i / f.grouping);
        first += static_cast<int32_t>(
            fixture_pixels(static_cast<uint32_t>(live.size()), f.grouping));
    }
    return shows;
}

static void test_walk_follows_the_fixtures() {
    ChannelDesc d{};
    d.protocol    = Protocol::WS2815;
    d.pixel_count = 12;
    // Two bars, the second backwards and two LEDs a pixel, a LED of neither between.
    const Fixture two[] = { bar(0, 5), bar(6, 5, true, 2) };
    give(d, two);
    const int32_t want[12] = { 0, 1, 2, 3, 4, -1, 7, 6, 6, 5, 5, -1 };
    Walk w(d);
    for (uint32_t p = 0; p < 12; ++p)
        EXPECT_EQ(w.pixel(p), want[p]);

    // Without fixtures, a plain strip.
    d.fixtures = nullptr;
    Walk plain(d);
    EXPECT_EQ(plain.pixel(0), 0);
    EXPECT_EQ(plain.pixel(11), 11);

    // Any list, with dead LEDs anywhere and a wire cut anywhere.
    uint32_t seed    = 7;
    const auto up_to = [&](uint32_t n) {
        seed = seed * 1103515245u + 12345u;
        return (seed >> 8) % n;
    };
    bool same = true;
    for (int round = 0; round < 2000; ++round) {
        Fixture f[kMaxFixtures]{};
        size_t n = 0;
        for (uint32_t at = up_to(4); n < kMaxFixtures && at < 300; ++n) {
            const uint32_t len  = 1 + up_to(n & 1 ? 40 : 4);
            f[n]                = bar(static_cast<int>(at), static_cast<int>(len), up_to(2) != 0,
                                      static_cast<int>(1 + up_to(kMaxGrouping)));
            at                 += len + (up_to(3) ? 0 : up_to(9));
        }
        PixelGap g[kMaxPixelGaps]{};
        for (size_t i = up_to(kMaxPixelGaps + 1); i-- > 0;)
            g[i] = { static_cast<uint16_t>(up_to(300)), static_cast<uint16_t>(1 + up_to(30)) };
        d.gap_count     = static_cast<uint8_t>(normalize_gaps(g, kMaxPixelGaps));
        d.gaps          = g;
        d.fixtures      = f;
        d.fixture_count = static_cast<uint8_t>(n);
        d.pixel_count   = static_cast<uint16_t>(1 + up_to(340));
        const auto hand = by_hand(d);
        Walk walk(d);
        for (uint32_t p = 0; p < d.pixel_count; ++p)
            same = same && walk.pixel(p) == hand[p];
    }
    EXPECT_TRUE(same);

    // Nothing past the end of a buffer, whatever it is told.
    const Fixture wild[] = { bar(0, 65535), bar(3, 65535, true), bar(65535, 65535, true, 0) };
    give(d, wild);
    d.gap_count   = 0;
    d.pixel_count = 65535;
    Walk far(d);
    bool inside = true;
    for (uint32_t p = 0; p < 65535; ++p)
        inside = inside && far.pixel(p) < static_cast<int32_t>(kMaxPixelsPerChannel);
    EXPECT_TRUE(inside);
}

// Each has its brightness and its white balance, 0 and 255 being exact.
static void test_each_fixture_has_its_gains() {
    Fixture f[]     = { bar(0, 1), bar(1, 1), bar(2, 1), bar(3, 1) };
    f[1].wb[1]      = 127;  // half the green
    f[2].brightness = 127;
    f[2].wb[2]      = 0;
    f[3].brightness = 0;
    ChannelDesc d{};
    d.protocol    = Protocol::SK6812;
    d.color_order = ColorOrder::RGBW;
    d.pixel_count = 4;
    give(d, f);
    uint8_t px[16], out[4];
    std::memset(px, 255, sizeof(px));
    const uint8_t want[4][4] = {
        { 255, 255, 255, 255 }, { 255, 127, 255, 255 }, { 127, 127, 0, 127 }, { 0, 0, 0, 0 }
    };
    Walk w(d);
    for (uint32_t p = 0; p < 4; ++p) {
        detail::transformed_pixel_bytes(d, w, px, p, out);
        for (int k = 0; k < 4; ++k)
            EXPECT_EQ(out[k], want[p][k]);
    }
}

// ── NRZ encoder: OR-into-buffer must preserve other channels' bits ─────────

static void test_nrz_or_into_buffer() {
    ChannelDesc d{};
    d.protocol      = Protocol::WS2815;
    d.color_order   = ColorOrder::RGB;
    d.pixel_count   = 1;
    d.bus_bit_data  = 4;  // some other channel
    d.bus_bit_clock = 5;

    const uint8_t pixels[3] = { 0xFF, 0xFF, 0xFF };
    const size_t cap        = encoded_size_samples(d);
    std::vector<uint16_t> out(cap, 0);

    // Pre-fill some bits owned by "another channel" (bits 0, 2, 14).
    const uint16_t foreign_mask = (1u << 0) | (1u << 2) | (1u << 14);
    for (auto& s : out)
        s = foreign_mask;

    encode_channel(d, pixels, out.data(), cap);

    // All samples must still have the foreign bits set (OR-only semantics).
    for (size_t i = 0; i < cap; ++i) {
        EXPECT_TRUE((out[i] & foreign_mask) == foreign_mask);
    }
}

// ── Clock floor vs frame cap ────────────────────────────────────────────────

// kMinClockHz exists so a slow clocked channel cannot inflate its frame past
// kMaxSamplesPerFrame — the output backend refuses such a frame and the channel
// goes dark, which is a rotten failure mode for a config value. Pin the two
// together: whichever moves, this catches it.
static void test_min_clock_fits_frame_cap() {
    const Protocol clocked[] = { Protocol::APA102, Protocol::SK9822, Protocol::LPD8806 };
    for (Protocol p : clocked) {
        ChannelDesc d{};
        d.protocol      = p;
        d.color_order   = ColorOrder::BGR;
        d.pixel_count   = static_cast<uint16_t>(kMaxPixelsPerChannel);
        d.bus_bit_data  = 0;
        d.bus_bit_clock = 1;
        d.clock_hz      = kMinClockHz;
        EXPECT_TRUE(encoded_size_samples(d) <= kMaxSamplesPerFrame);
    }

    // The floor sits above the true breaking point (~410 kHz for APA102 at
    // 1024 px) on purpose, for margin and a round number. It must stay at or
    // below the slowest rate the menu offers, though, or the UI would present a
    // clock the config layer then refuses.
    EXPECT_TRUE(kMinClockHz <= 1'000'000);
    EXPECT_TRUE(kMinClockHz < kMaxClockHz);
}

// ── SPI encoder size ────────────────────────────────────────────────────────

static void test_spi_size() {
    ChannelDesc d{};
    d.protocol      = Protocol::APA102;
    d.color_order   = ColorOrder::BGR;
    d.pixel_count   = 16;
    d.bus_bit_data  = 2;
    d.bus_bit_clock = 3;
    d.clock_hz      = 4'000'000;

    const size_t sz = encoded_size_samples(d);
    // start(4) + 16 pixels × 4 bytes + end(2) = 70 bytes → 560 bits → ×4 samples = 2240
    EXPECT_EQ(sz, 70 * 8 * 4);
}

// ── Perf: WS2815 1024 px must encode ≤ 20 ms on a reference CI runner ──────
//
// 20 ms is the budget for a single frame at ~50 Hz target on the ESP32-P4
// (the actual hardware runs at 360 MHz; a typical CI runner at 2-4 GHz
// will be 5-10× faster, so this is a generous ceiling that still catches
// regressions where the encoder accidentally becomes O(n^2) or similar).

static void test_perf_encode_ws2815_1024() {
    ChannelDesc d{};
    d.protocol      = Protocol::WS2815;
    d.color_order   = ColorOrder::GRB;
    d.pixel_count   = 1024;
    d.bus_bit_data  = 0;
    d.bus_bit_clock = 1;

    std::vector<uint8_t> pixels(1024 * 3, 0xAA);
    const size_t cap = encoded_size_samples(d);
    std::vector<uint16_t> samples(cap, 0);

    constexpr int kReps = 10;
    auto t0             = std::chrono::high_resolution_clock::now();
    for (int i = 0; i < kReps; ++i) {
        std::fill(samples.begin(), samples.end(), uint16_t{ 0 });
        encode_channel(d, pixels.data(), samples.data(), cap);
    }
    auto t1 = std::chrono::high_resolution_clock::now();

    const double per_ms = std::chrono::duration<double, std::milli>(t1 - t0).count() / kReps;
    std::printf("perf: encode WS2815 1024 px (incl. zero-fill) = %.3f ms/call\n", per_ms);

    if (per_ms < 20.0)
        g_pass++;
    else {
        g_fail++;
        std::fprintf(stderr, "FAIL perf: %.3f ms >= 20 ms\n", per_ms);
    }
}

// ── FrameEncoder: the blocks must equal the outputs encoded one by one ──

static uint32_t g_rng = 0x12345678u;
static uint32_t rnd() {
    g_rng = g_rng * 1664525u + 1013904223u;
    return g_rng >> 8;
}

// Reference = zeroed buffer + encode_channel per channel (the documented OR
// semantics).
static void check_frame_equivalence(const std::vector<ChannelDesc>& descs,
                                    const std::vector<std::vector<uint8_t>>& px, int src_line) {
    size_t frame_len = 0;
    for (const auto& d : descs)
        frame_len = std::max(frame_len, encoded_size_samples(d));
    const size_t cap = frame_len + 97;  // at rest past the longest

    std::vector<uint16_t> ref(cap, 0);
    std::vector<const uint8_t*> ptrs;
    for (size_t i = 0; i < descs.size(); ++i) {
        ptrs.push_back(px[i].data());
        if (!is_off(descs[i].protocol)) encode_channel(descs[i], px[i].data(), ref.data(), cap);
    }
    const std::vector<uint16_t> got = whole_frame(descs, ptrs, cap);
    EXPECT_EQ(got.size(), cap);
    size_t mismatches = 0;
    for (size_t i = 0; i < got.size(); ++i) {
        if (got[i] == ref[i]) continue;
        if (mismatches++ < 4)
            std::fprintf(stderr, "  (case line %d) sample %zu: got 0x%04X want 0x%04X\n", src_line,
                         i, got[i], ref[i]);
    }
    EXPECT_EQ(mismatches, 0);
}

static ChannelDesc make_desc(size_t ch, Protocol p, uint16_t pixels) {
    ChannelDesc d{};
    d.protocol      = p;
    d.color_order   = is_rgbw(p) ? ColorOrder::GRBW : ColorOrder::GRB;
    d.pixel_count   = pixels;
    d.bus_bit_data  = static_cast<uint8_t>(ch * 2);
    d.bus_bit_clock = static_cast<uint8_t>(ch * 2 + 1);
    d.clock_hz      = 4'000'000;
    return d;
}

static std::vector<uint8_t> random_pixels(const ChannelDesc& d) {
    std::vector<uint8_t> px(static_cast<size_t>(d.pixel_count) * bytes_per_pixel(d.protocol) + 1);
    for (auto& b : px)
        b = static_cast<uint8_t>(rnd());
    return px;
}

static void test_frame_single_channel() {
    std::vector<ChannelDesc> descs{ make_desc(0, Protocol::WS2815, 37) };
    std::vector<std::vector<uint8_t>> px{ random_pixels(descs[0]) };
    check_frame_equivalence(descs, px, __LINE__);
}

static void test_frame_homogeneous_8ch() {
    std::vector<ChannelDesc> descs;
    std::vector<std::vector<uint8_t>> px;
    for (size_t ch = 0; ch < 8; ++ch) {
        descs.push_back(make_desc(ch, Protocol::WS2812B, 512));
        px.push_back(random_pixels(descs.back()));
    }
    check_frame_equivalence(descs, px, __LINE__);
}

static void test_frame_mixed_t0h_and_lengths() {
    // Same samples_bit (20), different T0H/T1H, ragged lengths → dropout path.
    std::vector<ChannelDesc> descs{
        make_desc(0, Protocol::WS2815, 512), make_desc(1, Protocol::WS2812B, 300),
        make_desc(2, Protocol::WS2811, 1),   make_desc(3, Protocol::WS2814, 64),
        make_desc(4, Protocol::WS2815, 7),
    };
    static const Fixture back[] = { bar(0, 512, true) }, trio[] = { bar(0, 64, false, 3) };
    static Fixture dim[] = { bar(0, 300) };
    dim[0].brightness    = 128;
    give(descs[0], back);
    give(descs[1], dim);
    give(descs[3], trio);
    std::vector<std::vector<uint8_t>> px;
    for (const auto& d : descs)
        px.push_back(random_pixels(d));
    check_frame_equivalence(descs, px, __LINE__);
}

// Gaps go through the same per-pixel transform in both encoders; this pins the
// single-pass sweeps (NRZ and clocked) to the per-channel reference with gaps,
// grouping and direction combined.
static void test_frame_with_gaps() {
    static const PixelGap g0[2] = { { 0, 1 }, { 100, 3 } };
    static const PixelGap g1[1] = { { 50, 2 } };
    std::vector<ChannelDesc> descs{ make_desc(0, Protocol::WS2815, 300),
                                    make_desc(1, Protocol::APA102, 120),
                                    make_desc(2, Protocol::SK6812, 90) };
    descs[0].gaps                 = g0;
    descs[0].gap_count            = 2;
    descs[1].gaps                 = g1;
    descs[1].gap_count            = 1;
    descs[2].gaps                 = g1;
    descs[2].gap_count            = 1;
    static const Fixture halves[] = { bar(0, 150, true), bar(150, 140, false, 4) };
    static const Fixture pairs[]  = { bar(0, 90, false, 2) };
    give(descs[0], halves);
    give(descs[2], pairs);
    std::vector<std::vector<uint8_t>> px;
    for (const auto& d : descs)
        px.push_back(random_pixels(d));
    check_frame_equivalence(descs, px, __LINE__);
}

static void test_frame_two_groups_sk6812() {
    // 19 samples a bit: its bytes fall across the blocks, the others' never do.
    std::vector<ChannelDesc> descs{
        make_desc(0, Protocol::SK6812, 200),
        make_desc(1, Protocol::WS2815, 150),
        make_desc(2, Protocol::SK6812, 33),
        make_desc(3, Protocol::WS2812B, 400),
    };
    std::vector<std::vector<uint8_t>> px;
    for (const auto& d : descs)
        px.push_back(random_pixels(d));
    check_frame_equivalence(descs, px, __LINE__);
}

static void test_frame_full_mix() {
    // NRZ + clocked + Off + zero-length on one bus.
    std::vector<ChannelDesc> descs{
        make_desc(0, Protocol::WS2815, 256), make_desc(1, Protocol::APA102, 100),
        make_desc(2, Protocol::SK9822, 300), make_desc(3, Protocol::Off, 99),
        make_desc(4, Protocol::SK6812, 80),  make_desc(5, Protocol::LPD8806, 50),
        make_desc(6, Protocol::WS2812B, 0),  make_desc(7, Protocol::WS2811, 1024),
    };
    std::vector<std::vector<uint8_t>> px;
    for (const auto& d : descs)
        px.push_back(random_pixels(d));
    check_frame_equivalence(descs, px, __LINE__);
}

static void test_frame_fuzz() {
    const Protocol protos[] = { Protocol::Off,    Protocol::WS2815,  Protocol::WS2812B,
                                Protocol::WS2811, Protocol::SK6812,  Protocol::WS2814,
                                Protocol::APA102, Protocol::LPD8806, Protocol::SK9822 };
    for (int iter = 0; iter < 25; ++iter) {
        std::vector<ChannelDesc> descs;
        std::vector<std::vector<uint8_t>> px;
        std::deque<std::array<Fixture, kMaxFixtures>> lists;  // what the descs point into
        for (size_t ch = 0; ch < 8; ++ch) {
            ChannelDesc d = make_desc(ch, protos[rnd() % 9], static_cast<uint16_t>(rnd() % 600));
            lists.emplace_back();
            for (uint32_t at = 0; at < d.pixel_count && d.fixture_count < kMaxFixtures;) {
                Fixture& f = lists.back()[d.fixture_count++];
                f = bar(static_cast<int>(at), static_cast<int>(1 + rnd() % 200), (rnd() & 1) != 0,
                        static_cast<int>(1 + rnd() % 8));
                f.brightness     = static_cast<uint8_t>(rnd());
                f.wb[rnd() % 3]  = static_cast<uint8_t>(rnd());
                at              += f.len + rnd() % 3;
            }
            if (rnd() % 4) d.fixtures = lists.back().data();  // or a plain strip
            const auto co_count = static_cast<uint8_t>(ColorOrder::COUNT);
            d.color_order       = static_cast<ColorOrder>(rnd() % co_count);
            descs.push_back(d);
            px.push_back(random_pixels(d));
        }
        check_frame_equivalence(descs, px, __LINE__);
    }
}

static void test_frame_nrz_with_clocked() {
    // Two timings of NRZ and the clocked strips, with ragged lengths: each ends
    // before the others.
    std::vector<ChannelDesc> descs{
        make_desc(0, Protocol::WS2815, 512),  make_desc(1, Protocol::WS2812B, 400),
        make_desc(2, Protocol::APA102, 200),  make_desc(3, Protocol::WS2811, 256),
        make_desc(4, Protocol::SK9822, 150),  make_desc(5, Protocol::LPD8806, 90),
        make_desc(6, Protocol::LPD8806, 300), make_desc(7, Protocol::WS2814, 120),
    };
    static Fixture dimmed[] = { bar(0, 1024) };
    dimmed[0].brightness    = 200;
    for (auto& d : descs)
        give(d, dimmed);
    std::vector<std::vector<uint8_t>> px;
    for (const auto& d : descs)
        px.push_back(random_pixels(d));
    check_frame_equivalence(descs, px, __LINE__);

    std::vector<ChannelDesc> descs2{
        make_desc(0, Protocol::WS2815, 300),
        make_desc(1, Protocol::WS2815, 300),
        make_desc(2, Protocol::APA102, 120),
        make_desc(3, Protocol::LPD8806, 64),
    };
    std::vector<std::vector<uint8_t>> px2;
    for (const auto& d : descs2)
        px2.push_back(random_pixels(d));
    check_frame_equivalence(descs2, px2, __LINE__);
}

// Every clock a strip may have: bytes of 16 to 256 samples, so across the blocks
// for some, alone on the bus or not.
static void test_frame_every_clock() {
    for (uint32_t spc = 2; spc <= kPclkHz / kMinClockHz; spc += 2) {
        std::vector<ChannelDesc> descs{ make_desc(0, Protocol::APA102, 150),
                                        make_desc(1, Protocol::LPD8806, 77) };
        descs[0].clock_hz = kPclkHz / spc;
        EXPECT_EQ(timing_for(Protocol::APA102, descs[0].clock_hz).samples_per_clock, spc);
        std::vector<std::vector<uint8_t>> px{ random_pixels(descs[0]), random_pixels(descs[1]) };
        check_frame_equivalence(descs, px, __LINE__);
        // One clock for both, as on a V2 shield.
        descs[1].clock_hz      = descs[0].clock_hz;
        descs[1].bus_bit_clock = descs[0].bus_bit_clock;
        check_frame_equivalence(descs, px, __LINE__);
        descs.push_back(make_desc(2, Protocol::SK6812, 300));
        px.push_back(random_pixels(descs.back()));
        check_frame_equivalence(descs, px, __LINE__);
    }
}

static void test_frame_of_nothing() {
    const std::vector<ChannelDesc> descs{ make_desc(0, Protocol::Off, 10),
                                          make_desc(1, Protocol::WS2815, 0),
                                          make_desc(2, Protocol::WS2815, 9) };
    const uint8_t px[30] = { 255 };
    const auto got       = whole_frame(descs, { px, px, nullptr }, 4000);
    EXPECT_EQ(std::count(got.begin(), got.end(), 0), 4000);
}

// ── DMX512 ──────────────────────────────────────────────────────────────────

// Each port read back as a receiver would, a bit a sample, the cable at the opposite
// of what the peripheral is given.
static void test_dmx512_packet() {
    static uint8_t slots[8][dmx512::kSlots];
    const uint8_t* ports[8];
    for (size_t p = 0; p < 8; ++p) {
        ports[p] = slots[p];
        for (size_t s = 0; s < dmx512::kSlots; ++s)
            slots[p][s] = static_cast<uint8_t>(s * (2 * p + 1) + 31 * p);
    }
    ports[6]           = nullptr;  // not a port: never read
    const uint8_t mask = 0xBF;
    std::vector<uint8_t> out(dmx512::kSamples + 1, 0xA5);
    dmx512::encode(ports, mask, out.data());
    EXPECT_EQ(out.back(), 0xA5);
    for (size_t p = 0; p < 8; ++p) {
        const auto cable = [&](size_t i) { return !((out[i] >> p) & 1); };
        if (p == 6) {  // at rest
            for (size_t i = 0; i < dmx512::kSamples; ++i)
                EXPECT_TRUE(cable(i));
            continue;
        }
        size_t i = 0;
        while (i < dmx512::kSamples && !cable(i))
            ++i;
        EXPECT_EQ(i, dmx512::kBreak);
        while (cable(i))
            ++i;
        EXPECT_EQ(i, dmx512::kBreak + dmx512::kMark);
        for (size_t c = 0; c <= dmx512::kSlots; ++c, i += dmx512::kCharBits) {
            uint8_t b = 0;
            for (size_t k = 0; k < 8; ++k)
                b = static_cast<uint8_t>(b | cable(i + 1 + k) << k);
            EXPECT_TRUE(!cable(i) && cable(i + 9) && cable(i + 10));
            EXPECT_EQ(b, c ? slots[p][c - 1] : 0);
        }
        EXPECT_EQ(i, dmx512::kSamples);
    }
}

static void test_dmx512_is_no_strip() {
    EXPECT_TRUE(!has_leds(Protocol::DMX512) && !is_off(Protocol::DMX512));
    EXPECT_EQ(bytes_per_pixel(Protocol::DMX512), 0u);
    EXPECT_EQ(encoded_size_samples(make_desc(0, Protocol::DMX512, 170)), 0u);
    EXPECT_TRUE(offered(Protocol::DMX512, true) && !offered(Protocol::DMX512, false));
    EXPECT_EQ(protocol_from_name("dmx512", true), 9);
    EXPECT_EQ(protocol_from_name("DMX512", false), -1);
    EXPECT_TRUE(step_protocol(Protocol::LPD8806, 1, true) == Protocol::DMX512);
    EXPECT_TRUE(step_protocol(Protocol::DMX512, 1, true) == Protocol::RibBit);
    EXPECT_TRUE(step_protocol(Protocol::LPD8806, 1, false) == Protocol::LPD8806);
    const std::vector<ChannelDesc> descs{ make_desc(0, Protocol::DMX512, 170),
                                          make_desc(1, Protocol::WS2815, 3) };
    const std::vector<std::vector<uint8_t>> px{ std::vector<uint8_t>(512, 255),
                                                random_pixels(descs[1]) };
    check_frame_equivalence(descs, px, __LINE__);
}

// ── Perf: 8 × WS2815 512 px single-pass must beat the 60 FPS CPU budget ─────
//
// Same generous-ceiling logic as test_perf_encode_ws2815_1024: a CI runner is
// 5-10× an ESP32-P4 core, so 8 ms here ≈ comfortably under 16.7 ms on target.

static void test_perf_frame_8x512() {
    std::vector<ChannelDesc> descs;
    std::vector<std::vector<uint8_t>> px;
    std::vector<const uint8_t*> ptrs;
    for (size_t ch = 0; ch < 8; ++ch) {
        descs.push_back(make_desc(ch, Protocol::WS2815, 512));
        px.push_back(random_pixels(descs.back()));
    }
    for (const auto& p : px)
        ptrs.push_back(p.data());

    size_t blocks = 0;
    for (const auto& d : descs)
        blocks = std::max(blocks, encoded_size_samples(d) / FrameEncoder::kBlockSamples + 1);
    static FrameEncoder encoder;
    static uint32_t block[FrameEncoder::kBlockSamples / 2];

    constexpr int kReps = 20;
    auto t0             = std::chrono::high_resolution_clock::now();
    for (int i = 0; i < kReps; ++i) {
        encoder.begin(descs.data(), ptrs.data(), descs.size());
        for (size_t k = 0; k < blocks; ++k)
            encoder.block(block);
    }
    auto t1 = std::chrono::high_resolution_clock::now();

    const double per_ms = std::chrono::duration<double, std::milli>(t1 - t0).count() / kReps;
    std::printf("perf: a frame of 8×WS2815 512 px = %.3f ms/call\n", per_ms);

    if (per_ms < 8.0)
        g_pass++;
    else {
        g_fail++;
        std::fprintf(stderr, "FAIL perf: a frame in %.3f ms >= 8 ms\n", per_ms);
    }
}

// ── Gamma ───────────────────────────────────────────────────────────────────

static void test_gamma_table() {
    uint8_t t[256];
    build_gamma(t, 10);
    bool same = true;
    for (int i = 0; i < 256; ++i)
        same = same && t[i] == i;
    EXPECT_TRUE(same);
    build_gamma(t, 22);
    EXPECT_EQ(t[0], 0);
    EXPECT_EQ(t[255], 255);  // endpoints exact
    // mid-grey 128 → (128/255)^2.2*255 ≈ 56
    EXPECT_TRUE(t[128] >= 54 && t[128] <= 58);
    bool up = true;
    for (int i = 1; i < 256; ++i)
        up = up && t[i] >= t[i - 1];
    EXPECT_TRUE(up);
}

// The gamma on what is asked, then the brightness and the balance.
static void test_gamma_comes_before_the_gains() {
    uint8_t t[256];
    build_gamma(t, 22);
    Fixture half[]     = { bar(0, 1) };
    half[0].brightness = 127;
    ChannelDesc d{};
    d.protocol          = Protocol::WS2815;
    d.color_order       = ColorOrder::RGB;
    d.pixel_count       = 1;
    d.gamma             = t;
    const uint8_t px[3] = { 128, 255, 0 };
    uint8_t out[4];
    Walk plain(d);
    detail::transformed_pixel_bytes(d, plain, px, 0, out);
    EXPECT_EQ(out[0], t[128]);
    give(d, half);
    Walk w(d);
    detail::transformed_pixel_bytes(d, w, px, 0, out);
    EXPECT_EQ(out[0], t[128] / 2);
    EXPECT_EQ(out[1], 127);
    EXPECT_EQ(out[2], 0);
}

// Every order puts R, G, B, W on the wire in the order its name spells; a
// 3-letter order on an RGBW strip sends W last. Stored values 6/7 stay RGBW/GRBW.
static void test_color_orders_follow_their_names() {
    EXPECT_EQ(static_cast<int>(ColorOrder::RGBW), 6);
    EXPECT_EQ(static_cast<int>(ColorOrder::GRBW), 7);
    EXPECT_EQ(static_cast<int>(ColorOrder::COUNT), 18);
    const uint8_t px[4] = { 0x11, 0x22, 0x33, 0x44 };  // R G B W
    for (size_t i = 0; i < static_cast<size_t>(ColorOrder::COUNT); ++i) {
        const char* name = kColorOrderNames[i];
        ChannelDesc d{};
        d.protocol    = Protocol::SK6812;
        d.color_order = static_cast<ColorOrder>(i);
        d.pixel_count = 1;
        uint8_t out[4];
        Walk w(d);
        detail::transformed_pixel_bytes(d, w, px, 0, out);
        const char letters[] = "RGBW";
        for (int k = 0; k < 4; ++k) {
            const char want = k < static_cast<int>(std::strlen(name)) ? name[k] : 'W';
            EXPECT_EQ(out[k], px[std::strchr(letters, want) - letters]);
        }
        for (size_t j = 0; j < i; ++j)
            EXPECT_TRUE(std::strcmp(kColorOrderNames[j], name) != 0);
        // An RGBW order has W first or last; the RGB ones come before them.
        const bool four = std::strlen(name) == 4;
        EXPECT_EQ(four, i >= static_cast<size_t>(kFirstRgbwOrder));
        if (four) EXPECT_TRUE(name[0] == 'W' || name[3] == 'W');
    }
    EXPECT_TRUE(std::strcmp(color_order_name(ColorOrder::WRGB), "WRGB") == 0);
    EXPECT_TRUE(std::strcmp(color_order_name(ColorOrder::COUNT), "?") == 0);
}

// An order keeps to the family of its protocol: a 3-channel strip drops W, an
// RGBW one takes W last after an RGB order; Off keeps whatever it held.
static void test_order_for_protocol() {
    using O = ColorOrder;
    EXPECT_TRUE(order_for_protocol(Protocol::WS2815, O::WRGB) == O::RGB);
    EXPECT_TRUE(order_for_protocol(Protocol::WS2815, O::GRBW) == O::GRB);
    EXPECT_TRUE(order_for_protocol(Protocol::APA102, O::WBGR) == O::BGR);
    EXPECT_TRUE(order_for_protocol(Protocol::WS2815, O::BRG) == O::BRG);
    EXPECT_TRUE(order_for_protocol(Protocol::SK6812, O::GRB) == O::GRBW);
    EXPECT_TRUE(order_for_protocol(Protocol::WS2814, O::GBR) == O::GBRW);
    EXPECT_TRUE(order_for_protocol(Protocol::WS2814, O::WRGB) == O::WRGB);
    EXPECT_TRUE(order_for_protocol(Protocol::Off, O::WRGB) == O::WRGB);
    EXPECT_TRUE(order_for_protocol(Protocol::WS2815, O::COUNT) == O::COUNT);
    // Every order lands in its protocol's family and keeps its colour letters.
    for (size_t i = 0; i < static_cast<size_t>(O::COUNT); ++i)
        for (uint8_t p = 1; p < static_cast<uint8_t>(Protocol::COUNT); ++p) {
            const auto proto = static_cast<Protocol>(p);
            if (!has_leds(proto)) continue;
            const O o = order_for_protocol(proto, static_cast<O>(i));
            EXPECT_EQ(order_has_white(o), is_rgbw(proto));
            const char* a = kColorOrderNames[i];
            const char* b = color_order_name(o);
            for (const char* c = "RGB"; *c; ++c)
                EXPECT_EQ(std::strchr(a, *c) - a - (a[0] == 'W'),
                          std::strchr(b, *c) - b - (b[0] == 'W'));
        }
}

int main() {
    test_order_for_protocol();
    test_timing_ws2815();
    test_color_orders_follow_their_names();
    test_timing_ws2812b();
    test_timing_apa102_clock();
    test_bytes_per_pixel();
    test_off_produces_nothing();
    test_nrz_one_pixel_ws2815();
    test_nrz_or_into_buffer();
    test_gap_helpers();
    test_nrz_gaps_and_reversed();
    test_walk_follows_the_fixtures();
    test_each_fixture_has_its_gains();
    test_frame_with_gaps();
    test_spi_size();
    test_perf_encode_ws2815_1024();
    test_frame_single_channel();
    test_frame_homogeneous_8ch();
    test_frame_mixed_t0h_and_lengths();
    test_frame_two_groups_sk6812();
    test_frame_full_mix();
    test_frame_fuzz();
    test_frame_nrz_with_clocked();
    test_frame_every_clock();
    test_frame_of_nothing();
    test_dmx512_packet();
    test_dmx512_is_no_strip();
    test_perf_frame_8x512();
    test_gamma_table();
    test_gamma_comes_before_the_gains();
    test_min_clock_fits_frame_cap();

    std::printf("PASS=%d FAIL=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
