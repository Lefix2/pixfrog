// Host-side unit tests for dmx_manager::logic.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "dmx_logic.h"
#include "stage_logic.h"

using namespace pixfrog;
using namespace pixfrog::dmx::logic;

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

// The generators are exercised in their own speed units, through the v3 scene
// record that carried a look before the effect bank.
static void fill_scene_pattern(uint8_t* dst, size_t cap, uint16_t n, uint8_t bpp,
                               const config::SceneV3& s, uint64_t t) {
    config::Effect e = config::effect_from_scene_v3(s);
    fill_generator(dst, cap, n, bpp, e.generator, effect_palette(e), s.speed, s.param, t);
}

static void fill_scene_on_channel(uint8_t* dst, size_t cap, const config::ChannelConfig& cc,
                                  uint8_t bpp, const config::SceneV3& s, uint64_t t) {
    fill_on_channel(dst, cap, cc, bpp, s.fixture_mode, [&](uint8_t* d, size_t c, uint16_t n) {
        fill_scene_pattern(d, c, n, bpp, s, t);
    });
}

// A v3 scene along a group's strip: its look, with its packed mode byte.
static uint32_t render_group_strip(uint8_t* strip, size_t cap, const uint16_t* lens, size_t n,
                                   const config::SceneV3& s, uint64_t t) {
    return render_group_strip(strip, cap, lens, n, config::effect_from_scene_v3(s), s.fixture_mode,
                              t);
}

// ── Sizing helpers ──────────────────────────────────────────────────────────

static void test_total_bytes_rgb() {
    config::ChannelConfig cc{};
    cc.protocol = led::Protocol::WS2815;
    config::set_one_fixture(cc, 100);
    EXPECT_EQ(channel_total_bytes(cc), 300);
}

static void test_total_bytes_rgbw() {
    config::ChannelConfig cc{};
    cc.protocol = led::Protocol::SK6812;
    config::set_one_fixture(cc, 100);
    EXPECT_EQ(channel_total_bytes(cc), 400);
}

static void test_universes_used() {
    config::ChannelConfig cc{};
    cc.protocol = led::Protocol::WS2815;

    config::set_one_fixture(cc, 100);
    EXPECT_EQ(channel_universes_used(cc), 1);  // 300 bytes → 1 universe

    config::set_one_fixture(cc, 200);
    EXPECT_EQ(channel_universes_used(cc), 2);  // 600 bytes → 2

    config::set_one_fixture(cc, 1024);
    EXPECT_EQ(channel_universes_used(cc), 6);  // 3072 bytes → 6
}

static void test_universes_off() {
    config::ChannelConfig cc{};
    cc.protocol = led::Protocol::Off;
    config::set_one_fixture(cc, 1024);  // stale pixel_count is ignored when Off
    EXPECT_EQ(channel_total_bytes(cc), 0);
    EXPECT_EQ(channel_universes_used(cc), 0);  // disabled → claims no universe
}

static void test_auto_patch_cascade() {
    config::ChannelConfig chans[8]{};
    chans[0].protocol = led::Protocol::WS2815;
    config::set_one_fixture(chans[0], 100);  // 1 universe
    chans[1].protocol = led::Protocol::WS2815;
    config::set_one_fixture(chans[1], 200);  // 2 universes
    chans[2].protocol = led::Protocol::Off;
    config::set_one_fixture(chans[2], 144);  // disabled → 0 universes
    for (int i = 3; i < 8; ++i) {
        chans[i].protocol = led::Protocol::WS2815;
        config::set_one_fixture(chans[i], 50);  // 1 universe each
    }

    uint16_t out[8]{}, dmx[8]{};
    AutoPatchOptions o;
    o.base              = 14;
    const uint16_t next = compute_auto_patch(o, chans, 8, out, dmx);
    EXPECT_EQ(out[0], 14);  // base
    EXPECT_EQ(out[1], 15);  // +1 (ch0 used 1)
    EXPECT_EQ(out[2], 17);  // +2 (ch1 used 2) — crosses into subnet 1 (15→16→17)
    EXPECT_EQ(out[3], 17);  // ch2 disabled used 0 → ch3 reuses the cursor
    EXPECT_EQ(out[4], 18);
    EXPECT_EQ(out[5], 19);
    EXPECT_EQ(out[6], 20);
    EXPECT_EQ(out[7], 21);
    EXPECT_EQ(next, 22);  // first free universe past the last channel
}

// ── DMX512 ports ────────────────────────────────────────────────────────────

static void test_dmx_port() {
    config::ChannelConfig cc{};
    cc.protocol = led::Protocol::DMX512;
    config::set_one_fixture(cc, 300);  // what it was before: kept, and no part in this
    cc.universe_start = 7;
    cc.dmx_start      = 1;
    uint8_t uni[512], out[513];
    for (size_t i = 0; i < 512; ++i)
        uni[i] = static_cast<uint8_t>(i * 7 + 1);
    out[512] = 0xA5;
    port_slots(out, cc, uni);
    EXPECT_TRUE(std::memcmp(out, uni, 512) == 0);
    for (const uint16_t first : { 2, 101, 512 }) {
        cc.dmx_start   = first;
        const size_t n = 513u - first;
        std::memset(out, 0xEE, 512);
        port_slots(out, cc, uni);
        EXPECT_TRUE(std::memcmp(out, uni + first - 1, n) == 0);
        for (size_t i = n; i < 512; ++i)
            EXPECT_EQ(out[i], 0);
    }
    port_slots(out, cc, nullptr);  // a universe the box has no room for
    for (size_t i = 0; i < 512; ++i)
        EXPECT_EQ(out[i], 0);
    EXPECT_EQ(out[512], 0xA5);

    // One universe, whatever the switches of the pixels and the fixtures say; no
    // pixel, no time on the bus, no limit.
    const config::ProfileBank bank = config::default_profiles();
    config::set_dmx_modes(cc, false, true);
    EXPECT_EQ(channel_universes_used(cc, &bank), 1u);
    EXPECT_EQ(channel_total_bytes(cc), 0u);
    EXPECT_EQ(channel_t_dma_us(cc, led::kPclkHz), 0u);
    EXPECT_EQ(emitted_leds(cc, led::kPclkHz, 60, led::kMaxSamplesPerFrame), 300);

    // The auto-patch leaves it where it is, and the others do as without it. To
    // read what another output reads is what it is for, not a clash.
    config::ChannelConfig rig[3]{};
    rig[0].protocol = rig[2].protocol = led::Protocol::WS2815;
    config::set_one_fixture(rig[0], 100);
    config::set_one_fixture(rig[2], 100);
    rig[1]                = cc;
    rig[1].universe_start = 3;
    rig[1].dmx_start      = 50;
    uint16_t at[3]{}, dmx[3]{};
    AutoPatchOptions o;
    o.base = 3;
    EXPECT_EQ(compute_auto_patch(o, rig, 3, at, dmx), 5);
    EXPECT_TRUE(at[0] == 3 && at[1] == 3 && at[2] == 4);
    EXPECT_EQ(dmx[1], 50);
    EXPECT_TRUE(rig[1].universe_start == 3 && rig[1].dmx_start == 50);
    PatchRange r[kMaxPatchRanges];
    config::ControlConfig ctl{};
    const auto get  = [&](size_t i) -> const config::ChannelConfig& { return rig[i]; };
    const size_t nr = collect_patch_ranges(get, 3, bank, ctl, r, kMaxPatchRanges);
    PatchClash c[4];
    EXPECT_EQ(nr, 2u);
    EXPECT_EQ(find_patch_clashes(r, nr, c, 4), 0u);
    config::ChannelConfig edit = rig[0];  // fixtures on the universe it copies
    config::set_dmx_modes(edit, false, true);
    rig[1].universe_start = 9;
    config::set_fix_address(edit, 9, 1);
    EXPECT_TRUE(!fixtures_clear_of_pixels(edit, 0, 3, get, &bank));
}

// ── DMX layout (packing) ────────────────────────────────────────────────────

static config::ChannelConfig rgb_chan(uint16_t px, uint8_t packing, uint16_t dmx_start = 1) {
    config::ChannelConfig c{};
    c.protocol       = led::Protocol::WS2815;
    c.universe_start = 1;
    c.dmx_start      = dmx_start;
    c.packing        = packing;
    config::set_one_fixture(c, px);
    return c;
}

// The patch overlap check works on where the ranges really sit: pixel runs
// across universes, fixtures on their profiles, the control universe.
static void test_patch_clashes() {
    using namespace pixfrog::config;
    ChannelConfig ch[kNumChannels]{};                     // Off
    ch[0]         = rgb_chan(170, kPackContinuous);       // U1 1–510
    ch[1]         = rgb_chan(170, kPackContinuous, 511);  // U1 511 → U2 508: a neighbour
    ch[2]         = rgb_chan(10, kPackContinuous, 500);   // U1 500 → U2 17: on both
    ch[3]         = rgb_chan(30, kPackContinuous);        // fixtures alone, at U9 · 1
    ch[3].packing = kChanNoPixelMap | kChanFixtureCtl;
    set_fix_address(ch[3], 9, 1);
    ch[4]                = rgb_chan(4, kPackContinuous);  // pixels on the fixtures of 3
    ch[4].universe_start = 9;
    ch[5]                = rgb_chan(10, kPackContinuous);  // its pixels and its fixtures
    ch[5].universe_start = 20;
    ch[5].packing        = kChanFixtureCtl;
    set_fix_address(ch[5], 20, 10);
    ControlConfig ctl      = default_control();
    ctl.enabled            = 1;
    ctl.universe           = 2;
    ctl.address            = 505;  // 6 channels: 505–510, the end of output 1
    const ProfileBank bank = default_profiles();
    const uint32_t foot    = static_cast<uint32_t>(profile_footprint(bank.profiles[0]));

    PatchRange r[kMaxPatchRanges];
    const size_t nr = collect_patch_ranges([&](size_t o) -> const ChannelConfig& { return ch[o]; },
                                           kNumChannels, bank, ctl, r, kMaxPatchRanges);
    EXPECT_EQ(nr, 8u);  // a range across two universes is one
    PatchClash c[kMaxPatchClashes];
    const size_t n = find_patch_clashes(r, nr, c, kMaxPatchClashes);
    EXPECT_EQ(n, 5u);
    auto find = [&](uint8_t a, uint8_t b) -> const PatchClash* {
        for (size_t i = 0; i < n; ++i)
            if (c[i].a == a && c[i].b == b) return &c[i];
        return nullptr;
    };
    const PatchClash* x = find(0, 2);
    EXPECT_TRUE(x && x->universe == 1 && x->slot == 499 && x->channels == 11);
    x = find(1, 2);  // U1 511–512 and U2 1–17
    EXPECT_TRUE(x && x->universe == 1 && x->slot == 510 && x->channels == 19);
    x = find(1, kPatchControl);
    EXPECT_TRUE(x && x->universe == 2 && x->slot == 504 && x->channels == 4);
    x = find(4, kNumChannels + 3);
    EXPECT_TRUE(x && x->universe == 9 && x->slot == 0 && x->channels == foot);
    x = find(5, kNumChannels + 5);  // an output's own two ranges count too
    EXPECT_TRUE(x && x->universe == 20 && x->slot == 9 && x->channels == (foot < 21 ? foot : 21));
    EXPECT_TRUE(find(0, 1) == nullptr);              // side by side is not an overlap
    EXPECT_EQ(find_patch_clashes(r, nr, c, 2), 2u);  // a short list stops at its end

    // The control universe off: not a range.
    ctl.enabled = 0;
    EXPECT_EQ(collect_patch_ranges([&](size_t o) -> const ChannelConfig& { return ch[o]; },
                                   kNumChannels, bank, ctl, r, kMaxPatchRanges),
              7u);
}

static void test_layout_whole_pixels_never_split_one() {
    DmxRun r[kMaxDmxRuns];
    auto c         = rgb_chan(1024, config::kPackWholePixels);
    const size_t n = channel_layout(c, r, kMaxDmxRuns);
    EXPECT_EQ(n, 7u);            // 170 px a universe: 7, not 6
    EXPECT_EQ(r[0].bytes, 510);  // two slots left unused
    EXPECT_EQ(r[1].uni_off, 1);
    EXPECT_EQ(r[1].slot, 0);
    EXPECT_EQ(r[1].dst, 510);  // pixel 171 opens universe 2
    EXPECT_EQ(channel_universes_used(c), 7u);
    c.packing = config::kPackContinuous;
    EXPECT_EQ(channel_universes_used(c), 6u);  // byte after byte
    c.protocol = led::Protocol::SK6812;        // RGBW: 128 px fit exactly
    c.packing  = config::kPackWholePixels;
    EXPECT_EQ(channel_universes_used(c), 8u);
    // Not one whole pixel left after dmx_start 511: it starts in the next one.
    auto d = rgb_chan(10, config::kPackWholePixels, 511);
    EXPECT_EQ(channel_layout(d, r, kMaxDmxRuns), 1u);
    EXPECT_EQ(r[0].uni_off, 1);
    EXPECT_EQ(r[0].slot, 0);
}

// The span used to ignore dmx_start: 300 bytes from slot 400 need 2 universes.
static void test_layout_counts_the_start_address() {
    auto c = rgb_chan(100, config::kPackContinuous, 401);
    EXPECT_EQ(channel_universes_used(c), 2u);
    c.dmx_start = 1;
    EXPECT_EQ(channel_universes_used(c), 1u);
}

static void test_layout_one_fixture_per_universe() {
    auto c = rgb_chan(295, config::kPackPerFixture);  // 5 bars of 59, a dead LED between
    for (uint16_t k = 0; k < 5; ++k)
        c.fixtures[k] = config::make_fixture(static_cast<uint16_t>(k * 60), 59);
    for (uint16_t k = 0; k < 4; ++k)
        c.gaps[k] = { static_cast<uint16_t>(59 + k * 60), 1 };
    DmxRun r[kMaxDmxRuns];
    EXPECT_EQ(channel_layout(c, r, kMaxDmxRuns), 5u);
    for (uint16_t k = 0; k < 5; ++k) {
        EXPECT_EQ(r[k].uni_off, k);  // each bar from slot 1 of its own universe
        EXPECT_EQ(r[k].slot, 0);
        EXPECT_EQ(r[k].dst, k * 177);
        EXPECT_EQ(r[k].bytes, 177);
    }
    // A 200-pixel fixture runs into a second universe (whole pixels), the next
    // fixture still opens its own.
    auto big        = rgb_chan(300, config::kPackPerFixture);
    big.fixtures[0] = config::make_fixture(0, 200);
    big.fixtures[1] = config::make_fixture(200, 100);
    EXPECT_EQ(channel_layout(big, r, kMaxDmxRuns), 3u);
    EXPECT_EQ(r[1].uni_off, 1);
    EXPECT_EQ(r[1].bytes, 90);  // pixels 171-200
    EXPECT_EQ(r[2].uni_off, 2);
    EXPECT_EQ(r[2].dst, 600);
    // One fixture: whole pixels.
    auto none = rgb_chan(200, config::kPackPerFixture);
    EXPECT_EQ(channel_universes_used(none), 2u);
    EXPECT_EQ(channel_layout(none, r, kMaxDmxRuns), 2u);
    EXPECT_EQ(r[0].bytes, 510);
}

// One colour per fixture: 3 channels a bar, in strip order, the bar filled
// with it; 170 bars a universe at most (whole pixels).
static void test_one_colour_per_fixture() {
    auto c = rgb_chan(20, config::kPackFixtureColour);
    for (uint16_t k = 0; k < 5; ++k)
        c.fixtures[k] = config::make_fixture(static_cast<uint16_t>(k * 4), 4);
    for (auto& f : c.fixtures)
        f.reversed = true;  // DMX bar 1 = strip bar 1, whichever way round they hang
    DmxRun r[kMaxDmxRuns];
    EXPECT_EQ(channel_layout(c, r, kMaxDmxRuns), 5u);
    EXPECT_EQ(r[1].slot, 3);
    EXPECT_EQ(r[1].fill, 4);
    EXPECT_EQ(channel_universes_used(c), 1u);
    uint8_t u1[512]{};
    for (int b = 0; b < 5; ++b)
        u1[b * 3] = static_cast<uint8_t>(10 * (b + 1));  // bar b+1: red 10(b+1)
    auto get = [&](uint16_t u) -> const uint8_t* { return u == 1 ? u1 : nullptr; };
    uint8_t px[20 * 3];
    EXPECT_TRUE(decode_pixels(px, sizeof(px), c, get));
    EXPECT_EQ(px[0], 10);
    EXPECT_EQ(px[3 * 3], 10);
    EXPECT_EQ(px[19 * 3], 50);
    // One fixture: one colour for the whole strip.
    auto all = rgb_chan(20, config::kPackFixtureColour);
    EXPECT_EQ(channel_layout(all, r, kMaxDmxRuns), 1u);
    EXPECT_EQ(r[0].fill, 20);
    // A start at slot 511: not one RGB colour left there, the next universe.
    auto late = rgb_chan(20, config::kPackFixtureColour, 511);
    channel_layout(late, r, kMaxDmxRuns);
    EXPECT_EQ(r[0].uni_off, 1);
}

// The buffer holds the pixels of the fixtures, one after the other: the LEDs in
// none of them have no data.
static void test_decode_per_fixture() {
    auto c        = rgb_chan(10, config::kPackPerFixture);
    c.fixtures[0] = config::make_fixture(0, 3);
    c.fixtures[1] = config::make_fixture(6, 2);  // LEDs 4-6 are in no fixture
    config::count_pixels(c);
    EXPECT_EQ(c.pixel_count, 5);
    uint8_t u1[512], u2[512];
    std::memset(u1, 0x11, sizeof(u1));
    std::memset(u2, 0x22, sizeof(u2));
    auto get = [&](uint16_t u) -> const uint8_t* { return u == 1 ? u1 : u == 2 ? u2 : nullptr; };
    uint8_t px[30];
    std::memset(px, 0xEE, sizeof(px));
    EXPECT_TRUE(decode_pixels(px, sizeof(px), c, get));
    EXPECT_EQ(px[0], 0x11);
    EXPECT_EQ(px[2 * 3], 0x11);
    EXPECT_EQ(px[3 * 3], 0x22);  // fixture 2 from universe 2
    EXPECT_EQ(px[5 * 3], 0xEE);  // past the output's pixels
    // A missing universe darkens its run only and is reported.
    auto only1 = [&](uint16_t u) -> const uint8_t* { return u == 1 ? u1 : nullptr; };
    EXPECT_TRUE(!decode_pixels(px, sizeof(px), c, only1));
    EXPECT_EQ(px[0], 0x11);
    EXPECT_EQ(px[3 * 3], 0);
}

static void test_auto_patch_compact_and_forced_packing() {
    config::ChannelConfig chans[8];
    for (auto& c : chans)
        c = rgb_chan(50, config::kPackContinuous);  // 150 B each
    uint16_t uni[8], dmx[8], slot_after = 0;
    AutoPatchOptions o;
    o.compact           = true;
    const uint16_t next = compute_auto_patch(o, chans, 8, uni, dmx, &slot_after);
    for (uint16_t i = 0; i < 8; ++i) {  // one after the other, byte after byte
        EXPECT_EQ(uni[i], 150 * i / 512);
        EXPECT_EQ(dmx[i], 150 * i % 512 + 1);
    }
    EXPECT_EQ(next, 3);        // 1200 B: universes 0-2
    EXPECT_EQ(slot_after, 0);  // whatever comes next opens a universe
    // Whole pixels, compact: channel 3 starts at 451, 20 px fit before 512.
    o.packing = config::kPackWholePixels;
    compute_auto_patch(o, chans, 8, uni, dmx);
    EXPECT_EQ(uni[3], 0);
    EXPECT_EQ(dmx[3], 451);
    EXPECT_EQ(chans[3].packing, config::kPackWholePixels);  // applied to every channel
    // Per fixture always opens a universe, even compact.
    o.packing = config::kPackPerFixture;
    compute_auto_patch(o, chans, 8, uni, dmx);
    EXPECT_EQ(uni[1], 1);
    EXPECT_EQ(dmx[1], 1);
}

// ── universe → slot map ─────────────────────────────────────────────────────

// The table the firmware passes in is indexed by the 15-bit Port-Address.
// Allocating it on the heap (not the stack) keeps the 64 KiB off the test
// thread's stack.
struct UniMap {
    std::vector<uint16_t> uni_to_slot;
    std::vector<uint8_t> slot_to_chan;
    size_t unmapped = 0;
    uint16_t used   = 0;

    explicit UniMap(size_t num_slots)
        : uni_to_slot(kMaxUniverseNumber + 1), slot_to_chan(num_slots) {}

    void build(const config::ChannelConfig* chans, size_t n) {
        used = build_universe_map(chans, n, uni_to_slot.data(), slot_to_chan.data(),
                                  slot_to_chan.size(), &unmapped);
    }
};

// Compact patching: two outputs share a universe — one slot, both bits.
static void test_universe_map_shares_a_universe() {
    config::ChannelConfig chans[2] = { rgb_chan(50, 0), rgb_chan(50, 0, 151) };
    UniMap m(8);
    m.build(chans, 2);
    EXPECT_EQ(m.used, 1);
    EXPECT_EQ(m.unmapped, 0u);
    EXPECT_EQ(m.slot_to_chan[0], 0x3);
}

static void fill_channels(config::ChannelConfig* chans, size_t n, led::Protocol proto,
                          uint16_t pixels, uint16_t first_universe, uint16_t stride) {
    for (size_t i = 0; i < n; ++i) {
        chans[i]          = config::ChannelConfig{};
        chans[i].protocol = proto;
        config::set_one_fixture(chans[i], pixels);
        chans[i].universe_start = static_cast<uint16_t>(first_universe + i * stride);
    }
}

static void test_universe_map_basic() {
    config::ChannelConfig chans[8];
    fill_channels(chans, 8, led::Protocol::WS2815, 50, 1, 1);  // 1 universe each

    UniMap m(64);
    m.build(chans, 8);
    EXPECT_EQ(m.used, 8);
    EXPECT_EQ(m.unmapped, 0);
    EXPECT_EQ(m.uni_to_slot[1], 0);
    EXPECT_EQ(m.uni_to_slot[8], 7);
    EXPECT_EQ(m.slot_to_chan[7], 1u << 7);  // a bit per channel fed
    // Everything else stays unmapped.
    EXPECT_EQ(m.uni_to_slot[0], kNoSlot);
    EXPECT_EQ(m.uni_to_slot[9], kNoSlot);
    EXPECT_EQ(m.uni_to_slot[kMaxUniverseNumber], kNoSlot);
}

// 1024 px RGBW = 4096 B = 8 universes per channel; 8 channels need all 64
// slots. This is the configuration that used to overflow a 48-slot pool.
static void test_universe_map_rgbw_fills_pool() {
    config::ChannelConfig chans[8];
    fill_channels(chans, 8, led::Protocol::SK6812, 1024, 1, 8);
    EXPECT_EQ(channel_universes_used(chans[0]), 8);

    UniMap m(64);
    m.build(chans, 8);
    EXPECT_EQ(m.used, 64);
    EXPECT_EQ(m.unmapped, 0);
    EXPECT_EQ(m.uni_to_slot[1], 0);
    EXPECT_EQ(m.uni_to_slot[64], 63);
    EXPECT_EQ(m.slot_to_chan[63], 1u << 7);
}

// A pool too small must report the shortfall rather than truncate silently,
// and must not write past slot_to_chan.
static void test_universe_map_pool_exhaustion_is_reported() {
    config::ChannelConfig chans[8];
    fill_channels(chans, 8, led::Protocol::SK6812, 1024, 1, 8);

    UniMap m(48);
    m.build(chans, 8);
    EXPECT_EQ(m.used, 48);
    EXPECT_EQ(m.unmapped, 16);  // 64 wanted, 48 available
}

// A channel patched at the top of the address space must not map (nor write)
// past kMaxUniverseNumber.
static void test_universe_map_clamps_at_top_of_range() {
    config::ChannelConfig chans[1];
    fill_channels(chans, 1, led::Protocol::SK6812, 1024, kMaxUniverseNumber, 0);
    EXPECT_EQ(channel_universes_used(chans[0]), 8);

    UniMap m(64);
    m.build(chans, 1);
    EXPECT_EQ(m.used, 1);      // only universe 32767 itself fits
    EXPECT_EQ(m.unmapped, 7);  // the other 7 fall off the end
    EXPECT_EQ(m.uni_to_slot[kMaxUniverseNumber], 0);
}

static void test_universe_routable_range() {
    EXPECT_EQ(universe_routable(0), 1);
    EXPECT_EQ(universe_routable(kMaxUniverseNumber), 1);
    EXPECT_EQ(universe_routable(kMaxUniverseNumber + 1), 0);
    EXPECT_EQ(universe_routable(63999), 0);  // top of the sACN range
    EXPECT_EQ(universe_routable(65535), 0);
}

// ── t_dma + capacity ────────────────────────────────────────────────────────

static void test_t_dma_ws2815() {
    config::ChannelConfig cc{};
    cc.protocol = led::Protocol::WS2815;
    config::set_one_fixture(cc, 1024);
    // 1024 px × 24 bits × 20 samples + 4480 reset = 496 000 samples
    // / 16 MHz = 31 000 µs
    EXPECT_EQ(channel_t_dma_us(cc, led::kPclkHz), 31000);
}

static void test_emission_budget() {
    EXPECT_EQ(emission_budget_us(60), 1000000ULL / 60 - 1000);  // 15666
    EXPECT_EQ(emission_budget_us(30), 1000000ULL / 30 - 1000);  // 32333
    EXPECT_EQ(emission_budget_us(0), 0);
}

static void test_capacity_check() {
    config::ChannelConfig cc{};
    cc.protocol = led::Protocol::WS2815;

    // 555 px @ 60 Hz: t_dma ≈ 16930 µs > 15666 → FAIL
    config::set_one_fixture(cc, 555);
    EXPECT_TRUE(!channel_fits_budget(cc, led::kPclkHz, emission_budget_us(60)));

    // 300 px @ 60 Hz: t_dma ≈ 9280 µs ≤ 15666 → OK
    config::set_one_fixture(cc, 300);
    EXPECT_TRUE(channel_fits_budget(cc, led::kPclkHz, emission_budget_us(60)));

    // 1024 px @ 30 Hz: t_dma = 31000 µs ≤ 32333 → OK
    config::set_one_fixture(cc, 1024);
    EXPECT_TRUE(channel_fits_budget(cc, led::kPclkHz, emission_budget_us(30)));
}

// ── max_pixels_for: inverse of the capacity check ───────────────────────────

static void test_max_pixels_ws2815() {
    config::ChannelConfig cc{};
    cc.protocol      = led::Protocol::WS2815;
    const size_t buf = led::kMaxSamplesPerFrame;

    // 60 Hz: budget 15 666 µs → 250 656 samples; (250656-4480)/480 = 512.86 → 512.
    EXPECT_EQ(max_pixels_for(cc, led::kPclkHz, 60, buf), 512);
    // 30 Hz: budget 32 333 µs fits well over 1024, so the absolute cap wins.
    EXPECT_EQ(max_pixels_for(cc, led::kPclkHz, 30, buf), 1024);

    // The result must pass the capacity check, and one pixel more must not.
    config::set_one_fixture(cc, max_pixels_for(cc, led::kPclkHz, 60, buf));
    EXPECT_TRUE(channel_fits_refresh(cc, led::kPclkHz, 60));
    config::set_one_fixture(cc, static_cast<uint16_t>(cc.pixel_count + 1));
    EXPECT_TRUE(!channel_fits_refresh(cc, led::kPclkHz, 60));
}

static void test_max_pixels_off_and_zero_refresh() {
    config::ChannelConfig cc{};
    cc.protocol = led::Protocol::Off;
    EXPECT_EQ(max_pixels_for(cc, led::kPclkHz, 60, led::kMaxSamplesPerFrame), 1024);
    cc.protocol = led::Protocol::WS2815;
    // refresh 0 ⇒ only the buffer constrains ⇒ the absolute cap.
    EXPECT_EQ(max_pixels_for(cc, led::kPclkHz, 0, led::kMaxSamplesPerFrame), 1024);
}

// ── Decoder: single universe ────────────────────────────────────────────────

static void test_decode_single_universe() {
    config::ChannelConfig cc{};
    cc.protocol = led::Protocol::WS2815;
    config::set_one_fixture(cc, 5);
    cc.universe_start = 1;
    cc.dmx_start      = 1;

    uint8_t universe1[512];
    for (int i = 0; i < 512; ++i)
        universe1[i] = static_cast<uint8_t>(i);

    auto get_universe = [&](uint16_t u) -> const uint8_t* {
        return (u == 1) ? universe1 : nullptr;
    };

    uint8_t pixels[32] = {};
    const bool ok      = decode_pixels(pixels, sizeof(pixels), cc, get_universe);
    EXPECT_TRUE(ok);
    // 5 px × 3 bytes = 15 bytes copied from offset 0.
    for (int i = 0; i < 15; ++i)
        EXPECT_EQ(pixels[i], static_cast<uint8_t>(i));
}

// ── Decoder: dmx_start offset ───────────────────────────────────────────────

static void test_decode_dmx_start_offset() {
    config::ChannelConfig cc{};
    cc.protocol = led::Protocol::WS2815;
    config::set_one_fixture(cc, 2);
    cc.universe_start = 1;
    cc.dmx_start      = 10;  // 1-based → offset 9

    uint8_t universe1[512];
    for (int i = 0; i < 512; ++i)
        universe1[i] = static_cast<uint8_t>(i);

    auto get_universe = [&](uint16_t u) -> const uint8_t* {
        return (u == 1) ? universe1 : nullptr;
    };

    uint8_t pixels[16] = {};
    EXPECT_TRUE(decode_pixels(pixels, sizeof(pixels), cc, get_universe));
    // 6 bytes copied from offset 9.
    for (int i = 0; i < 6; ++i)
        EXPECT_EQ(pixels[i], static_cast<uint8_t>(9 + i));
}

// ── Decoder: multi-universe spanning ────────────────────────────────────────

static void test_decode_multi_universe() {
    config::ChannelConfig cc{};
    cc.protocol = led::Protocol::WS2815;
    config::set_one_fixture(cc, 200);  // 600 bytes → spans 2 universes
    cc.universe_start = 5;
    cc.dmx_start      = 1;

    uint8_t universe5[512], universe6[512];
    for (int i = 0; i < 512; ++i) {
        universe5[i] = static_cast<uint8_t>(i);
        universe6[i] = static_cast<uint8_t>(0x80 | (i & 0x7F));
    }
    auto get_universe = [&](uint16_t u) -> const uint8_t* {
        if (u == 5) return universe5;
        if (u == 6) return universe6;
        return nullptr;
    };

    uint8_t pixels[800] = {};
    EXPECT_TRUE(decode_pixels(pixels, sizeof(pixels), cc, get_universe));
    EXPECT_EQ(pixels[0], 0);
    EXPECT_EQ(pixels[511], static_cast<uint8_t>(255));
    EXPECT_EQ(pixels[512], 0x80);
    EXPECT_EQ(pixels[599], static_cast<uint8_t>(0x80 | 87));
}

// ── Decoder: missing universe → zero-fill remainder, return false ───────────

static void test_decode_missing_universe() {
    config::ChannelConfig cc{};
    cc.protocol = led::Protocol::WS2815;
    config::set_one_fixture(cc, 200);
    cc.universe_start = 5;
    cc.dmx_start      = 1;

    auto get_universe = [&](uint16_t /*u*/) -> const uint8_t* { return nullptr; };

    uint8_t pixels[700];
    std::memset(pixels, 0xFF, sizeof(pixels));
    EXPECT_TRUE(!decode_pixels(pixels, sizeof(pixels), cc, get_universe));
    for (int i = 0; i < 600; ++i)
        EXPECT_EQ(pixels[i], 0);
}

// ── Decoder: dst_capacity overflow → return false ───────────────────────────

static void test_decode_dst_too_small() {
    config::ChannelConfig cc{};
    cc.protocol = led::Protocol::WS2815;
    config::set_one_fixture(cc, 100);  // 300 bytes
    cc.universe_start = 1;
    cc.dmx_start      = 1;

    uint8_t universe[512] = {};
    auto get_universe     = [&](uint16_t) -> const uint8_t* { return universe; };

    uint8_t pixels[16];  // too small
    EXPECT_TRUE(!decode_pixels(pixels, sizeof(pixels), cc, get_universe));
}

// ── Decoder: dmx_start past one universe → skips to next ───────────────────

static void test_decode_dmx_start_in_second_universe() {
    config::ChannelConfig cc{};
    cc.protocol = led::Protocol::WS2815;
    config::set_one_fixture(cc, 1);  // 3 bytes
    cc.universe_start = 1;
    cc.dmx_start      = 513;  // exactly past universe 1

    uint8_t universe1[512], universe2[512];
    std::memset(universe1, 0xAA, sizeof(universe1));
    std::memset(universe2, 0xBB, sizeof(universe2));
    auto get_universe = [&](uint16_t u) -> const uint8_t* {
        if (u == 1) return universe1;
        if (u == 2) return universe2;
        return nullptr;
    };

    uint8_t pixels[3] = {};
    EXPECT_TRUE(decode_pixels(pixels, sizeof(pixels), cc, get_universe));
    EXPECT_EQ(pixels[0], 0xBB);
    EXPECT_EQ(pixels[1], 0xBB);
    EXPECT_EQ(pixels[2], 0xBB);
}

// ── Pixel-count preview pattern ─────────────────────────────────────────────

static void test_preview_pattern_colors() {
    uint8_t buf[64 * 3] = {};
    fill_preview_pattern(buf, sizeof(buf), 25, 25, 3);  // lit == emit: no erase tail

    // LED 1: green base (R=0, G=26, B=0)
    EXPECT_EQ(buf[0], kPreviewGreen.r);
    EXPECT_EQ(buf[1], kPreviewGreen.g);
    EXPECT_EQ(buf[2], kPreviewGreen.b);
    // LED 10 and 20: yellow decade marks (R=G=77, B=0)
    EXPECT_EQ(buf[9 * 3 + 0], kPreviewYellow.r);
    EXPECT_EQ(buf[9 * 3 + 1], kPreviewYellow.g);
    EXPECT_EQ(buf[9 * 3 + 2], kPreviewYellow.b);
    EXPECT_EQ(buf[19 * 3 + 0], kPreviewYellow.r);
    // LED 25 (the count): white
    EXPECT_EQ(buf[24 * 3 + 0], kPreviewWhite.r);
    EXPECT_EQ(buf[24 * 3 + 1], kPreviewWhite.g);
    EXPECT_EQ(buf[24 * 3 + 2], kPreviewWhite.b);
    // LED 24: plain green base
    EXPECT_EQ(buf[23 * 3 + 1], kPreviewGreen.g);
    EXPECT_EQ(buf[23 * 3 + 0], 0);
    // Nothing written past LED 25
    EXPECT_EQ(buf[25 * 3], 0);
}

static void test_preview_pattern_centade_pink_over_decade() {
    // N = 120: LED 100 is a centade (pink, overrides the decade yellow),
    // LED 110 stays a decade, LED 120 is the count (white).
    uint8_t buf[120 * 3] = {};
    fill_preview_pattern(buf, sizeof(buf), 120, 120, 3);
    EXPECT_EQ(buf[99 * 3 + 0], kPreviewPink.r);
    EXPECT_EQ(buf[99 * 3 + 1], kPreviewPink.g);
    EXPECT_EQ(buf[99 * 3 + 2], kPreviewPink.b);
    EXPECT_EQ(buf[109 * 3 + 0], kPreviewYellow.r);
    EXPECT_EQ(buf[109 * 3 + 1], kPreviewYellow.g);
    EXPECT_EQ(buf[119 * 3 + 0], kPreviewWhite.r);
    EXPECT_EQ(buf[119 * 3 + 2], kPreviewWhite.b);
}

static void test_preview_pattern_last_led_wins_over_marks() {
    // N = 30: LED 30 is both a decade mark and the count — white wins.
    uint8_t buf[32 * 3] = {};
    fill_preview_pattern(buf, sizeof(buf), 30, 30, 3);
    EXPECT_EQ(buf[29 * 3 + 0], kPreviewWhite.r);
    EXPECT_EQ(buf[29 * 3 + 1], kPreviewWhite.g);
    EXPECT_EQ(buf[29 * 3 + 2], kPreviewWhite.b);
    EXPECT_EQ(buf[19 * 3 + 0], kPreviewYellow.r);  // LED 20 still a decade
}

static void test_preview_pattern_erase_tail() {
    // lit = 5, emit = 8: LEDs 6,7,8 are the dropped tail → blacked out even
    // though the buffer held stale data.
    uint8_t buf[8 * 3];
    for (auto& b : buf)
        b = 0xAB;
    fill_preview_pattern(buf, sizeof(buf), 5, 8, 3);
    EXPECT_EQ(buf[4 * 3 + 0], kPreviewWhite.r);  // LED 5: the count
    for (int led = 5; led < 8; ++led) {          // LEDs 6..8: erased
        EXPECT_EQ(buf[led * 3 + 0], 0);
        EXPECT_EQ(buf[led * 3 + 1], 0);
        EXPECT_EQ(buf[led * 3 + 2], 0);
    }
}

static void test_preview_pattern_rgbw_white_off() {
    uint8_t buf[10 * 4] = {};
    fill_preview_pattern(buf, sizeof(buf), 10, 10, 4);
    EXPECT_EQ(buf[1], kPreviewGreen.g);  // LED 1 green
    EXPECT_EQ(buf[3], 0);                // W byte stays dark
    EXPECT_EQ(buf[9 * 4 + 0], kPreviewWhite.r);
    EXPECT_EQ(buf[9 * 4 + 3], 0);  // LED 10 white but W still dark
}

static void test_preview_pattern_single_pixel() {
    uint8_t buf[3] = {};
    fill_preview_pattern(buf, sizeof(buf), 1, 1, 3);
    EXPECT_EQ(buf[0], kPreviewWhite.r);  // sole LED is the count → white
    EXPECT_EQ(buf[1], kPreviewWhite.g);
    EXPECT_EQ(buf[2], kPreviewWhite.b);
}

static void test_preview_pattern_overflow_is_noop() {
    uint8_t buf[3 * 3] = {};
    fill_preview_pattern(buf, sizeof(buf), 4, 4, 3);  // 12 bytes > 9-byte buffer
    EXPECT_EQ(buf[0], 0);
    // The emit count (not the lit count) drives the capacity guard.
    uint8_t buf2[5 * 3] = {};
    fill_preview_pattern(buf2, sizeof(buf2), 3, 6, 3);  // emit 6 → 18 > 15 bytes
    EXPECT_EQ(buf2[0], 0);
}

// ── Signal-loss failsafe ────────────────────────────────────────────────────

static void test_failsafe_due_logic() {
    // Disabled timeout → never due.
    EXPECT_TRUE(!failsafe_due(1'000'000, 100'000'000, 0));
    // Never active → never due, even with timeout set.
    EXPECT_TRUE(!failsafe_due(0, 100'000'000, 5));
    // Active 2 s ago, timeout 5 s → not due yet.
    EXPECT_TRUE(!failsafe_due(8'000'000, 10'000'000, 5));
    // Active 6 s ago, timeout 5 s → due.
    EXPECT_TRUE(failsafe_due(4'000'000, 10'500'000, 5));
    // Exactly at the boundary → not due (strictly greater).
    EXPECT_TRUE(!failsafe_due(5'000'000, 10'000'000, 5));
}

static void test_failsafe_fill_blackout() {
    uint8_t buf[4 * 3];
    std::memset(buf, 0xAA, sizeof(buf));
    fill_failsafe_pattern(buf, sizeof(buf), 4, 3, 1 /*blackout*/, 10, 20, 30);
    for (size_t i = 0; i < sizeof(buf); ++i)
        EXPECT_EQ(buf[i], 0);
}

static void test_failsafe_fill_color_rgb() {
    uint8_t buf[3 * 3] = {};
    fill_failsafe_pattern(buf, sizeof(buf), 3, 3, 2 /*colour*/, 0x40, 0x20, 0x10);
    EXPECT_EQ(buf[0], 0x40);
    EXPECT_EQ(buf[1], 0x20);
    EXPECT_EQ(buf[2], 0x10);
    EXPECT_EQ(buf[6], 0x40);  // pixel 3
    EXPECT_EQ(buf[8], 0x10);
}

static void test_failsafe_fill_color_rgbw_white_off() {
    uint8_t buf[2 * 4];
    std::memset(buf, 0xFF, sizeof(buf));
    fill_failsafe_pattern(buf, sizeof(buf), 2, 4, 2 /*colour*/, 1, 2, 3);
    EXPECT_EQ(buf[3], 0);  // W byte cleared
    EXPECT_EQ(buf[7], 0);
    EXPECT_EQ(buf[4], 1);
}

static void test_failsafe_fill_overflow_is_noop() {
    uint8_t buf[5] = {};
    fill_failsafe_pattern(buf, sizeof(buf), 2, 3, 2, 9, 9, 9);  // 6 bytes > 5
    EXPECT_EQ(buf[0], 0);
}

// ── SceneV3 generators ────────────────────────────────────────────────────────

static pixfrog::config::SceneV3 mk_scene(uint8_t effect, uint8_t r, uint8_t g, uint8_t b,
                                         uint8_t speed, uint8_t param) {
    pixfrog::config::SceneV3 s{};
    s.effect     = effect;
    s.r          = r;
    s.g          = g;
    s.b          = b;
    s.speed      = speed;
    s.param      = param;
    s.num_colors = 1;
    return s;
}

static pixfrog::config::SceneV3 with_color(pixfrog::config::SceneV3 s, uint8_t r, uint8_t g,
                                           uint8_t b) {
    pixfrog::config::set_scene_color(s, s.num_colors, r, g, b);
    ++s.num_colors;
    return s;
}

// ── Fixtures ────────────────────────────────────────────────────────────────

static pixfrog::config::ChannelConfig fixture_chan(uint16_t live) {
    pixfrog::config::ChannelConfig cc{};
    cc.protocol = pixfrog::led::Protocol::WS2815;
    pixfrog::config::set_one_fixture(cc, live);
    return cc;
}

// The bench example: 5 bars of 59 LEDs, one dead LED between two bars.
static void test_fixture_spans_skip_the_dead_leds() {
    auto cc = fixture_chan(295);
    for (uint16_t k = 0; k < 5; ++k)
        cc.fixtures[k] = config::make_fixture(static_cast<uint16_t>(k * 60), 59);
    for (uint16_t k = 0; k < 4; ++k)
        cc.gaps[k] = { static_cast<uint16_t>(59 + k * 60), 1 };
    Span sp[pixfrog::config::kMaxFixtures];
    EXPECT_EQ(fixture_spans(cc, sp), 5u);
    for (uint16_t k = 0; k < 5; ++k) {
        EXPECT_EQ(sp[k].first, k * 59);
        EXPECT_EQ(sp[k].count, 59);
    }
    EXPECT_EQ(sp[5].count, 0);
    config::cut_wire(cc, 200);  // the wire ends inside bar 4: cut, bar 5 dropped
    EXPECT_EQ(fixture_spans(cc, sp), 4u);
    EXPECT_EQ(sp[3].count, 20);
    EXPECT_EQ(cc.pixel_count, 3 * 59 + 20);
}

// Each groups its own LEDs, whichever way round it hangs: no pixel is on two.
static void test_fixture_spans_follow_grouping() {
    auto cc        = fixture_chan(15);  // A: 0-9, dead 10-11, B: 12-16
    cc.fixtures[0] = config::make_fixture(0, 10, true, 3);
    cc.fixtures[1] = config::make_fixture(12, 5);
    cc.gaps[0]     = { 10, 2 };
    config::count_pixels(cc);
    EXPECT_EQ(cc.pixel_count, 15);
    cc.fixtures[1].grouping = 2;  // two LEDs per pixel, the last one alone
    cc.fixtures[1].white    = config::kWhiteAdd;
    config::count_pixels(cc);
    EXPECT_EQ(cc.pixel_count, 13);
    EXPECT_EQ(channel_total_bytes(cc), 13 * 3);
    EXPECT_EQ(channel_physical_pixels(cc), 17u);  // the wire is as long
    Span sp[config::kMaxFixtures];
    EXPECT_EQ(fixture_spans(cc, sp), 2u);
    EXPECT_EQ(sp[0].first, 0);
    EXPECT_EQ(sp[0].count, 10);
    EXPECT_EQ(sp[0].profile, 3);
    EXPECT_EQ(sp[1].first, 10);
    EXPECT_EQ(sp[1].count, 3);
    EXPECT_EQ(sp[1].white, config::kWhiteAdd);
}

// What each does with its white LED, on the colours of its pixels only.
static void test_white_of_fixtures() {
    auto cc     = fixture_chan(6);
    cc.protocol = led::Protocol::SK6812;
    for (uint16_t k = 0; k < 3; ++k) {
        cc.fixtures[k]       = config::make_fixture(static_cast<uint16_t>(k * 2), 2);
        cc.fixtures[k].white = static_cast<uint8_t>(k);  // substitute, off, add
    }
    uint8_t px[6 * 4];
    for (int i = 0; i < 6; ++i) {
        const uint8_t one[4] = { 200, 120, 50, 0 };
        std::memcpy(px + i * 4, one, 4);
    }
    white_of_fixtures(px, cc, 4);
    EXPECT_EQ(px[1 * 4], 150);  // what is white in it goes to the white LED
    EXPECT_EQ(px[1 * 4 + 3], 50);
    EXPECT_EQ(px[2 * 4], 200);
    EXPECT_EQ(px[2 * 4 + 3], 0);
    EXPECT_EQ(px[5 * 4], 200);
    EXPECT_EQ(px[5 * 4 + 3], 50);
    px[3] = 7;
    white_of_fixtures(px, cc, 3);  // no white LED in the buffer: left alone
    EXPECT_EQ(px[3], 7);
}

static void test_fixture_modes_each_chain_mirror() {
    auto cc        = fixture_chan(12);  // 0-3 and 8-11; 4-7 are in no fixture
    cc.fixtures[0] = config::make_fixture(0, 4);
    cc.fixtures[1] = config::make_fixture(8, 4);
    config::count_pixels(cc);
    auto sc = with_color(mk_scene(4 /*gradient*/, 255, 0, 0, 0, 1), 0, 0, 255);
    uint8_t buf[12 * 3], ref[12 * 3];
    // Chain: one pattern over all the pixels of the fixtures.
    sc.fixture_mode = pixfrog::config::kFixtureModeChain;
    std::memset(buf, 0xEE, sizeof(buf));
    fill_scene_on_channel(buf, sizeof(buf), cc, 3, sc, 0);
    fill_scene_pattern(ref, sizeof(ref), 8, 3, sc, 0);
    EXPECT_TRUE(std::memcmp(buf, ref, 8 * 3) == 0);
    EXPECT_EQ(buf[8 * 3], 0xEE);  // the LEDs in no fixture have no pixel
    // Each: both fixtures show the same 4-pixel pattern.
    sc.fixture_mode = pixfrog::config::kFixtureModeEach;
    fill_scene_on_channel(buf, sizeof(buf), cc, 3, sc, 0);
    fill_scene_pattern(ref, sizeof(ref), 4, 3, sc, 0);
    EXPECT_TRUE(std::memcmp(buf, ref, 4 * 3) == 0);
    EXPECT_TRUE(std::memcmp(buf + 4 * 3, ref, 4 * 3) == 0);
    // From the far end: the whole run back to front, or each fixture's own.
    const uint8_t kRev = pixfrog::config::kSceneReverseBit;
    sc.fixture_mode    = pixfrog::config::kFixtureModeEach | kRev;
    fill_scene_on_channel(buf, sizeof(buf), cc, 3, sc, 0);
    for (int j = 0; j < 4; ++j)
        EXPECT_TRUE(std::memcmp(buf + (4 + j) * 3, ref + (3 - j) * 3, 3) == 0);
    sc.fixture_mode = pixfrog::config::kFixtureModeChain | kRev;
    fill_scene_on_channel(buf, sizeof(buf), cc, 3, sc, 0);
    fill_scene_pattern(ref, sizeof(ref), 8, 3, sc, 0);
    for (int j = 0; j < 8; ++j)
        EXPECT_TRUE(std::memcmp(buf + j * 3, ref + (7 - j) * 3, 3) == 0);
    // Mirror over three fixtures: the third is the first reversed.
    cc.fixtures[1] = config::make_fixture(4, 4);
    cc.fixtures[2] = config::make_fixture(8, 4);
    config::count_pixels(cc);
    sc.fixture_mode = pixfrog::config::kFixtureModeMirror;
    fill_scene_on_channel(buf, sizeof(buf), cc, 3, sc, 0);
    fill_scene_pattern(ref, sizeof(ref), 8, 3, sc, 0);  // chained over fixtures 1-2
    EXPECT_TRUE(std::memcmp(buf, ref, 8 * 3) == 0);
    for (int j = 0; j < 4; ++j)
        EXPECT_TRUE(std::memcmp(buf + (8 + j) * 3, buf + (3 - j) * 3, 3) == 0);
    // Mirror with a longer partner: resampled, still reversed end to end.
    cc.fixtures[2] = config::make_fixture(8, 2);
    config::count_pixels(cc);
    std::memset(buf, 0xEE, sizeof(buf));
    fill_scene_on_channel(buf, sizeof(buf), cc, 3, sc, 0);
    EXPECT_TRUE(std::memcmp(buf + 8 * 3, buf + 3 * 3, 3) == 0);
    EXPECT_TRUE(std::memcmp(buf + 9 * 3, buf + 1 * 3, 3) == 0);
    EXPECT_EQ(buf[10 * 3], 0xEE);  // past the short fixture: no pixel
}

// A fixture mounted the other way round draws the same pixels: the encoder turns
// them, those of a desk like those of an effect. The setting survives the sort.
static void test_reversed_fixture_has_the_same_pixels() {
    auto cc        = fixture_chan(8);
    cc.fixtures[0] = config::make_fixture(0, 4);
    cc.fixtures[1] = config::make_fixture(4, 4, true);
    auto sc        = with_color(mk_scene(4 /*gradient*/, 255, 0, 0, 0, 1), 0, 0, 255);
    uint8_t buf[8 * 3];
    for (const uint8_t mode :
         { pixfrog::config::kFixtureModeEach, pixfrog::config::kFixtureModeChain }) {
        sc.fixture_mode = mode;
        fill_scene_on_channel(buf, sizeof(buf), cc, 3, sc, 0);
        auto straight                 = cc;
        straight.fixtures[1].reversed = false;
        uint8_t ref[8 * 3];
        fill_scene_on_channel(ref, sizeof(ref), straight, 3, sc, 0);
        EXPECT_TRUE(std::memcmp(buf, ref, sizeof(buf)) == 0);
    }
    // On the wire, LED by LED as it hangs (the live preview).
    uint8_t out[8 * 3];
    for (int i = 0; i < 8; ++i)
        buf[i * 3] = static_cast<uint8_t>(i + 1);
    EXPECT_EQ(downsample_strip(desc_of(cc), buf, out, 8), 8u);
    EXPECT_EQ(out[0], 1);
    EXPECT_EQ(out[3 * 3], 4);
    EXPECT_EQ(out[4 * 3], 8);
    EXPECT_EQ(out[7 * 3], 5);
    pixfrog::config::Fixture f[2] = { cc.fixtures[1], cc.fixtures[0] };
    pixfrog::config::normalize_fixtures(f, 2);
    EXPECT_TRUE(f[1].reversed);
    EXPECT_EQ(f[1].len, 4);
}

// A scene along a group's virtual strip: chained over members of any
// length, each member on its own, mirrored about the middle, reversed.
static void test_group_strip_modes() {
    const uint16_t lens[4] = { 4, 6, 6, 4 };
    auto sc                = with_color(mk_scene(4 /*gradient*/, 255, 0, 0, 0, 1), 0, 0, 255);
    uint8_t strip[20 * 3], ref[20 * 3];
    sc.fixture_mode = pixfrog::config::pack_scene_mode(pixfrog::config::kFixtureModeChain, false,
                                                       -1);
    EXPECT_EQ(render_group_strip(strip, sizeof(strip), lens, 4, sc, 0), 20u);
    fill_scene_pattern(ref, sizeof(ref), 20, 3, sc, 0);
    EXPECT_TRUE(std::memcmp(strip, ref, sizeof(ref)) == 0);  // one strip, end to end
    sc.fixture_mode = pixfrog::config::pack_scene_mode(pixfrog::config::kFixtureModeChain, true,
                                                       -1);
    render_group_strip(strip, sizeof(strip), lens, 4, sc, 0);
    for (int j = 0; j < 20; ++j)  // reversed: from the far end
        EXPECT_TRUE(std::memcmp(strip + j * 3, ref + (19 - j) * 3, 3) == 0);
    sc.fixture_mode = pixfrog::config::pack_scene_mode(pixfrog::config::kFixtureModeEach, false,
                                                       -1);
    render_group_strip(strip, sizeof(strip), lens, 4, sc, 0);
    fill_scene_pattern(ref, sizeof(ref), 6, 3, sc, 0);
    EXPECT_TRUE(std::memcmp(strip + 4 * 3, ref, 6 * 3) == 0);  // member 2 on its own
    sc.fixture_mode = pixfrog::config::pack_scene_mode(pixfrog::config::kFixtureModeMirror, false,
                                                       -1);
    render_group_strip(strip, sizeof(strip), lens, 4, sc, 0);
    for (int j = 0; j < 4; ++j)  // last member = first, back to front
        EXPECT_TRUE(std::memcmp(strip + (16 + j) * 3, strip + (3 - j) * 3, 3) == 0);
    for (int j = 0; j < 6; ++j)  // third = second, back to front
        EXPECT_TRUE(std::memcmp(strip + (10 + j) * 3, strip + (9 - j) * 3, 3) == 0);
    EXPECT_EQ(render_group_strip(strip, 10, lens, 4, sc, 0), 0u);  // does not fit
    // A slice into a fixture of an RGBW output.
    uint8_t out[6 * 4];
    std::memset(out, 0xEE, sizeof(out));
    const uint8_t slice[3 * 3] = { 1, 2, 3, 4, 5, 6, 7, 8, 9 };
    put_member(out, 4, Span{ 2, 3, 0, 1 }, slice, 3);
    EXPECT_EQ(out[2 * 4], 1);
    EXPECT_EQ(out[2 * 4 + 3], 0);  // W off
    EXPECT_EQ(out[4 * 4], 7);
    EXPECT_EQ(out[0], 0xEE);  // outside the span: untouched
}

static void test_fixtures_normalize_drops_overlaps() {
    pixfrog::config::Fixture f[4] = { config::make_fixture(20, 5), config::make_fixture(0, 10),
                                      config::make_fixture(5, 3), config::make_fixture(2000, 4) };
    EXPECT_EQ(pixfrog::config::normalize_fixtures(f, 4), 2u);
    EXPECT_EQ(f[0].pos, 0);
    EXPECT_EQ(f[1].pos, 20);
    EXPECT_EQ(f[2].len, 0);
}

// The stored count survives a refresh change; only the emitted count follows
// the budget (it used to be rewritten in NVS: 1024 px @30 Hz → 512 @60 Hz for good).
static void test_emitted_leds_non_destructive() {
    pixfrog::config::ChannelConfig cc{};
    cc.protocol = pixfrog::led::Protocol::WS2815;
    config::set_one_fixture(cc, 1024);
    const size_t buf    = pixfrog::led::kMaxSamplesPerFrame;
    const uint32_t pclk = pixfrog::led::kPclkHz;
    EXPECT_EQ(emitted_leds(cc, pclk, 30, buf), 1024);
    EXPECT_EQ(emitted_leds(cc, pclk, 60, buf), 512);
    EXPECT_EQ(cc.pixel_count, 1024);  // untouched
    const uint16_t at120 = emitted_leds(cc, pclk, 120, buf);
    EXPECT_TRUE(at120 > 200 && at120 < 250);           // ≈235 px: the wire is the limit
    EXPECT_EQ(emitted_leds(cc, pclk, 20, buf), 1024);  // buffer cap
    config::set_one_fixture(cc, 100);
    EXPECT_EQ(emitted_leds(cc, pclk, 120, buf), 100);  // under budget: as set
    config::set_one_fixture(cc, 600);
    cc.protocol = pixfrog::led::Protocol::Off;
    EXPECT_EQ(emitted_leds(cc, pclk, 60, buf), 600);
}

// Dead pixels take their share of the physical budget: at 60 Hz a WS2815 line
// carries 512 physical pixels, so 3 dead ones leave 509 live.
static void test_gaps_budget_and_physical_count() {
    pixfrog::config::ChannelConfig cc{};
    cc.protocol = pixfrog::led::Protocol::WS2815;
    config::set_one_fixture(cc, 1024);
    cc.gaps[0] = { 0, 1 };
    cc.gaps[1] = { 200, 2 };
    config::count_pixels(cc);
    const size_t buf    = pixfrog::led::kMaxSamplesPerFrame;
    const uint32_t pclk = pixfrog::led::kPclkHz;
    EXPECT_EQ(max_live_pixels_for(cc, pclk, 60, buf), 509);
    EXPECT_EQ(cc.pixel_count, 1021);
    EXPECT_EQ(emitted_leds(cc, pclk, 60, buf), 512);  // on the wire, the dead ones with them
    config::cut_wire(cc, 512);
    EXPECT_EQ(cc.pixel_count, 509);
    config::set_one_fixture(cc, 303);
    EXPECT_EQ(channel_physical_pixels(cc), 303);
    EXPECT_EQ(cc.pixel_count, 300);
    // Gaps mean nothing on a disabled channel.
    cc.protocol = pixfrog::led::Protocol::Off;
    EXPECT_EQ(channel_gap_count(cc), 0u);
}

// The ruler is written in physical order: dead pixels in their own colour,
// live ones numbered as live (the 10th live LED is the decade mark).
static void test_preview_with_gaps() {
    const pixfrog::led::PixelGap gaps[1] = { { 0, 1 } };
    uint8_t buf[12 * 3];
    std::memset(buf, 0xEE, sizeof(buf));
    fill_preview_pattern(buf, sizeof(buf), 10, 10, 3, gaps, 1);
    EXPECT_EQ(buf[0], kPreviewDead.r);            // physical 0 = dead
    EXPECT_EQ(buf[1 * 3 + 1], kPreviewGreen.g);   // live 1
    EXPECT_EQ(buf[10 * 3 + 0], kPreviewWhite.r);  // live 10 = physical 10
    EXPECT_EQ(buf[11 * 3], 0xEE);                 // nothing past 11 physical
}

static void test_scene_solid() {
    uint8_t buf[4 * 3] = {};
    fill_scene_pattern(buf, sizeof(buf), 4, 3, mk_scene(0 /*solid*/, 10, 20, 30, 0, 0), 12345);
    for (int i = 0; i < 4; ++i) {
        EXPECT_EQ(buf[i * 3 + 0], 10);
        EXPECT_EQ(buf[i * 3 + 1], 20);
        EXPECT_EQ(buf[i * 3 + 2], 30);
    }
}

static void test_scene_solid_rgbw_white_off() {
    uint8_t buf[2 * 4];
    std::memset(buf, 0xFF, sizeof(buf));
    fill_scene_pattern(buf, sizeof(buf), 2, 4, mk_scene(0, 1, 2, 3, 0, 0), 0);
    EXPECT_EQ(buf[3], 0);
    EXPECT_EQ(buf[7], 0);
}

static void test_scene_chase_position_and_width() {
    // The reference bar (60 px): speed 100 px/s, t=0 → head at 0; width 3 →
    // pixels 0, 59, 58 lit.
    uint8_t buf[60 * 3] = {};
    fill_scene_pattern(buf, sizeof(buf), 60, 3, mk_scene(1 /*chase*/, 255, 0, 0, 100, 3), 0);
    EXPECT_EQ(buf[0 * 3], 255);
    EXPECT_EQ(buf[59 * 3], 255);
    EXPECT_EQ(buf[58 * 3], 255);
    EXPECT_EQ(buf[5 * 3], 0);  // background black

    // t=600 ms → 60 px advanced → head back at 0 (wrap).
    uint8_t buf2[60 * 3] = {};
    fill_scene_pattern(buf2, sizeof(buf2), 60, 3, mk_scene(1, 255, 0, 0, 100, 3), 600);
    EXPECT_EQ(buf2[0 * 3], 255);

    // t=50 ms → 5 px advanced → head at 5.
    uint8_t buf3[60 * 3] = {};
    fill_scene_pattern(buf3, sizeof(buf3), 60, 3, mk_scene(1, 255, 0, 0, 100, 3), 50);
    EXPECT_EQ(buf3[5 * 3], 255);
    EXPECT_EQ(buf3[0 * 3], 0);

    // A run of another length scales the look, not the time: on 30 px the
    // same 50 ms put the head at 2.5 → 2, the width at 1.5 → 1; on 120 px
    // at 10, 6 wide. A head is never under one pixel.
    uint8_t s30[30 * 3] = {}, s120[120 * 3] = {};
    fill_scene_pattern(s30, sizeof(s30), 30, 3, mk_scene(1, 255, 0, 0, 100, 3), 50);
    EXPECT_EQ(s30[2 * 3], 255);
    EXPECT_EQ(s30[1 * 3], 0);
    fill_scene_pattern(s120, sizeof(s120), 120, 3, mk_scene(1, 255, 0, 0, 100, 3), 50);
    EXPECT_EQ(s120[10 * 3], 255);
    EXPECT_EQ(s120[5 * 3], 255);
    EXPECT_EQ(s120[4 * 3], 0);
    // ... and the lap takes the same time whatever the length.
    fill_scene_pattern(s30, sizeof(s30), 30, 3, mk_scene(1, 255, 0, 0, 100, 3), 600);
    fill_scene_pattern(s120, sizeof(s120), 120, 3, mk_scene(1, 255, 0, 0, 100, 3), 600);
    EXPECT_EQ(s30[0], 255);
    EXPECT_EQ(s120[0], 255);
}

static void test_scene_rainbow_spans_hues() {
    // 6 px, 1 repeat, t=0 → hues 0,60,...,300 → all distinct primaries/mixes.
    uint8_t buf[6 * 3] = {};
    fill_scene_pattern(buf, sizeof(buf), 6, 3, mk_scene(2 /*rainbow*/, 0, 0, 0, 0, 1), 0);
    EXPECT_EQ(buf[0], 255);  // hue 0 = red
    EXPECT_EQ(buf[1], 0);
    // hue 120 (pixel 2) = green
    EXPECT_EQ(buf[2 * 3 + 0], 0);
    EXPECT_EQ(buf[2 * 3 + 1], 255);
    // hue 240 (pixel 4) = blue
    EXPECT_EQ(buf[4 * 3 + 2], 255);
    // rotation: with speed, t shifts the wheel
    uint8_t buf2[6 * 3] = {};
    fill_scene_pattern(buf2, sizeof(buf2), 6, 3, mk_scene(2, 0, 0, 0, 100, 1), 60);  // +60°
    EXPECT_EQ(buf2[0 * 3 + 0], 255);  // hue 60 = yellow
    EXPECT_EQ(buf2[0 * 3 + 1], 255);
}

static void test_scene_overflow_is_noop() {
    uint8_t buf[5] = {};
    fill_scene_pattern(buf, sizeof(buf), 2, 3, mk_scene(0, 9, 9, 9, 0, 0), 0);
    EXPECT_EQ(buf[0], 0);
}

// Strobe: 0 → steady colour 1, 255 → steady colour 2, in between 1/60 s
// flashes of colour 2 at speed×60/255 Hz.
static void test_scene_solid_strobe() {
    using namespace pixfrog::config;
    const SceneV3 base = with_color(mk_scene(kSceneFxSolid, 10, 0, 0, 0, 0), 0, 0, 200);
    uint8_t buf[2 * 3];
    for (uint32_t t : { 0u, 7u, 999u, 123456u }) {
        fill_scene_pattern(buf, sizeof(buf), 2, 3, base, t);
        EXPECT_EQ(buf[0], 10);  // speed 0: never flashes
        EXPECT_EQ(buf[2], 0);
    }
    SceneV3 full = base;
    full.speed   = 255;
    for (uint32_t t : { 0u, 7u, 999u, 123456u }) {
        fill_scene_pattern(buf, sizeof(buf), 2, 3, full, t);
        EXPECT_EQ(buf[0], 0);  // 60 Hz of 1/60 s flashes: always colour 2
        EXPECT_EQ(buf[2], 200);
    }
    // 51 → 12 Hz: period 83.3 ms, flash for the first 16.7 ms of each.
    SceneV3 mid = base;
    mid.speed   = 51;
    fill_scene_pattern(buf, sizeof(buf), 2, 3, mid, 5);
    EXPECT_EQ(buf[2], 200);
    fill_scene_pattern(buf, sizeof(buf), 2, 3, mid, 40);
    EXPECT_EQ(buf[0], 10);
    fill_scene_pattern(buf, sizeof(buf), 2, 3, mid, 90);  // next period's flash
    EXPECT_EQ(buf[2], 200);
    // One colour: the flash is black (classic strobe on a lit strip).
    SceneV3 single = mk_scene(kSceneFxSolid, 50, 50, 50, 255, 0);
    fill_scene_pattern(buf, sizeof(buf), 2, 3, single, 3);
    EXPECT_EQ(buf[0], 0);
}

static void test_scene_chase_one_head_per_colour() {
    using namespace pixfrog::config;
    const SceneV3 s     = with_color(mk_scene(kSceneFxChase, 255, 0, 0, 0, 1), 0, 0, 255);
    uint8_t buf[10 * 3] = {};
    fill_scene_pattern(buf, sizeof(buf), 10, 3, s, 0);
    EXPECT_EQ(buf[0 * 3 + 0], 255);  // head 1 at 0
    EXPECT_EQ(buf[5 * 3 + 2], 255);  // head 2 half a strip away
    EXPECT_EQ(buf[3 * 3 + 0], 0);
}

static int lit_pixels(const uint8_t* buf, int n) {
    int lit = 0;
    for (int i = 0; i < n; ++i)
        if (buf[i * 3] | buf[i * 3 + 1] | buf[i * 3 + 2]) ++lit;
    return lit;
}

static void test_scene_blobs_move_and_stay_in_bounds() {
    using namespace pixfrog::config;
    const SceneV3 s  = with_color(mk_scene(kSceneFxBlobs, 0, 0, 255, 60, 3), 255, 0, 0);
    constexpr int kN = 120;
    uint8_t a[kN * 3 + 3], b[kN * 3 + 3];
    std::memset(a, 0xAB, sizeof(a));
    std::memset(b, 0xAB, sizeof(b));
    fill_scene_pattern(a, sizeof(a), kN, 3, s, 1000);
    fill_scene_pattern(b, sizeof(b), kN, 3, s, 3000);
    EXPECT_EQ(a[kN * 3], 0xAB);  // nothing past the strip
    EXPECT_TRUE(lit_pixels(a, kN) > 10);
    EXPECT_TRUE(lit_pixels(a, kN) < kN);  // blobs, not a wash
    EXPECT_TRUE(std::memcmp(a, b, kN * 3) != 0);
    // Deterministic: same time, same frame.
    fill_scene_pattern(b, sizeof(b), kN, 3, s, 1000);
    EXPECT_TRUE(std::memcmp(a, b, kN * 3) == 0);
}

static void test_scene_fire_hot_base_dark_tip() {
    using namespace pixfrog::config;
    SceneV3 s        = with_color(mk_scene(kSceneFxFire, 255, 0, 0, 60, 0), 255, 255, 0);
    constexpr int kN = 60;
    uint8_t buf[kN * 3];
    fill_scene_pattern(buf, sizeof(buf), kN, 3, s, 4321);
    EXPECT_TRUE(buf[0] > 100);            // base glows
    EXPECT_EQ(buf[(kN - 1) * 3 + 1], 0);  // tip burns out
}

static void test_scene_scanner_bounces() {
    using namespace pixfrog::config;
    // The reference bar: 60 px, a leg of 59, speed 100 px/s, a 1-px eye.
    const SceneV3 s = mk_scene(kSceneFxScanner, 0, 255, 0, 100, 1);
    uint8_t buf[60 * 3];
    fill_scene_pattern(buf, sizeof(buf), 60, 3, s, 50);  // 5 px along the first leg
    EXPECT_EQ(buf[5 * 3 + 1], 255);
    EXPECT_TRUE(buf[4 * 3 + 1] > 0);                       // trail behind
    EXPECT_EQ(buf[6 * 3 + 1], 0);                          // nothing ahead
    fill_scene_pattern(buf, sizeof(buf), 60, 3, s, 1130);  // 113 px: bounced back to 5
    EXPECT_EQ(buf[5 * 3 + 1], 255);
    EXPECT_TRUE(buf[6 * 3 + 1] > 0);  // trail now on the other side
    // Just after the turn the trail is still where the eye came from: it
    // follows the eye through the end instead of vanishing there.
    fill_scene_pattern(buf, sizeof(buf), 60, 3, s, 600);  // 60 px: back to 58
    EXPECT_EQ(buf[58 * 3 + 1], 255);
    EXPECT_TRUE(buf[57 * 3 + 1] > 0 && buf[56 * 3 + 1] > 0);  // passed on the way up
    EXPECT_TRUE(buf[57 * 3 + 1] > buf[56 * 3 + 1]);           // ... and fading with the path
    EXPECT_EQ(buf[50 * 3 + 1], 0);
    fill_scene_pattern(buf, sizeof(buf), 60, 3, s, 20);  // 2 px, first pass: nothing ahead
    EXPECT_EQ(buf[2 * 3 + 1], 255);
    EXPECT_EQ(buf[3 * 3 + 1] + buf[59 * 3 + 1], 0);
    // A 30-px bar: the same sweep in the same time, on half the pixels.
    uint8_t half[30 * 3];
    fill_scene_pattern(half, sizeof(half), 30, 3, s, 600);  // the turn, a leg of 29
    EXPECT_EQ(half[28 * 3 + 1], 255);
}

static void test_scene_stripes_alternate_palette() {
    using namespace pixfrog::config;
    // 2-px bands on the reference bar: 60 px.
    const SceneV3 s = with_color(mk_scene(kSceneFxStripes, 255, 0, 0, 0, 2), 0, 255, 0);
    uint8_t buf[60 * 3];
    fill_scene_pattern(buf, sizeof(buf), 60, 3, s, 0);
    EXPECT_EQ(buf[0 * 3 + 0], 255);
    EXPECT_EQ(buf[1 * 3 + 0], 255);
    EXPECT_EQ(buf[2 * 3 + 1], 255);
    EXPECT_EQ(buf[4 * 3 + 0], 255);
    // On 120 px the bands are 4 wide: the same number of them on the run.
    uint8_t wide[120 * 3];
    fill_scene_pattern(wide, sizeof(wide), 120, 3, s, 0);
    EXPECT_EQ(wide[3 * 3 + 0], 255);
    EXPECT_EQ(wide[4 * 3 + 1], 255);
    EXPECT_EQ(wide[8 * 3 + 0], 255);
}

static void test_scene_fade_crosses_palette() {
    using namespace pixfrog::config;
    const SceneV3 s = with_color(mk_scene(kSceneFxFade, 255, 0, 0, 255, 0), 0, 0, 255);
    uint8_t buf[3];
    fill_scene_pattern(buf, sizeof(buf), 1, 3, s, 0);
    EXPECT_EQ(buf[0], 255);
    EXPECT_EQ(buf[2], 0);
    // 255 × 256 / 1000 per ms: half a cycle (colour 2) after ~502 ms.
    fill_scene_pattern(buf, sizeof(buf), 1, 3, s, 502);
    EXPECT_TRUE(buf[2] > 240);
    EXPECT_TRUE(buf[0] < 15);
}

// Every effect must stay within pixel_count × bpp, zero the W die, and cope
// with 1-pixel strips, max-size strips and extreme parameters.
// A v3 scene and the effect it migrates to draw the same frame, on a plain
// run and through every fixture mode: an even v3 speed halves exactly, and
// Solid's strobe speed is carried over as is.
static void test_migrated_effect_matches_v3_scene() {
    using namespace pixfrog::config;
    constexpr int kN = 60;
    uint8_t a[kN * 4], b[kN * 4];
    ChannelConfig cc{};
    cc.protocol    = pixfrog::led::Protocol::SK6812;
    cc.fixtures[0] = config::make_fixture(0, 20);
    cc.fixtures[1] = config::make_fixture(25, 10, true);
    cc.fixtures[2] = config::make_fixture(40, 20);
    count_pixels(cc);
    for (Fixture& f : cc.fixtures)
        f.white = kWhiteOff;  // the generators compared, not the white LED
    bool same = true;
    for (uint8_t fx = 0; fx < kSceneFxCount; ++fx)
        for (uint8_t speed : { 0, 36, 254, 255 }) {
            if (fx != kSceneFxSolid && (speed & 1)) continue;  // odd speeds round up
            for (uint64_t t : { 0ull, 1234ull, 987654321ull }) {
                SceneV3 s      = with_color(mk_scene(fx, 200, 30, 10, speed, 3), 0, 90, 255);
                const Effect e = effect_from_scene_v3(s);
                std::memset(a, 0xAA, sizeof(a));
                std::memset(b, 0xAA, sizeof(b));
                fill_scene_pattern(a, sizeof(a), kN, 4, s, t);
                fill_effect_run(b, sizeof(b), kN, 4, e, t);
                same = same && std::memcmp(a, b, sizeof(a)) == 0;
                for (uint8_t mode = 0; mode < kFixtureModeCount; ++mode) {
                    s.fixture_mode = mode;
                    fill_scene_on_channel(a, sizeof(a), cc, 4, s, t);
                    fill_effect_on_channel(b, sizeof(b), cc, 4, e, mode, t);
                    same = same && std::memcmp(a, b, sizeof(a)) == 0;
                }
            }
        }
    EXPECT_TRUE(same);

    // An unknown generator falls back to Solid; a too-small buffer is left alone.
    Effect e{};
    e.generator    = 99;
    e.colors[0][0] = 9;
    std::memset(a, 0, sizeof(a));
    fill_effect_run(a, sizeof(a), 2, 3, e, 0);
    EXPECT_EQ(a[0], 9);
    EXPECT_EQ(a[3], 9);
    a[0] = 0x55;
    fill_effect_run(a, 2, 2, 3, e, 0);
    EXPECT_EQ(a[0], 0x55);
}

// One unit of Effect::speed is two of a generator's: the top speed doubles.
static void test_effect_speed_counts_double() {
    using namespace pixfrog::config;
    Effect e{};
    e.generator    = kSceneFxChase;
    e.speed        = 255;
    e.num_colors   = 1;
    e.colors[0][0] = 255;
    EXPECT_EQ(effect_rate(e), 510);
    uint8_t buf[60 * 3];
    fill_effect_run(buf, sizeof(buf), 60, 3, e, 100);  // 510 px/s for 0.1 s
    EXPECT_EQ(buf[51 * 3], 255);
    EXPECT_EQ(buf[50 * 3], 0);
    e.generator = kSceneFxSolid;  // a strobe frequency: its own scale
    EXPECT_EQ(effect_rate(e), 255);
    EXPECT_EQ(effect_speed_from_v3(kSceneFxChase, 255), 128);
    EXPECT_EQ(effect_speed_from_v3(kSceneFxChase, 1), 1);
    EXPECT_EQ(effect_speed_from_v3(kSceneFxChase, 0), 0);
    EXPECT_EQ(effect_speed_from_v3(kSceneFxSolid, 255), 255);
}

// ── Dimmer phaser ───────────────────────────────────────────────────────────

static void test_phaser_waveforms() {
    using namespace pixfrog::config;
    // The sine table: mid at 0, crest a quarter in, trough at three quarters.
    EXPECT_EQ(kSin8[0], 128);
    EXPECT_EQ(kSin8[64], 255);
    EXPECT_EQ(kSin8[128], 128);
    EXPECT_EQ(kSin8[192], 0);
    bool mirror = true;
    for (int i = 1; i < 128; ++i)
        mirror = mirror && kSin8[i] + kSin8[256 - i] == 255;
    EXPECT_TRUE(mirror);

    constexpr uint32_t q = 0x4000;  // a quarter cycle
    EXPECT_EQ(phaser_level(kPhaserSin, 0, 0), 128);
    EXPECT_EQ(phaser_level(kPhaserSin, q, 0), 255);
    EXPECT_EQ(phaser_level(kPhaserSin, 3 * q, 0), 0);
    EXPECT_EQ(phaser_level(kPhaserCos, 0, 0), 255);
    EXPECT_EQ(phaser_level(kPhaserCos, 2 * q, 0), 0);
    EXPECT_EQ(phaser_level(kPhaserRampUp, 0, 0), 0);
    EXPECT_EQ(phaser_level(kPhaserRampUp, 2 * q, 0), 128);
    EXPECT_EQ(phaser_level(kPhaserRampUp, 0xFFFF, 0), 255);
    EXPECT_EQ(phaser_level(kPhaserRampDown, 0, 0), 255);
    EXPECT_EQ(phaser_level(kPhaserRampDown, 0xFFFF, 0), 0);
    EXPECT_EQ(phaser_level(kPhaserTriangle, 0, 0), 0);
    EXPECT_EQ(phaser_level(kPhaserTriangle, q, 0), 128);
    EXPECT_EQ(phaser_level(kPhaserTriangle, 2 * q, 0), 255);
    EXPECT_EQ(phaser_level(kPhaserTriangle, 3 * q, 0), 127);
    EXPECT_EQ(phaser_level(kPhaserBump, 0, 0), 1);
    EXPECT_EQ(phaser_level(kPhaserBump, 2 * q, 0), 255);
    EXPECT_TRUE(phaser_level(kPhaserBump, 0xFFFF, 0) < 8);
    EXPECT_EQ(phaser_level(kPhaserPwm, 0, 0), 255);  // half lit by default
    EXPECT_EQ(phaser_level(kPhaserPwm, 2 * q - 1, 0), 255);
    EXPECT_EQ(phaser_level(kPhaserPwm, 2 * q + 512, 0), 0);
    EXPECT_EQ(phaser_level(kPhaserPwm, q - 512, 64), 255);  // width = the lit share
    EXPECT_EQ(phaser_level(kPhaserPwm, q + 512, 64), 0);
    // Attack and decay: shares of the lit part (here the first half-cycle,
    // 0..2q) spent fading in and out — a trapezoid.
    const uint8_t a = 64, d = 128;                       // a quarter of it in, half of it out
    EXPECT_EQ(phaser_level(kPhaserPwm, 0, 0, a, d), 0);  // it starts from dark
    EXPECT_TRUE(std::abs(phaser_level(kPhaserPwm, q / 4, 0, a, d) - 127) <= 2);  // half-way up
    EXPECT_EQ(phaser_level(kPhaserPwm, q / 2 + 64, 0, a, d), 255);               // the plateau
    EXPECT_EQ(phaser_level(kPhaserPwm, q - 64, 0, a, d), 255);
    EXPECT_TRUE(std::abs(phaser_level(kPhaserPwm, q + q / 2, 0, a, d) - 127) <=
                2);  // half-way down
    EXPECT_TRUE(phaser_level(kPhaserPwm, 2 * q - 64, 0, a, d) <= 2);
    EXPECT_EQ(phaser_level(kPhaserPwm, 2 * q + 512, 0, a, d), 0);  // the dark part is untouched
    // Attack alone: a ramp up over the lit part, then the drop.
    EXPECT_TRUE(std::abs(phaser_level(kPhaserPwm, q, 0, 255, 0) - 127) <= 2);
    EXPECT_TRUE(phaser_level(kPhaserPwm, 2 * q - 300, 0, 255, 0) >= 250);
    // Both at the top: they split the lit part — a triangle, its peak in the middle.
    EXPECT_TRUE(phaser_level(kPhaserPwm, q, 0, 255, 255) >= 250);
    EXPECT_TRUE(std::abs(phaser_level(kPhaserPwm, q / 2, 0, 255, 255) - 127) <= 2);
    EXPECT_TRUE(std::abs(phaser_level(kPhaserPwm, q + q / 2, 0, 255, 255) - 127) <= 2);
    // Never out of range, whatever the three shares.
    for (int w = 0; w < 256; w += 17)
        for (int at = 0; at < 256; at += 51)
            for (int de = 0; de < 256; de += 51)
                for (uint32_t ph = 0; ph < 65536; ph += 257)
                    EXPECT_TRUE(phaser_level(kPhaserPwm, ph, static_cast<uint8_t>(w),
                                             static_cast<uint8_t>(at),
                                             static_cast<uint8_t>(de)) <= 255);
    // The other waves ignore them.
    EXPECT_EQ(phaser_level(kPhaserSin, q, 0, 200, 200), phaser_level(kPhaserSin, q, 0));
    EXPECT_EQ(envelope_from_dmx(0), 0);
    EXPECT_EQ(envelope_from_dmx(1), 0);  // "none" from the desk
    EXPECT_EQ(envelope_from_dmx(200), 200);
    EXPECT_EQ(phaser_level(kPhaserNone, q, 0), 255);  // no wave: full
    EXPECT_EQ(phaser_level(99, q, 0), 255);
    // The cycle wraps: only the low 16 bits of the phase count.
    EXPECT_EQ(phaser_level(kPhaserRampUp, 0x30000 + 2 * q, 0), 128);

    // Width: the wave runs in that share of the cycle (128/255, about half
    // here), then holds its end.
    EXPECT_TRUE(phaser_level(kPhaserTriangle, q / 2, 128) >= 126);  // half-way up already
    EXPECT_TRUE(phaser_level(kPhaserTriangle, q, 128) >= 253);      // the crest, twice as early
    EXPECT_TRUE(phaser_level(kPhaserTriangle, 2 * q, 128) <= 2);    // done
    EXPECT_EQ(phaser_level(kPhaserTriangle, 3 * q, 128), 0);        // held at the end
    EXPECT_EQ(phaser_level(kPhaserRampUp, 3 * q, 128), 255);        // a ramp holds its top
    EXPECT_EQ(phaser_level(kPhaserRampUp, q, 255), 64);             // 255 = the whole cycle
}

// An effect clock integrates its rates: with none changed it is the wall
// clock, a change carries on from where the look is, another look restarts
// on the wall clock.
static void test_fx_clock_bends_on_a_speed_change() {
    using namespace pixfrog::config;
    Effect e{};
    e.generator = kSceneFxChase;
    e.speed     = 10;  // rate 20
    e.ph_rate   = 4;
    FxClock c;
    FxTime t = clock_tick(c, 1, e, 1000);
    EXPECT_EQ(t.gen, 20000u);
    EXPECT_EQ(t.ph, 4000u);
    t = clock_tick(c, 1, e, 1500);
    EXPECT_EQ(t.gen, wall_time(e, 1500).gen);  // a speed nobody rides is the wall clock
    EXPECT_EQ(t.ph, wall_time(e, 1500).ph);
    e.speed   = 100;  // rate 200
    e.ph_rate = 40;
    t         = clock_tick(c, 1, e, 1516);  // the frame of the change: the old pace up to it
    EXPECT_EQ(t.gen, 30000u + 16u * 20u);
    EXPECT_EQ(t.ph, 6000u + 16u * 4u);
    t = clock_tick(c, 1, e, 1532);  // then the new one
    EXPECT_EQ(t.gen, 30320u + 16u * 200u);
    EXPECT_EQ(t.ph, 6064u + 16u * 40u);
    EXPECT_EQ(t.ms, 1532u);
    t = clock_tick(c, 1, e, 1532);  // the same instant twice does not move it
    EXPECT_EQ(t.gen, 33520u);
    t = clock_tick(c, 1, e, 1522);  // a little back, by as much
    EXPECT_EQ(t.gen, 31520u);
    EXPECT_EQ(t.ph, 6704u - 10u * 40u);
    t = clock_tick(c, 2, e, 2000);  // another look: the wall clock
    EXPECT_EQ(t.gen, 400000u);
    EXPECT_EQ(t.ph, 80000u);
    e.speed = 10;
    clock_tick(c, 2, e, 2016);
    t = clock_tick(c, 2, e, 2016 + kFxClockIdleMs + 1);  // undrawn a while: the wall clock
    EXPECT_EQ(t.gen, wall_time(e, 2016 + kFxClockIdleMs + 1).gen);
    t = clock_tick(c, 2, e, 100);  // set far back: the wall clock
    EXPECT_EQ(t.gen, 2000u);
}

static void test_phaser_dimmer_rate_spread_and_floor() {
    using namespace pixfrog::config;
    Effect e{};
    e.ph_wave = kPhaserRampUp;
    e.ph_rate = 20;  // 20 × 1/20 Hz = one cycle a second
    EXPECT_EQ(phaser_dimmer(e, 0, 10, 0), 0);
    EXPECT_EQ(phaser_dimmer(e, 0, 10, 500), 128);
    EXPECT_EQ(phaser_dimmer(e, 0, 10, 1500), 128);  // periodic
    EXPECT_EQ(phaser_dimmer(e, 7, 10, 500), 128);   // no spread: every pixel in phase
    e.ph_rate = 0;                                  // a still wave
    EXPECT_EQ(phaser_dimmer(e, 0, 10, 123456), 0);

    // Spread 16 = one whole cycle along the run; the wave travels up the run,
    // so a pixel further on is earlier in the cycle. Each shows the wave at its
    // centre: pixel 0 of 8 is a sixteenth of a cycle in.
    e.ph_spread = 16;
    e.ph_rate   = 20;
    EXPECT_EQ(phaser_dimmer(e, 0, 8, 500), 112);
    EXPECT_EQ(phaser_dimmer(e, 2, 8, 500), 48);   // a quarter cycle behind
    EXPECT_EQ(phaser_dimmer(e, 4, 8, 500), 240);  // half a cycle behind: the wave before
    EXPECT_EQ(phaser_dimmer(e, 2, 8, 750), 112);  // what pixel 0 showed 250 ms ago
    e.flags = kEffectPhaserReverse;
    EXPECT_EQ(phaser_dimmer(e, 2, 8, 500), 208);  // ahead instead
    e.flags = 0;
    EXPECT_EQ(phaser_dimmer(e, 0, 0, 500), 128);  // an empty run is not a division by zero

    // The floor lifts the whole wave: low..255 instead of 0..255.
    e.ph_spread = 0;
    e.ph_low    = 55;
    EXPECT_EQ(phaser_dimmer(e, 0, 8, 0), 55);
    EXPECT_EQ(phaser_dimmer(e, 0, 8, 500), 55 + 200 * 128 / 255);
    e.ph_low = 255;
    EXPECT_EQ(phaser_dimmer(e, 0, 8, 0), 255);
    // A long uptime does not make the wave jump: same phase one cycle later.
    e.ph_low               = 0;
    const uint64_t far_off = 5'000'000'000'000ull;
    EXPECT_EQ(phaser_dimmer(e, 0, 8, far_off + 250), phaser_dimmer(e, 0, 8, far_off + 1250));
}

// A still wave starts on the first pixel, whichever way it runs: a ramp is one
// slope from end to end, with no lone pixel of the next cycle before it.
static void test_a_still_phaser_starts_on_the_first_pixel() {
    using namespace pixfrog::config;
    for (const uint32_t n : { 2u, 10u, 144u, 1024u, 4096u }) {
        for (const uint8_t wave : { kPhaserRampUp, kPhaserRampDown }) {
            Effect e{};
            e.ph_wave      = wave;
            e.ph_spread    = 16;
            Effect r       = e;
            r.flags        = kEffectPhaserReverse;
            const bool up  = wave == kPhaserRampDown;  // the slope along the run, forward
            bool one_slope = true, mirrored = true;
            for (uint32_t i = 0; i < n; ++i) {
                const int here = phaser_dimmer(e, i, n, 0), back = phaser_dimmer(r, i, n, 0);
                mirrored = mirrored && here == phaser_dimmer(r, n - 1 - i, n, 0);
                if (i == 0) continue;
                const int d  = here - phaser_dimmer(e, i - 1, n, 0);
                const int dr = back - phaser_dimmer(r, i - 1, n, 0);
                one_slope    = one_slope && (up ? d >= 0 && dr <= 0 : d <= 0 && dr >= 0);
            }
            EXPECT_TRUE(one_slope);
            EXPECT_TRUE(mirrored);
            EXPECT_TRUE(std::abs(phaser_dimmer(e, 0, n, 0) - (up ? 0 : 255)) <=
                        static_cast<int>(128 / n) + 1);
        }
    }

    // A square cuts the run in two halves, not in "one pixel, then the rest".
    Effect p{};
    p.ph_wave   = kPhaserPwm;
    p.ph_spread = 16;
    for (uint32_t i = 0; i < 10; ++i)
        EXPECT_EQ(phaser_dimmer(p, i, 10, 0), i < 5 ? 0 : 255);

    // The smallest spread on the longest strip leaves the start of the cycle
    // too; with none, every pixel stays on it.
    Effect s{};
    s.ph_wave   = kPhaserRampUp;
    s.ph_spread = 1;
    EXPECT_EQ(phaser_dimmer(s, 0, 4096, 0), 255);
    s.ph_spread = 255;  // the most of both still counts in 32 bits: 15.94 cycles back
    EXPECT_EQ(phaser_dimmer(s, 4095, 4096, 0), 16);
    s.ph_spread = 0;
    EXPECT_EQ(phaser_dimmer(s, 0, 4096, 0), 0);
    EXPECT_EQ(phaser_dimmer(s, 4095, 4096, 0), 0);
}

static config::Effect solid_effect(uint8_t r, uint8_t g, uint8_t b) {
    config::Effect e{};
    e.generator    = config::kSceneFxSolid;
    e.num_colors   = 1;
    e.colors[0][0] = r;
    e.colors[0][1] = g;
    e.colors[0][2] = b;
    return e;
}

static void test_effect_dimmer_layers() {
    using namespace pixfrog::config;
    uint8_t a[8 * 4], b[8 * 4];

    // No phaser, no invert: the generator's frame, untouched.
    Effect e = solid_effect(200, 100, 50);
    fill_generator(a, sizeof(a), 8, 3, e.generator, effect_palette(e), 0, 0, 0);
    fill_effect_run(b, sizeof(b), 8, 3, e, 0);
    EXPECT_EQ(std::memcmp(a, b, 24), 0);

    // A still ramp spread over the run dims each pixel by its own level and
    // keeps the hue. The wave runs up the strip, so a ramp down in time climbs
    // along it: from the first pixel to the last.
    e.ph_wave   = kPhaserRampDown;
    e.ph_spread = 16;
    fill_effect_run(b, sizeof(b), 8, 3, e, 0);
    for (int i = 0; i < 8; ++i) {
        const int level = 32 * i + 15;
        EXPECT_EQ(b[i * 3], 200 * (level + 1) >> 8);
        EXPECT_EQ(b[i * 3 + 1], 100 * (level + 1) >> 8);
    }
    // RGBW: the white byte the generators leave at 0 stays there.
    std::memset(b, 0xEE, sizeof(b));
    fill_effect_run(b, sizeof(b), 8, 4, e, 0);
    EXPECT_EQ(b[7 * 4], 200 * 240 >> 8);
    EXPECT_EQ(b[7 * 4 + 3], 0);

    // An out-of-range wave is no phaser at all.
    e.ph_wave = 77;
    fill_effect_run(b, sizeof(b), 8, 3, e, 0);
    EXPECT_EQ(std::memcmp(a, b, 24), 0);
}

static void test_effect_dimmer_invert() {
    using namespace pixfrog::config;
    uint8_t b[16 * 3];

    // A steady colour inverted is dark: every pixel is as bright as colour 1.
    Effect e = solid_effect(128, 0, 0);
    e.flags  = kEffectDimmerInvert;
    fill_effect_run(b, sizeof(b), 4, 3, e, 0);
    EXPECT_EQ(b[0] + b[1] + b[2], 0);

    // With a phaser it is the complement, measured against colour 1 — never
    // brighter than the colour itself.
    e.ph_wave   = kPhaserRampDown;
    e.ph_spread = 16;
    fill_effect_run(b, sizeof(b), 8, 3, e, 0);
    EXPECT_TRUE(b[0] > 100 && b[0] <= 128);       // phaser near 0 → nearly full
    EXPECT_EQ(b[1], 0);                           // the hue is kept
    EXPECT_EQ(b[4 * 3], 128 - (128 * 144 >> 8));  // phaser half → the other half
    EXPECT_TRUE(b[7 * 3] < 16);                   // phaser near full → nearly dark

    // A chase inverted: a lit strip with a dark gap running through it.
    Effect c{};
    c.generator    = kSceneFxChase;
    c.num_colors   = 1;
    c.colors[0][1] = 90;
    c.flags        = kEffectDimmerInvert;
    fill_effect_run(b, sizeof(b), 16, 3, c, 0);  // the head is on pixel 0
    EXPECT_EQ(b[1], 0);
    EXPECT_EQ(b[5 * 3 + 1], 90);
    EXPECT_EQ(b[5 * 3], 0);

    // A pixel brighter than colour 1 (another palette colour) just goes dark.
    Effect two       = c;
    two.num_colors   = 2;
    two.colors[1][0] = 255;  // the second head, at half the run
    fill_effect_run(b, sizeof(b), 16, 3, two, 0);
    EXPECT_EQ(b[8 * 3] + b[8 * 3 + 1] + b[8 * 3 + 2], 0);

    // Rainbow has its own hue everywhere: the invert follows the phaser and a
    // pixel the phaser blacked out comes back in its own colour.
    Effect r{};
    r.generator = kSceneFxRainbow;
    r.flags     = kEffectDimmerInvert;
    r.ph_wave   = kPhaserPwm;  // half the run lit, half dark
    r.ph_spread = 16;
    uint8_t plain[16 * 3];
    Effect rp  = r;
    rp.flags   = 0;
    rp.ph_wave = kPhaserNone;
    fill_effect_run(plain, sizeof(plain), 16, 3, rp, 0);
    fill_effect_run(b, sizeof(b), 16, 3, r, 0);
    for (int i = 8; i < 16; ++i)  // lit by the phaser → dark
        EXPECT_EQ(b[i * 3] + b[i * 3 + 1] + b[i * 3 + 2], 0);
    bool kept = false, dark_side_lit = true;
    for (int i = 0; i < 8; ++i) {  // the phaser's dark half
        const uint8_t* p = b + i * 3;
        dark_side_lit    = dark_side_lit && p[0] + p[1] + p[2] > 0;
        kept             = kept || std::memcmp(p, plain + i * 3, 3) == 0;
    }
    EXPECT_TRUE(dark_side_lit);
    EXPECT_TRUE(kept);
}

// ── Block / Groups / Wings ──────────────────────────────────────────────────

// The value index of pixel i, the plain way: wing, mirror, block, repeat.
static uint32_t matricks_value(uint32_t i, uint32_t wing, uint32_t block, uint32_t virt) {
    const uint32_t p = i / wing, j = i % wing;
    const uint32_t at = (p & 1) ? wing - 1 - j : j;
    return at / block % virt;
}

static void test_matricks_layout() {
    using namespace pixfrog::config;
    Effect e{};
    Matricks m = matricks_for(e, 12);
    EXPECT_TRUE(!m.active);            // all off: the run as is
    e.block = e.groups = e.wings = 1;  // 1 is off too
    EXPECT_TRUE(!matricks_for(e, 12).active);

    e       = Effect{};
    e.block = 3;
    m       = matricks_for(e, 12);
    EXPECT_TRUE(m.active);
    EXPECT_EQ(m.virt, 4);                    // 12 pixels by blocks of 3
    EXPECT_EQ(matricks_for(e, 13).virt, 5);  // a last, shorter block
    e.block = 200;
    EXPECT_EQ(matricks_for(e, 12).virt, 1);  // one value for the whole run

    e        = Effect{};
    e.groups = 4;
    m        = matricks_for(e, 12);
    EXPECT_EQ(m.virt, 4);  // the pattern repeats every 4 pixels
    e.groups = 12;
    EXPECT_TRUE(!matricks_for(e, 12).active);  // as long as the run: nothing to repeat
    e.groups = 50;
    EXPECT_TRUE(!matricks_for(e, 12).active);

    e       = Effect{};
    e.wings = 2;
    m       = matricks_for(e, 12);
    EXPECT_EQ(m.wing, 6);
    EXPECT_EQ(m.virt, 6);
    EXPECT_EQ(matricks_for(e, 13).wing, 7);  // an odd run: the last wing is one short
    e.wings = 200;
    EXPECT_EQ(matricks_for(e, 12).wing, 1);  // never more wings than pixels:
    EXPECT_EQ(matricks_for(e, 12).virt, 1);  // one-pixel wings, all the same value

    // All three: 24 pixels, 2 wings of 12, blocks of 2 → 6 values, repeating every 3.
    e.wings  = 2;
    e.block  = 2;
    e.groups = 3;
    m        = matricks_for(e, 24);
    EXPECT_EQ(m.wing, 12);
    EXPECT_EQ(m.virt, 3);
    EXPECT_TRUE(!matricks_for(e, 0).active);  // an empty run
}

// The in-place expansion against the plain formula, for every run length and
// a spread of settings, 3 and 4 bytes per pixel.
static void test_matricks_expand_matches_reference() {
    using namespace pixfrog::config;
    constexpr int kMax = 64;
    uint8_t buf[kMax * 4 + 4];
    bool same = true;
    for (uint8_t bpp : { uint8_t{ 3 }, uint8_t{ 4 } })
        for (uint32_t n = 1; n <= kMax; ++n)
            for (uint8_t wings : { 0, 2, 3, 5, 64 })
                for (uint8_t block : { 0, 2, 3, 7 })
                    for (uint8_t groups : { 0, 2, 3, 5 }) {
                        Effect e{};
                        e.wings          = wings;
                        e.block          = block;
                        e.groups         = groups;
                        const Matricks m = matricks_for(e, n);
                        // Each virtual pixel carries its own index; the tail is junk.
                        std::memset(buf, 0xEE, sizeof(buf));
                        for (uint32_t v = 0; v < (m.active ? m.virt : n); ++v)
                            std::memset(buf + v * bpp, static_cast<int>(v + 1), bpp);
                        expand_matricks(buf, n, bpp, m);
                        for (uint32_t i = 0; i < n; ++i) {
                            const uint32_t want = m.active
                                                    ? matricks_value(i, m.wing, m.block, m.virt)
                                                    : i;
                            for (uint8_t k = 0; k < bpp; ++k)
                                same = same && buf[i * bpp + k] == want + 1;
                        }
                        same = same && buf[n * bpp] == 0xEE;  // nothing past the run
                    }
    EXPECT_TRUE(same);
}

static void test_matricks_on_an_effect() {
    using namespace pixfrog::config;
    uint8_t b[24 * 3];
    auto red = [&](int i) { return b[i * 3]; };

    // Wings on a chase: the head runs in from both ends at once.
    Effect e{};
    e.generator    = kSceneFxChase;
    e.num_colors   = 1;
    e.colors[0][0] = 200;
    e.speed        = 1;  // 2 px/s on the bar: 0.4 px/s on a 12-px virtual run
    e.wings        = 2;
    fill_effect_run(b, sizeof(b), 24, 3, e, 7500);  // head on virtual pixel 3
    for (int i = 0; i < 24; ++i)
        EXPECT_EQ(red(i), i == 3 || i == 20 ? 200 : 0);

    // Block: the head is three pixels wide and moves by three.
    e.wings = 0;
    e.block = 3;  // an 8-px virtual run: 3 px in 11.25 s
    fill_effect_run(b, sizeof(b), 24, 3, e, 11250);
    for (int i = 0; i < 24; ++i)
        EXPECT_EQ(red(i), i >= 9 && i < 12 ? 200 : 0);

    // Groups: the head repeats every 6 pixels (a 6-px run: 3 px in 15 s).
    e.block  = 0;
    e.groups = 6;
    fill_effect_run(b, sizeof(b), 24, 3, e, 15000);
    for (int i = 0; i < 24; ++i)
        EXPECT_EQ(red(i), i % 6 == 3 ? 200 : 0);

    // The phaser spreads over the virtual run: with 2 wings a still ramp
    // rises to the middle and falls back, symmetric.
    Effect p    = solid_effect(255, 255, 255);
    p.ph_wave   = kPhaserRampUp;
    p.ph_spread = 16;
    p.flags     = kEffectPhaserReverse;  // the ramp climbs along the run
    p.wings     = 2;
    fill_effect_run(b, sizeof(b), 24, 3, p, 0);
    bool sym = true, climbs = true;
    for (int i = 0; i < 12; ++i) {
        sym = sym && red(i) == red(23 - i);
        if (i) climbs = climbs && red(i) > red(i - 1);
    }
    EXPECT_TRUE(sym);
    EXPECT_TRUE(climbs);

    // A one-pixel run and a too-small buffer stay safe.
    b[0] = b[3] = 0x55;
    fill_effect_run(b, sizeof(b), 1, 3, p, 0);
    EXPECT_EQ(b[3], 0x55);
    fill_effect_run(b, 5, 24, 3, p, 0);
    EXPECT_EQ(b[3], 0x55);
}

// ── DMX control mode ────────────────────────────────────────────────────────

// A 60-pixel WS2815 output in control mode with three 20-pixel fixtures on
// the profiles RGB (3 ch), RGB FX (6 ch) and Dim RGB (4 ch).
static pixfrog::config::ChannelConfig control_chan() {
    using namespace pixfrog::config;
    ChannelConfig cc  = fixture_chan(60);
    cc.packing        = kChanNoPixelMap | kChanFixtureCtl;
    cc.universe_start = 10;
    cc.dmx_start      = 1;
    set_fix_address(cc, 10, 1);
    cc.fixtures[0] = make_fixture(0, 20, false, 0);
    cc.fixtures[1] = make_fixture(20, 20, false, 2);
    cc.fixtures[2] = make_fixture(40, 20, true, 1);
    return cc;
}

static void test_control_layout() {
    using namespace pixfrog::config;
    const ProfileBank bank = default_profiles();
    ChannelConfig cc       = control_chan();
    std::vector<FixturePatch> got;
    auto collect = [&](const ChannelConfig& c) {
        got.clear();
        return for_each_fixture_patch(c, bank, [&](const FixturePatch& f) { got.push_back(f); });
    };
    EXPECT_EQ(collect(cc), 3);
    EXPECT_EQ(got[0].slot, 0);  // the fixtures follow each other on the wire
    EXPECT_EQ(got[0].footprint, 3);
    EXPECT_EQ(got[1].slot, 3);
    EXPECT_EQ(got[1].footprint, 6);
    EXPECT_EQ(got[1].first, 20);
    EXPECT_EQ(got[1].count, 20);
    EXPECT_EQ(got[2].slot, 9);
    EXPECT_EQ(got[2].footprint, 4);
    EXPECT_EQ(got[2].profile, 1);
    EXPECT_EQ(channel_universes_used(cc, &bank), 1);  // 13 channels, where pixels took 180
    EXPECT_EQ(channel_universes_used(cc), 0);         // no bank: no layout
    DmxRun runs[8];
    EXPECT_EQ(channel_layout(cc, runs, 8), 0);  // not pixel-mapped
    cc.packing = kPackContinuous;
    EXPECT_EQ(channel_universes_used(cc, &bank), 1);  // a pixel layout ignores the bank
    cc.packing = kChanNoPixelMap | kChanFixtureCtl;

    // A fixture never straddles two universes: the one that would starts the next.
    set_fix_address(cc, 10, 505);  // 504: RGB fits (504..506), RGB FX (6 ch) would end at 513
    collect(cc);
    EXPECT_EQ(got[0].uni_off, 0);
    EXPECT_EQ(got[0].slot, 504);
    EXPECT_EQ(got[1].uni_off, 1);
    EXPECT_EQ(got[1].slot, 0);
    EXPECT_EQ(got[2].uni_off, 1);
    EXPECT_EQ(got[2].slot, 6);
    EXPECT_EQ(channel_universes_used(cc, &bank), 2);
    set_fix_address(cc, 10, 510);  // exactly to the end: the next fixture opens a universe
    collect(cc);
    EXPECT_EQ(got[0].slot, 509);
    EXPECT_EQ(got[1].uni_off, 1);
    EXPECT_EQ(got[1].slot, 0);
    set_fix_address(cc, 10, 1);
    cc.dmx_start = 1;

    // A profile that left the bank reads as the first.
    cc.fixtures[1] = make_fixture(20, 20, false, 7);
    collect(cc);
    EXPECT_EQ(got[1].profile, 0);
    EXPECT_EQ(got[1].footprint, 3);

    // One fixture, the whole strip.
    set_one_fixture(cc, 60);
    EXPECT_EQ(collect(cc), 1);
    EXPECT_EQ(got[0].first, 0);
    EXPECT_EQ(got[0].count, 60);
    EXPECT_EQ(got[0].footprint, 3);
    cc.fixtures[0].grouping = 4;  // that many pixels fewer
    count_pixels(cc);
    collect(cc);
    EXPECT_EQ(got[0].count, 15);
    cc.fixtures[0].grouping = 1;

    // Off, empty, or an empty bank: nothing.
    cc.fixtures[0] = Fixture{};
    count_pixels(cc);
    EXPECT_EQ(collect(cc), 0);
    config::set_one_fixture(cc, 60);
    cc.protocol = pixfrog::led::Protocol::Off;
    EXPECT_EQ(collect(cc), 0);
    cc.protocol = pixfrog::led::Protocol::WS2815;
    EXPECT_EQ(for_each_fixture_patch(cc, ProfileBank{}, [](const FixturePatch&) {}), 0);
}

// The pro Shutter's ladder, the manual Strobe's dead band, and what each lets
// out over time.
static void test_shutter_and_strobe() {
    EXPECT_EQ(shutter_from_dmx(0).kind, kShutterClosed);
    EXPECT_EQ(shutter_from_dmx(31).kind, kShutterClosed);
    EXPECT_EQ(shutter_from_dmx(32).kind, kShutterOpen);
    EXPECT_EQ(shutter_from_dmx(64).kind, kShutterStrobe);
    EXPECT_EQ(shutter_from_dmx(64).hz10, 10);   // 1 Hz at the bottom of the band
    EXPECT_EQ(shutter_from_dmx(95).hz10, 250);  // 25 Hz at the top
    EXPECT_EQ(shutter_from_dmx(100).kind, kShutterOpen);
    EXPECT_EQ(shutter_from_dmx(128).kind, kShutterPulse);
    EXPECT_EQ(shutter_from_dmx(128).hz10, 5);
    EXPECT_EQ(shutter_from_dmx(159).hz10, 100);
    EXPECT_EQ(shutter_from_dmx(170).kind, kShutterOpen);
    EXPECT_EQ(shutter_from_dmx(192).kind, kShutterRandom);
    EXPECT_EQ(shutter_from_dmx(223).hz10, 200);
    EXPECT_EQ(shutter_from_dmx(255).kind, kShutterOpen);

    EXPECT_EQ(strobe_hz10_from_dmx(0), 0);
    EXPECT_EQ(strobe_hz10_from_dmx(9), 0);  // the dead band: a fader near 0 does not flicker
    EXPECT_EQ(strobe_hz10_from_dmx(10), 10);
    EXPECT_EQ(strobe_hz10_from_dmx(255), 250);
    EXPECT_EQ(strobe_from_dmx(5).kind, kShutterOpen);
    EXPECT_EQ(strobe_from_dmx(10).kind, kShutterStrobe);

    const ShutterState open{}, closed{ kShutterClosed, 0 };
    EXPECT_EQ(shutter_level(open, 123, 0), 255);
    EXPECT_EQ(shutter_level(closed, 123, 0), 0);
    const ShutterState pulse{ kShutterPulse, 10 };  // 1 Hz: dark, full at half, dark
    EXPECT_TRUE(shutter_level(pulse, 0, 0) <= 1);
    EXPECT_TRUE(shutter_level(pulse, 500, 0) >= 254);
    EXPECT_TRUE(shutter_level(pulse, 250, 0) > 100 && shutter_level(pulse, 250, 0) < 160);
    // Random strobe at 2 Hz: one 30 ms flash a period, at a moment of its own
    // for each fixture.
    const ShutterState rnd{ kShutterRandom, 20 };
    auto lit_ms = [&](uint32_t seed, uint32_t from, uint32_t to) {
        uint32_t n = 0;
        for (uint32_t t = from; t < to; ++t)
            n += shutter_level(rnd, t, seed) ? 1 : 0;
        return n;
    };
    EXPECT_EQ(lit_ms(1, 0, 500), 30u);  // each period, one flash
    EXPECT_EQ(lit_ms(1, 0, 5000), 300u);
    uint32_t together = 0;  // two fixtures do not flash in step
    for (uint32_t t = 0; t < 5000; ++t)
        together += shutter_level(rnd, t, 1) && shutter_level(rnd, t, 2) ? 1 : 0;
    EXPECT_TRUE(together < 150);
    EXPECT_EQ(shutter_level(ShutterState{ kShutterRandom, 0 }, 7, 1), 255);
    EXPECT_EQ(shutter_level(ShutterState{ kShutterPulse, 0 }, 7, 1), 255);
}

static void test_control_decode_fixture() {
    using namespace pixfrog::config;
    Profile p{};
    const FixFn fns[] = { FixFn::Dimmer,  FixFn::Red,     FixFn::Green,  FixFn::Blue,
                          FixFn::White,   FixFn::Shutter, FixFn::Bank,   FixFn::Speed,
                          FixFn::Param,   FixFn::PhWave,  FixFn::PhRate, FixFn::PhSpread,
                          FixFn::PhWidth, FixFn::Block,   FixFn::Groups, FixFn::Wings,
                          FixFn::None,    FixFn::Red };
    for (FixFn fn : fns)
        p.slots[p.count++] = profile_slot(fn);
    p.slots[0].arg  = kProfileArgFine;  // the dimmer takes two channels
    p.slots[17].arg = 2;                // the last red is colour 3's
    EXPECT_EQ(profile_footprint(p), 19);
    const uint8_t dmx[19] = { 0x80, 0x40, 10, 20,  30, 77, 1, 24, 90, 5,
                              16,   40,   32, 128, 3,  4,  2, 99, 200 };
    FixtureFrame f;
    decode_fixture(p, dmx, f);
    EXPECT_EQ(f.dimmer, 0x8040);
    EXPECT_EQ(f.color[0][0], 10);
    EXPECT_EQ(f.color[0][1], 20);
    EXPECT_EQ(f.color[0][2], 30);
    EXPECT_EQ(f.white, 77);
    EXPECT_EQ(f.shutter.kind, kShutterClosed);  // 1: the pro shutter's closed band
    EXPECT_EQ(f.bank, 2);                       // band 3
    EXPECT_EQ(f.fx.speed, 90);
    EXPECT_EQ(f.fx.param, 5);
    EXPECT_EQ(f.fx.ph_wave, kPhaserSin);
    EXPECT_EQ(f.fx.ph_rate, 40);
    EXPECT_EQ(f.fx.ph_spread, 32);
    EXPECT_EQ(f.fx.ph_width, 128);
    EXPECT_EQ(f.fx.block, 3);
    EXPECT_EQ(f.fx.groups, 4);
    EXPECT_EQ(f.fx.wings, 2);
    // A PWM's attack and decay: 0 the effect's own, 1 none, then the share.
    Profile env{};
    env.slots[env.count++] = profile_slot(FixFn::PhAttack);
    env.slots[env.count++] = profile_slot(FixFn::PhDecay);
    const uint8_t soft[2]  = { 90, 1 };
    FixtureFrame fe;
    decode_fixture(env, soft, fe);
    EXPECT_EQ(fe.fx.ph_attack, 90);
    EXPECT_EQ(fe.fx.ph_decay, 0);
    const uint8_t own[2] = { 0, 0 };
    decode_fixture(env, own, fe);
    EXPECT_EQ(fe.fx.ph_attack + fe.fx.ph_decay, -2);
    EXPECT_EQ(f.color[2][0], 200);
    EXPECT_EQ(f.color[2][1], -1);  // not in the profile
    EXPECT_EQ(f.color[1][0], -1);

    // Everything at 0: dark dimmer, closed (pro) shutter, no effect, nothing
    // overridden.
    const uint8_t zero[19] = {};
    decode_fixture(p, zero, f);
    EXPECT_EQ(f.dimmer, 0);
    EXPECT_EQ(f.shutter.kind, kShutterClosed);
    EXPECT_EQ(f.bank, -1);
    EXPECT_EQ(f.fx.speed + f.fx.param + f.fx.ph_wave + f.fx.ph_rate + f.fx.block, -5);
    EXPECT_EQ(f.color[0][0], 0);  // in the profile, at 0

    // No dimmer in the profile: full. An 8-bit dimmer spans the 16-bit range.
    Profile rgb{};
    profile_apply_preset(rgb, ProfilePreset::Rgb);
    decode_fixture(rgb, dmx, f);
    EXPECT_EQ(f.dimmer, kMasterFull);
    Profile dim{};
    profile_apply_preset(dim, ProfilePreset::DimRgb);
    const uint8_t full[4] = { 255, 1, 2, 3 };
    decode_fixture(dim, full, f);
    EXPECT_EQ(f.dimmer, kMasterFull);
    EXPECT_EQ(f.color[0][2], 3);
}

static void test_control_render_fixture() {
    using namespace pixfrog::config;
    uint8_t b[8 * 4];
    // The bank: effect 0 a steady green, effect 1 a white chase.
    auto bank = [](size_t i, Effect& e) {
        if (i > 1) return false;
        e            = Effect{};
        e.num_colors = 1;
        if (i == 0) {
            e.colors[0][1] = 180;
        } else {
            e.generator = kSceneFxChase;
            std::memset(e.colors[0], 255, 3);
        }
        return true;
    };
    FixtureFrame f;
    f.color[0][0] = 100;
    f.color[0][1] = 50;
    f.color[0][2] = 25;

    // No effect: the fixture's colour, steady, on every pixel.
    std::memset(b, 0xEE, sizeof(b));
    render_fixture(b, sizeof(b), 4, 3, f, 0, bank);
    EXPECT_EQ(b[0], 100);
    EXPECT_EQ(b[10], 50);
    EXPECT_EQ(b[11], 25);
    EXPECT_EQ(b[12], 0xEE);  // nothing past the fixture
    // The dimmer scales it; at 0 the fixture is dark.
    f.dimmer = 0x8000;
    render_fixture(b, sizeof(b), 4, 3, f, 0, bank);
    EXPECT_EQ(b[0], 50);
    f.dimmer = 0;
    render_fixture(b, sizeof(b), 4, 3, f, 0, bank);
    EXPECT_EQ(b[0] + b[1] + b[2], 0);
    f.dimmer = kMasterFull;
    // The strobe: lit at the start of a period, dark after the flash.
    f.strobe = ShutterState{ kShutterStrobe, 10 };  // 1 Hz
    render_fixture(b, sizeof(b), 4, 3, f, 0, bank);
    EXPECT_EQ(b[0], 100);
    render_fixture(b, sizeof(b), 4, 3, f, 500, bank);
    EXPECT_EQ(b[0], 0);
    f.strobe = ShutterState{};
    // A closed shutter darkens the fixture whatever its dimmer; a pulse at its
    // crest is full, at its trough dark.
    f.shutter = ShutterState{ kShutterClosed, 0 };
    render_fixture(b, sizeof(b), 4, 3, f, 0, bank);
    EXPECT_EQ(b[0], 0);
    f.shutter = ShutterState{ kShutterPulse, 10 };  // 1 Hz
    render_fixture(b, sizeof(b), 4, 3, f, 500, bank);
    EXPECT_EQ(b[0], 100);
    render_fixture(b, sizeof(b), 4, 3, f, 0, bank);
    EXPECT_EQ(b[0], 0);
    f.shutter = ShutterState{};
    // RGBW: the white channel lights the white LED, the generators leave it at 0.
    f.white = 66;
    render_fixture(b, sizeof(b), 4, 4, f, 0, bank);
    EXPECT_EQ(b[0], 100);
    EXPECT_EQ(b[3], 66);
    EXPECT_EQ(b[15], 66);
    f.white = 0;

    // An effect of the bank, in its own colour while the desk's are at 0.
    FixtureFrame g;
    g.bank = 0;
    std::memset(g.color[0], 0, sizeof(g.color[0]));
    render_fixture(b, sizeof(b), 4, 3, g, 0, bank);
    EXPECT_EQ(b[0], 0);
    EXPECT_EQ(b[1], 180);
    g.color[0][0] = 200;  // a desk colour replaces the effect's
    render_fixture(b, sizeof(b), 4, 3, g, 0, bank);
    EXPECT_EQ(b[0], 200);
    EXPECT_EQ(b[1], 0);
    g.color[1][2] = 9;  // a second colour raises the palette
    g.bank        = 1;
    g.color[0][0] = 0;
    render_fixture(b, sizeof(b), 8, 3, g, 0, bank);
    EXPECT_EQ(b[0], 255);        // the chase's own first head
    EXPECT_EQ(b[4 * 3 + 2], 9);  // the second colour's head, half the run on
    // A band past the bank is no effect: plain colour 1, the desk's.
    g.bank = 5;
    render_fixture(b, sizeof(b), 4, 3, g, 0, bank);
    EXPECT_EQ(b[0] + b[1] + b[2], 0);

    // The override channels act on the effect.
    FixtureFrame h;
    h.bank = 1;
    render_fixture(b, sizeof(b), 8, 3, h, 0, bank);
    EXPECT_EQ(b[0], 255);
    EXPECT_EQ(b[7 * 3], 0);
    h.fx.wings = 2;  // both ends lit
    render_fixture(b, sizeof(b), 8, 3, h, 0, bank);
    EXPECT_EQ(b[0], 255);
    EXPECT_EQ(b[7 * 3], 255);
    EXPECT_EQ(b[3 * 3], 0);

    // The phaser channels work on a plain colour too: a still ramp down climbs
    // along the fixture.
    FixtureFrame k;
    std::memset(k.color[0], 0, sizeof(k.color[0]));
    k.color[0][0]  = 240;
    k.fx.ph_wave   = kPhaserRampDown;
    k.fx.ph_spread = 16;
    render_fixture(b, sizeof(b), 8, 3, k, 0, bank);
    EXPECT_EQ(b[0], 240 * 16 >> 8);
    EXPECT_EQ(b[4 * 3], 240 * 144 >> 8);
    EXPECT_EQ(b[7 * 3], 240 * 240 >> 8);

    // A buffer too small for the fixture is left alone.
    b[0] = 0x5A;
    render_fixture(b, 5, 8, 3, k, 0, bank);
    EXPECT_EQ(b[0], 0x5A);
}

// A pick of the look settles before it fades, cuts at fade 0, and counts
// one step a frame however many times the frame ticks it.
static void test_look_fade_settles_then_crossfades() {
    LookFade f;
    EXPECT_EQ(look_tick(f, 5, 1000, 100), 5);  // the first pick shows at once
    EXPECT_TRUE(!look_fading(f, 100));
    EXPECT_EQ(look_tick(f, 7, 1000, 116), 5);  // settling
    EXPECT_EQ(look_tick(f, 7, 1000, 116), 5);  // the same frame again: no step
    EXPECT_EQ(look_tick(f, 7, 1000, 132), 5);
    EXPECT_EQ(look_tick(f, 7, 1000, 148), 7);  // the third frame: the fade starts
    EXPECT_TRUE(look_fading(f, 148));
    EXPECT_EQ(f.from, 5);
    EXPECT_TRUE(look_fading(f, 1147));
    EXPECT_TRUE(!look_fading(f, 1148));
    EXPECT_EQ(look_tick(f, 9, 1000, 164), 7);  // a pick that comes back before settling...
    EXPECT_EQ(look_tick(f, 7, 1000, 180), 7);  // ...is no change
    EXPECT_EQ(look_tick(f, 9, 1000, 196), 7);
    EXPECT_EQ(look_tick(f, 9, 1000, 212), 7);  // it restarted its count
    EXPECT_EQ(look_tick(f, 3, 0, 228), 3);     // fade 0: a cut, the running fade dropped
    EXPECT_TRUE(!look_fading(f, 228));
}

// A fixture's Effect channel crossfades over its FX fade channel.
static void test_fixture_effect_fade() {
    using namespace pixfrog::config;
    ProfileBank bank{};
    bank.count                = 1;
    bank.profiles[0].count    = 2;
    bank.profiles[0].slots[0] = profile_slot(FixFn::Bank);
    bank.profiles[0].slots[1] = profile_slot(FixFn::FxFade);
    ChannelConfig cc{};
    cc.protocol = led::Protocol::WS2815;
    cc.packing  = kChanNoPixelMap | kChanFixtureCtl;
    set_one_fixture(cc, 10);
    set_fix_address(cc, 10, 1);
    static uint8_t uni[512];
    std::memset(uni, 0, sizeof(uni));
    auto get_uni = [&](uint16_t u) -> const uint8_t* { return u == 10 ? uni : nullptr; };
    auto get_fx  = [](size_t i, Effect& e) {
        if (i > 1) return false;
        e              = Effect{};
        e.generator    = kSceneFxSolid;
        e.num_colors   = 1;
        e.colors[0][0] = i == 0 ? 255 : 0;  // red, then blue
        e.colors[0][2] = i == 1 ? 255 : 0;
        return true;
    };
    static FixtureFx st[kMaxFixtures];
    static uint8_t buf[10 * 3], scratch[10 * 3];
    auto frame = [&](uint8_t effect, uint8_t fade, uint64_t t) {
        uni[0] = effect;
        uni[1] = fade;
        render_fixtures(buf, sizeof(buf), cc, bank, t, get_uni, get_fx, false, st, scratch);
    };
    frame(8, 10, 1000);  // effect 1, 1 s fades
    EXPECT_EQ(buf[0], 255);
    frame(16, 10, 1016);  // effect 2: settling
    frame(16, 10, 1032);
    EXPECT_EQ(buf[0], 255);
    frame(16, 10, 1048);  // the fade starts, from red
    EXPECT_EQ(buf[0], 255);
    EXPECT_EQ(buf[2], 0);
    frame(16, 10, 1548);  // half way
    EXPECT_TRUE(buf[0] > 100 && buf[0] < 155);
    EXPECT_TRUE(buf[2] > 100 && buf[2] < 155);
    EXPECT_EQ(buf[9 * 3], buf[0]);  // the whole fixture
    frame(16, 10, 2048);
    EXPECT_EQ(buf[0], 0);
    EXPECT_EQ(buf[2], 255);
    // A fader ridden through the bands never settles: no fade, no flicker.
    for (int i = 0; i < 10; ++i) {
        frame(i & 1 ? 8 : 24, 10, 3000 + 16u * i);
        EXPECT_EQ(buf[2], 255);
    }
    // Fade 0: a cut.
    frame(8, 0, 4000);
    EXPECT_EQ(buf[0], 255);
    EXPECT_EQ(buf[2], 0);
    // No scratch to draw the old look in: a cut too.
    frame(16, 10, 5000);
    render_fixtures(buf, sizeof(buf), cc, bank, 5016, get_uni, get_fx, false, st, nullptr);
    EXPECT_EQ(buf[2], 255);
}

static void test_control_render_channel() {
    using namespace pixfrog::config;
    const ProfileBank bank = default_profiles();
    ChannelConfig cc       = control_chan();  // RGB @1, RGB FX @4, Dim RGB @10 (reversed)
    static uint8_t uni[512];
    std::memset(uni, 0, sizeof(uni));
    const uint8_t frame[13] = { 10, 20, 30, /* RGB FX */ 0, 0, 200, 0, 0, 0, /* Dim RGB */ 128,
                                60, 0,  0 };
    std::memcpy(uni, frame, sizeof(frame));
    auto get_uni = [&](uint16_t u) -> const uint8_t* { return u == 10 ? uni : nullptr; };
    auto no_fx   = [](size_t, Effect&) { return false; };
    static uint8_t buf[64 * 3];
    std::memset(buf, 0xEE, sizeof(buf));
    render_fixtures(buf, sizeof(buf), cc, bank, 0, get_uni, no_fx);
    EXPECT_EQ(buf[0], 10);
    EXPECT_EQ(buf[19 * 3 + 2], 30);
    EXPECT_EQ(buf[20 * 3 + 2], 200);
    EXPECT_EQ(buf[39 * 3 + 2], 200);
    EXPECT_EQ(buf[40 * 3], 30);  // 60 at half
    EXPECT_EQ(buf[59 * 3], 30);
    EXPECT_EQ(buf[60 * 3], 0xEE);  // nothing past the strip

    // LEDs in no fixture have no pixel; a fixture whose universe is missing is dark.
    cc.fixtures[1] = make_fixture(25, 10, false, 2);
    count_pixels(cc);
    render_fixtures(buf, sizeof(buf), cc, bank, 0, get_uni, no_fx);
    EXPECT_EQ(buf[20 * 3 + 2], 200);
    EXPECT_EQ(buf[30 * 3], 30);
    set_fix_address(cc, 11, 1);
    render_fixtures(buf, sizeof(buf), cc, bank, 0, get_uni, no_fx);
    EXPECT_EQ(buf[0] + buf[20 * 3 + 2] + buf[30 * 3], 0);
    // A buffer too small is left alone.
    buf[0] = 0x5A;
    render_fixtures(buf, 10, cc, bank, 0, get_uni, no_fx);
    EXPECT_EQ(buf[0], 0x5A);
}

// The auto-patch in blocks: the pixel-mapped outputs first, then the fixtures
// of the outputs under fixture control — each block opening a universe.
static void test_control_auto_patch() {
    using namespace pixfrog::config;
    const ProfileBank bank = default_profiles();
    ChannelConfig chans[4];
    for (auto& c : chans)
        c = fixture_chan(60);
    chans[0]             = control_chan();                     // 13 channels
    chans[1].packing     = kChanNoPixelMap | kChanFixtureCtl;  // one RGB fixture, 3 channels
    chans[3].packing     = kChanNoPixelMap | kChanFixtureCtl;
    chans[3].fixtures[0] = make_fixture(0, 60, false, 3);  // Full: 16 channels
    uint16_t uni[4], dmx[4], after = 9;
    size_t used = 0;

    // Aligned, no control universe: the fixtures' block first — every
    // output's fixtures opening a universe — then the pixels.
    AutoPatchOptions o;
    o.base = 20;
    EXPECT_EQ(compute_auto_patch(o, chans, 4, uni, dmx, &after, &bank, &used), 24);
    EXPECT_EQ(uni[0], 20);
    EXPECT_EQ(uni[1], 21);
    EXPECT_EQ(uni[3], 22);
    EXPECT_EQ(uni[2], 23);  // the 180 pixel channels, last
    EXPECT_EQ(dmx[0] + dmx[1] + dmx[2] + dmx[3], 4);
    EXPECT_EQ(after, 0);
    EXPECT_EQ(used, 4u);
    // The fixtures at their own address.
    EXPECT_TRUE(!pixel_mapped(chans[0]) && fixture_controlled(chans[0]));
    EXPECT_EQ(fix_universe(chans[0]), 20);
    EXPECT_EQ(fix_dmx_start(chans[0]), 1);
    EXPECT_EQ(chans[0].universe_start, 20);  // not pixel-mapped: its address mirrors it
    EXPECT_TRUE(pixel_mapped(chans[2]) && !fixture_controlled(chans[2]));

    // With the control universe: the first block, one universe at the base,
    // everything after it.
    o.control        = true;
    uint16_t ctl_uni = 0;
    EXPECT_EQ(compute_auto_patch(o, chans, 4, uni, dmx, &after, &bank, &used, &ctl_uni), 25);
    EXPECT_EQ(ctl_uni, 20);
    EXPECT_EQ(fix_universe(chans[0]), 21);
    EXPECT_EQ(uni[2], 24);
    EXPECT_EQ(used, 5u);
    o.control = false;

    // Compact: the fixtures follow each other inside a universe, and a layout
    // asked for every output only reaches the pixel-mapped one.
    o.compact = true;
    o.packing = kPackWholePixels;
    EXPECT_EQ(compute_auto_patch(o, chans, 4, uni, dmx, &after, &bank, &used), 22);
    EXPECT_EQ(pixel_layout(chans[2]), kPackWholePixels);
    EXPECT_TRUE(!pixel_mapped(chans[0]));
    EXPECT_EQ(uni[0], 20);
    EXPECT_EQ(dmx[0], 1);
    EXPECT_EQ(dmx[1], 14);  // after the 13 channels of output 1
    EXPECT_EQ(uni[3], 20);
    EXPECT_EQ(dmx[3], 17);  // after output 2's 3
    EXPECT_EQ(uni[2], 21);  // the pixels open the universe after
    EXPECT_EQ(used, 2u);

    // A base of their own for the fixtures: the pixels then follow the
    // base, and adding fixtures no longer moves them.
    o.fix_base = 100;
    EXPECT_EQ(compute_auto_patch(o, chans, 4, uni, dmx, &after, &bank, &used), 101);
    EXPECT_EQ(uni[2], 20);
    EXPECT_EQ(fix_universe(chans[0]), 100);
    EXPECT_EQ(fix_universe(chans[3]), 100);
    EXPECT_EQ(fix_dmx_start(chans[3]), 17);
    EXPECT_EQ(used, 2u);  // one of pixels, one of fixtures
    o.fix_base = 10;      // ... or below them: the end is the pixels'
    EXPECT_EQ(compute_auto_patch(o, chans, 4, uni, dmx, &after, &bank, &used), 21);
    EXPECT_EQ(fix_universe(chans[0]), 10);
    o.fix_base = -1;

    // An output driven both ways sits in both blocks: its fixtures in the
    // first, its pixels in the second.
    set_dmx_modes(chans[2], true, true);
    EXPECT_EQ(compute_auto_patch(o, chans, 4, uni, dmx, &after, &bank, &used), 22);
    EXPECT_EQ(fix_universe(chans[2]), 20);  // its one RGB fixture, between outputs 2 and 4
    EXPECT_EQ(fix_dmx_start(chans[2]), 17);
    EXPECT_EQ(fix_dmx_start(chans[3]), 20);
    EXPECT_EQ(uni[2], 21);  // its pixels
    EXPECT_EQ(dmx[2], 1);
    // ... and one driven neither way takes no room at all: parked after.
    set_dmx_modes(chans[2], false, false);
    EXPECT_EQ(compute_auto_patch(o, chans, 4, uni, dmx, &after, &bank, &used), 21);
    EXPECT_EQ(fix_universe(chans[0]), 20);  // the fixtures' block starts at the base
    EXPECT_EQ(uni[2], 21);
    EXPECT_EQ(used, 1u);
    EXPECT_EQ(channel_universes_used(chans[2], &bank), 0u);

    // A first fixture that would not fit in what is left opens the next
    // universe: the output's fixture address says where that fixture is.
    ChannelConfig tight[2] = { chans[3], chans[3] };
    for (uint16_t k = 0; k < 31; ++k)  // 31 Full fixtures: 496 channels
        tight[0].fixtures[k] = make_fixture(k, 1, false, 3);
    tight[0].fixtures[31] = make_fixture(31, 1, false, 0);  // + RGB: 499, 13 left
    EXPECT_EQ(compute_auto_patch(o, tight, 2, uni, dmx, &after, &bank), 22);
    EXPECT_EQ(fix_universe(tight[1]), 21);  // the Full profile needs 16
    EXPECT_EQ(fix_dmx_start(tight[1]), 1);
}

// An output driven both ways: its pixels on one range, its fixtures' channels
// on another. A fixture whose Effect channel is at 0 shows its pixels under
// its dimmer and shutter; above 0 it plays the effect of the bank.
static void test_pixels_plus_fixtures() {
    using namespace pixfrog::config;
    const ProfileBank bank = default_profiles();  // 2 = RGB FX: R G B Effect Speed Shutter
    ChannelConfig cc       = fixture_chan(8);
    cc.universe_start      = 1;
    cc.dmx_start           = 1;
    cc.fixtures[0]         = make_fixture(0, 4, false, 1);  // Dim RGB: Dimmer R G B
    cc.fixtures[1]         = make_fixture(4, 4, false, 2);
    set_dmx_modes(cc, true, true);
    set_fix_address(cc, 10, 101);
    EXPECT_EQ(fix_universe(cc), 10);
    EXPECT_EQ(fix_dmx_start(cc), 101);
    EXPECT_EQ(pixel_universes_used(cc), 1u);
    EXPECT_EQ(fixture_universes_used(cc, &bank), 1u);
    EXPECT_EQ(channel_universes_used(cc, &bank), 2u);
    // Both ranges feed the output.
    static uint16_t map[kMaxUniverseNumber + 1];
    uint8_t slots[4];
    size_t unmapped = 0;
    EXPECT_EQ(build_universe_map(&cc, 1, map, slots, 4, &unmapped, &bank), 2);
    EXPECT_EQ(map[1], 0);
    EXPECT_EQ(map[10], 1);
    EXPECT_EQ(slots[0] & slots[1], 1);
    EXPECT_EQ(unmapped, 0u);

    static uint8_t pix[512], fix[512];
    for (int i = 0; i < 24; ++i)
        pix[i] = static_cast<uint8_t>(100 + i);  // the eight pixels' data
    std::memset(fix, 0, sizeof(fix));
    auto get_uni = [&](uint16_t u) -> const uint8_t* {
        return u == 1 ? pix : u == 10 ? fix : nullptr;
    };
    Effect solid{};
    solid.generator    = kSceneFxSolid;
    solid.num_colors   = 1;
    solid.colors[0][2] = 200;
    auto get_fx        = [&](size_t i, Effect& e) {
        e = solid;
        return i == 0;
    };
    auto render = [&](uint8_t* out) {
        decode_pixels(out, 24, cc, get_uni);
        render_fixtures(out, 24, cc, bank, 0, get_uni, get_fx, true);
    };
    uint8_t out[24];
    // Fixture 1 (Dim RGB, no Effect channel): its pixels, at its dimmer — here 0.
    // Fixture 2: Effect at 0, shutter open, no dimmer channel: its pixels as sent.
    render(out);
    EXPECT_EQ(out[0] + out[11], 0);
    EXPECT_EQ(out[12], 112);
    EXPECT_EQ(out[23], 123);
    fix[100] = 255;  // fixture 1's dimmer up: its pixels, whatever its R G B say
    fix[101] = 9;
    render(out);
    EXPECT_EQ(out[0], 100);
    EXPECT_EQ(out[11], 111);
    fix[100] = 128;  // ... and at half
    render(out);
    EXPECT_TRUE(out[0] >= 49 && out[0] <= 51);
    // Fixture 2's Effect channel on the first effect: the effect, not the pixels.
    fix[104 + 3] = 8;
    render(out);
    EXPECT_EQ(out[12], 0);
    EXPECT_EQ(out[14], 200);
    EXPECT_EQ(out[23], 200);
    fix[104 + 3] = 16;  // an effect that is not in the bank: the pixels stay
    render(out);
    EXPECT_EQ(out[12], 112);
    // 1-7: the desk's plain colour, over the pixels — the RGB fixture it
    // would be alone, whatever the bank holds.
    fix[104 + 3] = 3;
    fix[104]     = 10;
    fix[105]     = 20;
    fix[106]     = 30;
    render(out);
    EXPECT_EQ(out[12], 10);
    EXPECT_EQ(out[13], 20);
    EXPECT_EQ(out[23], 30);
    EXPECT_TRUE(out[0] >= 49 && out[0] <= 51);  // fixture 1 keeps its pixels, at its half
    fix[104] = fix[105] = fix[106] = 0;
    fix[104 + 3]                   = 0;
    fix[104 + 5] = 255;  // shutter strobing at 25 Hz: dark in the second half of a period
    decode_pixels(out, 24, cc, get_uni);
    render_fixtures(out, 24, cc, bank, 30, get_uni, get_fx, true);
    EXPECT_EQ(out[12] + out[23], 0);
    EXPECT_TRUE(out[0] > 0);  // fixture 1 is not strobed
    // The fixtures' universe missing: the pixels are left as they came.
    auto only_pix = [&](uint16_t u) -> const uint8_t* { return u == 1 ? pix : nullptr; };
    decode_pixels(out, 24, cc, only_pix);
    render_fixtures(out, 24, cc, bank, 0, only_pix, get_fx, true);
    EXPECT_EQ(out[0], 100);
    EXPECT_EQ(out[23], 123);

    // Fixture control switched on where pixels are patched — an address never
    // set is universe 0: it moves past everything, once.
    {
        ChannelConfig rig[3]  = { fixture_chan(300), fixture_chan(60), fixture_chan(60) };
        rig[0].universe_start = 0;  // 900 channels: universes 0-1
        rig[1].universe_start = 2;
        set_dmx_modes(rig[1], true, true);
        set_fix_address(rig[1], 7, 1);  // its fixtures on universe 7
        rig[2].protocol       = led::Protocol::Off;
        rig[2].universe_start = 30;  // off: not counted
        auto get              = [&](size_t i) -> const ChannelConfig& { return rig[i]; };
        ChannelConfig edit    = rig[0];  // fixture address 0.1: inside its own pixels
        EXPECT_TRUE(fixtures_clear_of_pixels(edit, 0, 3, get, &bank));
        EXPECT_EQ(fix_universe(edit), 8);  // after output 2's fixtures
        EXPECT_EQ(fix_dmx_start(edit), 1);
        EXPECT_TRUE(!fixtures_clear_of_pixels(edit, 0, 3, get, &bank));  // clear already
        set_fix_address(edit, 2, 40);                                    // inside output 2's pixels
        EXPECT_TRUE(fixtures_clear_of_pixels(edit, 0, 3, get, &bank));
        EXPECT_EQ(fix_universe(edit), 8);
        set_fix_address(edit, 5, 40);  // a free universe: left alone, address and all
        EXPECT_TRUE(!fixtures_clear_of_pixels(edit, 0, 3, get, &bank));
        EXPECT_EQ(fix_dmx_start(edit), 40);
        rig[1].universe_start = 32767;  // nothing past the last universe: it stops there
        set_fix_address(edit, 32767, 1);
        EXPECT_TRUE(fixtures_clear_of_pixels(edit, 0, 3, get, &bank));
        EXPECT_EQ(fix_universe(edit), 32767);
    }

    // Neither: no run, no patch, no universe.
    set_dmx_modes(cc, false, false);
    EXPECT_EQ(pixel_layout(cc), kPackWholePixels * 0 + pixel_layout(cc));
    EXPECT_EQ(channel_universes_used(cc, &bank), 0u);
    EXPECT_EQ(build_universe_map(&cc, 1, map, slots, 4, &unmapped, &bank), 0);
    // Fixtures alone, from their own address: the pixel address plays no part.
    set_dmx_modes(cc, false, true);
    EXPECT_EQ(pixel_universes_used(cc), 0u);
    EXPECT_EQ(build_universe_map(&cc, 1, map, slots, 4, &unmapped, &bank), 1);
    EXPECT_EQ(map[10], 0);
    EXPECT_EQ(map[1], kNoSlot);
}

static void test_scene_all_effects_bounded() {
    using namespace pixfrog::config;
    constexpr int kN = 1024;
    static uint8_t buf[kN * 4 + 8];
    for (uint8_t fx = 0; fx < kSceneFxCount; ++fx)
        for (int n : { 1, 2, 7, kN })
            for (uint8_t speed : { 0, 1, 255 })
                for (uint8_t param : { 0, 1, 255 }) {
                    SceneV3 s = with_color(
                        with_color(mk_scene(fx, 255, 1, 2, speed, param), 3, 4, 5), 6, 7, 8);
                    s = with_color(s, 9, 10, 11);
                    std::memset(buf, 0xCD, sizeof(buf));
                    fill_scene_pattern(buf, sizeof(buf), static_cast<uint16_t>(n), 4, s,
                                       0xFFFFFFF0u);
                    bool ok = buf[n * 4] == 0xCD;
                    for (int i = 0; i < n; ++i)
                        ok = ok && buf[i * 4 + 3] == 0;
                    EXPECT_TRUE(ok);
                }
}

static void test_hue_wheel_endpoints() {
    uint8_t r, g, b;
    hue_to_rgb(0, &r, &g, &b);
    EXPECT_EQ(r, 255);
    EXPECT_EQ(g, 0);
    EXPECT_EQ(b, 0);
    hue_to_rgb(120, &r, &g, &b);
    EXPECT_EQ(g, 255);
    EXPECT_EQ(r, 0);
    hue_to_rgb(240, &r, &g, &b);
    EXPECT_EQ(b, 255);
    EXPECT_EQ(g, 0);
    hue_to_rgb(359, &r, &g, &b);
    EXPECT_EQ(r, 255);            // wraps back toward red
    hue_to_rgb(720, &r, &g, &b);  // modulo
    EXPECT_EQ(r, 255);
    EXPECT_EQ(g, 0);
    EXPECT_EQ(b, 0);
}

// ── 2-source merge (HTP/LTP) ────────────────────────────────────────────────

constexpr int64_t kTestTimeoutUs = 10'000'000;

static void test_merge_single_source_passthrough() {
    MergeState m{};
    uint8_t staging[2 * kUniverseSize] = {};
    uint8_t dst[kUniverseSize]         = {};
    uint8_t frame[4]                   = { 10, 20, 30, 40 };

    EXPECT_TRUE(merge_ingest(m, staging, dst, frame, sizeof(frame), 0xA1, false, 1'000'000,
                             kTestTimeoutUs));
    EXPECT_EQ(merge_active_count(m), 1);
    EXPECT_EQ(dst[0], 10);
    EXPECT_EQ(dst[3], 40);
}

static void test_merge_htp_two_sources() {
    MergeState m{};
    uint8_t staging[2 * kUniverseSize] = {};
    uint8_t dst[kUniverseSize]         = {};
    uint8_t a[3]                       = { 100, 5, 200 };
    uint8_t b[3]                       = { 50, 60, 250 };

    EXPECT_TRUE(
        merge_ingest(m, staging, dst, a, sizeof(a), 0xA1, false, 1'000'000, kTestTimeoutUs));
    EXPECT_TRUE(
        merge_ingest(m, staging, dst, b, sizeof(b), 0xB2, false, 1'100'000, kTestTimeoutUs));
    EXPECT_EQ(merge_active_count(m), 2);
    EXPECT_EQ(dst[0], 100);  // max(100, 50)
    EXPECT_EQ(dst[1], 60);   // max(5, 60)
    EXPECT_EQ(dst[2], 250);  // max(200, 250)
}

static void test_merge_ltp_last_frame_wins() {
    MergeState m{};
    uint8_t staging[2 * kUniverseSize] = {};
    uint8_t dst[kUniverseSize]         = {};
    uint8_t a[3]                       = { 100, 100, 100 };
    uint8_t b[3]                       = { 1, 2, 3 };

    EXPECT_TRUE(merge_ingest(m, staging, dst, a, sizeof(a), 0xA1, true, 1'000'000, kTestTimeoutUs));
    EXPECT_TRUE(merge_ingest(m, staging, dst, b, sizeof(b), 0xB2, true, 1'100'000, kTestTimeoutUs));
    EXPECT_EQ(merge_active_count(m), 2);  // both tracked (for reporting)…
    EXPECT_EQ(dst[0], 1);                 // …but the last frame wins
    EXPECT_EQ(dst[1], 2);
    EXPECT_EQ(dst[2], 3);
}

static void test_merge_third_source_rejected() {
    MergeState m{};
    uint8_t staging[2 * kUniverseSize] = {};
    uint8_t dst[kUniverseSize]         = {};
    uint8_t frame[1]                   = { 9 };

    EXPECT_TRUE(merge_ingest(m, staging, dst, frame, 1, 0xA1, false, 1'000'000, kTestTimeoutUs));
    EXPECT_TRUE(merge_ingest(m, staging, dst, frame, 1, 0xB2, false, 1'000'000, kTestTimeoutUs));
    EXPECT_TRUE(!merge_ingest(m, staging, dst, frame, 1, 0xC3, false, 1'000'000, kTestTimeoutUs));
    EXPECT_EQ(merge_active_count(m), 2);
}

static void test_merge_source_timeout_drops() {
    MergeState m{};
    uint8_t staging[2 * kUniverseSize] = {};
    uint8_t dst[kUniverseSize]         = {};
    uint8_t a[2]                       = { 100, 100 };
    uint8_t b[2]                       = { 10, 10 };

    merge_ingest(m, staging, dst, a, 2, 0xA1, false, 1'000'000, kTestTimeoutUs);
    merge_ingest(m, staging, dst, b, 2, 0xB2, false, 1'000'000, kTestTimeoutUs);
    EXPECT_EQ(dst[0], 100);  // HTP while both live

    // A goes silent past the timeout; B's next frame is exclusive again.
    const int64_t later = 1'000'000 + kTestTimeoutUs + 1;
    EXPECT_TRUE(merge_ingest(m, staging, dst, b, 2, 0xB2, false, later, kTestTimeoutUs));
    EXPECT_EQ(merge_active_count(m), 1);
    EXPECT_EQ(dst[0], 10);

    // …and a third sender can claim the freed slot.
    uint8_t c[2] = { 77, 77 };
    EXPECT_TRUE(merge_ingest(m, staging, dst, c, 2, 0xC3, false, later + 1, kTestTimeoutUs));
    EXPECT_EQ(merge_active_count(m), 2);
}

static void test_merge_fresh_claim_zeroes_staging() {
    MergeState m{};
    uint8_t staging[2 * kUniverseSize];
    std::memset(staging, 0xEE, sizeof(staging));  // dirt from a previous occupant
    uint8_t dst[kUniverseSize] = {};
    uint8_t a[8]               = { 10, 10, 10, 10, 10, 10, 10, 10 };
    uint8_t b[2]               = { 200, 200 };  // shorter frame

    merge_ingest(m, staging, dst, a, sizeof(a), 0xA1, false, 1'000'000, kTestTimeoutUs);
    merge_ingest(m, staging, dst, b, sizeof(b), 0xB2, false, 1'100'000, kTestTimeoutUs);
    EXPECT_EQ(dst[0], 200);  // max(10, 200)
    EXPECT_EQ(dst[2], 10);   // B's tail is zero, not 0xEE
    EXPECT_EQ(dst[7], 10);
    EXPECT_EQ(dst[8], 0);  // beyond both frames: zero, no dirt
}

static void test_merge_drop_and_claim_refresh() {
    MergeState m{};
    bool fresh = false;
    EXPECT_EQ(merge_claim(m, 0xA1, 1'000'000, &fresh), 0);
    EXPECT_TRUE(fresh);
    EXPECT_EQ(merge_claim(m, 0xA1, 2'000'000, &fresh), 0);  // refresh, same slot
    EXPECT_TRUE(!fresh);
    EXPECT_EQ(m.last_us[0], 2'000'000);

    merge_drop(m, 0xA1);
    EXPECT_EQ(merge_active_count(m), 0);
    merge_drop(m, 0xDEAD);  // dropping an unknown id is a no-op
}

static void test_merge_zero_id_coerced() {
    MergeState m{};
    // id 0 (the free-slot sentinel) is coerced to 1, so it still tracks.
    EXPECT_EQ(merge_claim(m, 0, 1'000'000, nullptr), 0);
    EXPECT_EQ(merge_active_count(m), 1);
    EXPECT_EQ(merge_claim(m, 1, 1'000'001, nullptr), 0);  // same source as id 0
    EXPECT_EQ(merge_active_count(m), 1);
}

static void test_merge_htp_full_universe() {
    MergeState m{};
    uint8_t staging[2 * kUniverseSize] = {};
    uint8_t dst[kUniverseSize]         = {};
    uint8_t a[kUniverseSize], b[kUniverseSize];
    for (size_t i = 0; i < kUniverseSize; ++i) {
        a[i] = static_cast<uint8_t>(i);
        b[i] = static_cast<uint8_t>(255 - i);
    }
    merge_ingest(m, staging, dst, a, sizeof(a), 0xA1, false, 1'000'000, kTestTimeoutUs);
    merge_ingest(m, staging, dst, b, sizeof(b), 0xB2, false, 1'000'001, kTestTimeoutUs);
    for (size_t i = 0; i < kUniverseSize; ++i)
        EXPECT_EQ(dst[i], a[i] > b[i] ? a[i] : b[i]);
}

// ── Show control ─────────────────────────────────────────────────────────────

static void test_show_master_scaling() {
    uint8_t b[4] = { 255, 128, 1, 0 };
    apply_master(b, 4, kMasterFull);  // unchanged
    EXPECT_EQ(b[0], 255);
    EXPECT_EQ(b[1], 128);
    apply_master(b, 4, 32768);  // ~half, rounded
    EXPECT_EQ(b[0], 128);
    EXPECT_EQ(b[1], 64);
    EXPECT_EQ(b[3], 0);
    apply_master(b, 4, 0);
    EXPECT_EQ(b[0] | b[1] | b[2] | b[3], 0);
}

static void test_show_crossfade_weight_and_blend() {
    EXPECT_EQ(fade_weight(0, 1000), 0);
    EXPECT_EQ(fade_weight(1000, 1000), 256);
    EXPECT_EQ(fade_weight(5, 0), 256);  // no fade = the new source at once
    EXPECT_EQ(fade_weight(500, 1000), 128);
    EXPECT_TRUE(fade_weight(100, 1000) < 26);  // eased: slow start
    uint32_t prev = 0;
    for (uint32_t t = 0; t <= 1000; t += 50) {  // monotonic
        EXPECT_TRUE(fade_weight(t, 1000) >= prev);
        prev = fade_weight(t, 1000);
    }
    uint8_t to[2] = { 200, 0 }, from[2] = { 0, 200 };
    blend_into(to, from, 2, 128);
    EXPECT_EQ(to[0], 100);
    EXPECT_EQ(to[1], 100);
    uint8_t keep[1] = { 42 }, other[1] = { 0 };
    blend_into(keep, other, 1, 256);
    EXPECT_EQ(keep[0], 42);
}

static void test_show_strobe() {
    EXPECT_EQ(strobe_hz10_from_dmx(0), 0);
    EXPECT_EQ(strobe_hz10_from_dmx(10), 10);    // 1 Hz, past the 0-9 dead band
    EXPECT_EQ(strobe_hz10_from_dmx(255), 250);  // 25 Hz
    EXPECT_TRUE(strobe_lit(12345, 0));          // off = steady
    // 10 Hz: 100 ms period, 30 ms flash.
    EXPECT_TRUE(strobe_lit(1000, 100));
    EXPECT_TRUE(strobe_lit(1029, 100));
    EXPECT_TRUE(!(strobe_lit(1030, 100)));
    EXPECT_TRUE(!(strobe_lit(1099, 100)));
    EXPECT_TRUE(strobe_lit(1100, 100));
    // 25 Hz: 40 ms period, flash capped at half of it.
    EXPECT_TRUE(strobe_lit(19, 250));
    EXPECT_TRUE(!(strobe_lit(20, 250)));
}

static void test_show_bands_and_effects() {
    EXPECT_EQ(dmx_band(0), 0);
    EXPECT_EQ(dmx_band(7), 0);
    EXPECT_EQ(dmx_band(8), 1);
    EXPECT_EQ(dmx_band(15), 1);
    EXPECT_EQ(dmx_band(255), 31);
    EXPECT_EQ(effect_from_dmx(0), -1);
    EXPECT_EQ(effect_from_dmx(1), 0);
    EXPECT_EQ(effect_from_dmx(255), config::kSceneFxCount - 1);
    // Every effect is reachable, in order.
    int prev = 0, seen = 1;
    for (int v = 2; v <= 255; ++v) {
        const int e = effect_from_dmx(static_cast<uint8_t>(v));
        EXPECT_TRUE(e == prev || e == prev + 1);
        if (e != prev) ++seen;
        prev = e;
    }
    EXPECT_EQ(seen, config::kSceneFxCount);
}

static void test_control_presets_and_footprint() {
    config::ControlConfig c = config::default_control();
    EXPECT_EQ(c.enabled, 0);
    EXPECT_EQ(c.count, 5);  // master(16) blackout strobe scene fade
    EXPECT_EQ(config::control_footprint(c), 6);
    config::control_apply_preset(c, config::ControlPreset::Full);
    EXPECT_EQ(c.count, 15);
    EXPECT_EQ(config::control_footprint(c), 16);
    EXPECT_TRUE(c.slots[c.count - 1].fn == static_cast<uint8_t>(config::CtlFn::Fseq));
}

static void test_control_sanitize() {
    config::ControlConfig c = config::default_control();
    c.count                 = 40;
    c.address               = 0;
    c.universe              = 0x9000;
    c.slots[1].fn           = 99;                    // unknown
    c.slots[2].flags        = config::kCtlFlagFine;  // fine on a Blackout
    c.slots[3].mask         = 0;
    config::sanitize_control(c);
    EXPECT_EQ(c.count, config::kMaxControlSlots);
    EXPECT_EQ(c.address, 1);
    EXPECT_EQ(c.universe, config::kDefaultControlUniverse);
    EXPECT_TRUE(c.slots[1].fn == static_cast<uint8_t>(config::CtlFn::None));
    EXPECT_EQ(c.slots[2].flags, 0);
    EXPECT_EQ(c.slots[3].mask, 0xFF);
    // A mode that would run past slot 512 is trimmed to what fits.
    config::ControlConfig d = config::default_control();  // 6 channels
    d.address               = 509;
    config::sanitize_control(d);
    EXPECT_EQ(config::control_footprint(d), 4);  // 509..512
    EXPECT_EQ(d.count, 3);
}

// Slots aimed at a fixture group: their values land on the group, not on
// any output; Direction / FixMode bands; group 0 survives sanitize (mask 0).
static void test_control_group_slots() {
    config::ControlConfig c{};
    c.enabled  = 1;
    c.address  = 1;
    c.count    = 6;
    c.slots[0] = config::control_slot(config::CtlFn::Master, 1, 0, config::kCtlFlagGroup);
    c.slots[1] = config::control_slot(config::CtlFn::Scene, 0, 0, config::kCtlFlagGroup);
    c.slots[2] = config::control_slot(config::CtlFn::Direction, 1, 0, config::kCtlFlagGroup);
    c.slots[3] = config::control_slot(config::CtlFn::FixMode, 1, 0, config::kCtlFlagGroup);
    c.slots[4] = config::control_slot(config::CtlFn::Red, 1, 2, config::kCtlFlagGroup);
    c.slots[5] = config::control_slot(config::CtlFn::Blackout, 0, 0, config::kCtlFlagGroup);
    config::sanitize_control(c);
    EXPECT_EQ(config::control_slot_group(c.slots[1]), 0);  // group 0 kept
    uint8_t u[16]{};
    u[0] = 0x80;  // group 1 master half
    u[1] = 24;    // group 0: scene band 3
    u[2] = 200;   // group 1: from the far end
    u[3] = 150;   // group 1: mirror
    u[4] = 90;    // group 1: colour 3 red
    u[5] = 255;   // group 0 blackout
    ControlEval ev;
    evaluate_control(c, u, sizeof(u), ev);
    EXPECT_EQ(ev.gmaster[1], 0x8080);
    EXPECT_EQ(ev.master[0], kMasterFull);  // no output dimmed
    EXPECT_EQ(ev.n_scene, 1);
    EXPECT_EQ(ev.scene_group[0], 0);
    EXPECT_EQ(ev.scene_band[0], 3);
    EXPECT_EQ(ev.govr[1].reverse, 1);
    EXPECT_EQ(ev.govr[1].fix_mode, config::kFixtureModeMirror);
    EXPECT_EQ(ev.govr[1].color[2][0], 90);
    EXPECT_EQ(ev.gblackout, 1u);
    EXPECT_EQ(fix_mode_from_dmx(0), -1);
    EXPECT_EQ(fix_mode_from_dmx(10), config::kFixtureModeEach);
    EXPECT_EQ(fix_mode_from_dmx(100), config::kFixtureModeChain);
    EXPECT_EQ(fix_mode_from_dmx(128), config::kFixtureModeMirror);
    EXPECT_EQ(fix_mode_from_dmx(255), config::kFixtureModeMirror);
    // Applied to a part: mode and direction land in its mode byte.
    const uint8_t pm = apply_mode_override(config::kFixtureModeEach, ev.govr[1]);
    EXPECT_EQ(config::scene_mode_of(pm), config::kFixtureModeMirror);
    EXPECT_TRUE(config::scene_reverse_of(pm));
    // Speed / Param / Effect on a group; Direction / FixMode on outputs.
    config::ControlConfig d{};
    d.enabled          = 1;
    d.address          = 1;
    d.count            = 5;
    d.slots[0]         = config::control_slot(config::CtlFn::Speed, 2, 0, config::kCtlFlagGroup);
    d.slots[1]         = config::control_slot(config::CtlFn::Param, 2, 0, config::kCtlFlagGroup);
    d.slots[2]         = config::control_slot(config::CtlFn::Effect, 2, 0, config::kCtlFlagGroup);
    d.slots[3]         = config::control_slot(config::CtlFn::Direction, 0x01);
    d.slots[4]         = config::control_slot(config::CtlFn::FixMode, 0x01);
    const uint8_t w[5] = { 40, 50, 255, 10, 70 };
    evaluate_control(d, w, sizeof(w), ev);
    EXPECT_EQ(ev.govr[2].speed, 40);
    EXPECT_EQ(ev.govr[2].param, 50);
    EXPECT_TRUE(ev.govr[2].generator >= 0);
    EXPECT_EQ(ev.ovr[0].reverse, 0);  // 10: forward
    EXPECT_EQ(ev.ovr[0].fix_mode, config::kFixtureModeChain);
    EXPECT_EQ(ev.ovr[1].reverse, -1);  // output 2 not in the mask
    EffectOverride only_dir;
    only_dir.reverse  = 0;  // the mode stays the part's own
    const uint8_t pm2 = apply_mode_override(
        config::pack_scene_mode(config::kFixtureModeMirror, true, -1), only_dir);
    EXPECT_EQ(config::scene_mode_of(pm2), config::kFixtureModeMirror);
    EXPECT_TRUE(!config::scene_reverse_of(pm2));
    EXPECT_EQ(apply_mode_override(pm2, EffectOverride{}), pm2);  // nothing asked: untouched
    // Palettes, on outputs and on a group, in bands of 8 (band 0: none picked).
    config::ControlConfig pal{};
    pal.enabled        = 1;
    pal.address        = 1;
    pal.count          = 3;
    pal.slots[0]       = config::control_slot(config::CtlFn::Palette, 0x03);
    pal.slots[1]       = config::control_slot(config::CtlFn::Palette, 2, 0, config::kCtlFlagGroup);
    pal.slots[2]       = config::control_slot(config::CtlFn::Palette, 0x80);
    const uint8_t y[3] = { 8, 250, 7 };
    evaluate_control(pal, y, sizeof(y), ev);
    EXPECT_EQ(ev.ovr[1].palette, 0);
    EXPECT_EQ(ev.ovr[2].palette, -1);
    EXPECT_EQ(ev.ovr[7].palette, -1);
    EXPECT_EQ(ev.govr[2].palette, 30);
    // The effect bank, the phaser and the MAtricks on a group.
    config::ControlConfig e{};
    e.enabled                   = 1;
    e.address                   = 1;
    e.count                     = 8;
    const config::CtlFn kFns[8] = { config::CtlFn::Bank,    config::CtlFn::PhWave,
                                    config::CtlFn::PhRate,  config::CtlFn::PhSpread,
                                    config::CtlFn::PhWidth, config::CtlFn::Block,
                                    config::CtlFn::Groups,  config::CtlFn::Wings };
    for (size_t i = 0; i < 8; ++i)
        e.slots[i] = config::control_slot(kFns[i], 3, 0, config::kCtlFlagGroup);
    config::sanitize_control(e);
    EXPECT_EQ(config::control_slot_group(e.slots[0]), 3);
    const uint8_t x[8] = { 16, 16, 30, 40, 50, 2, 3, 4 };
    evaluate_control(e, x, sizeof(x), ev);
    EXPECT_EQ(ev.govr[3].bank, 1);  // band 2 = the second effect
    EXPECT_EQ(ev.govr[3].ph_wave, phaser_wave_from_dmx(16));
    EXPECT_EQ(ev.govr[3].ph_rate, 30);
    EXPECT_EQ(ev.govr[3].ph_spread, 40);
    EXPECT_EQ(ev.govr[3].ph_width, 50);
    EXPECT_EQ(ev.govr[3].block, 2);
    EXPECT_EQ(ev.govr[3].groups, 3);
    EXPECT_EQ(ev.govr[3].wings, 4);
    EXPECT_EQ(ev.ovr[3].bank, -1);  // no output touched
    // A group target on a function that has none is dropped.
    c.slots[0] = config::control_slot(config::CtlFn::Strobe, 3, 0, config::kCtlFlagGroup);
    config::sanitize_control(c);
    EXPECT_EQ(config::control_slot_group(c.slots[0]), -1);
}

// Over the stage: the shape in bands, the phaser alone in the upper half, the way
// it goes and its point; each on outputs as on a group, 0 leaving it alone.
static void test_control_across_the_stage() {
    using config::CtlFn;
    config::ControlConfig c{};
    c.enabled = 1;
    c.address = 1;
    for (CtlFn fn : { CtlFn::Across, CtlFn::Turn, CtlFn::CentreX, CtlFn::CentreY })
        c.slots[c.count++] = config::control_slot(fn, 0x01);
    for (CtlFn fn : { CtlFn::Across, CtlFn::Turn, CtlFn::CentreX, CtlFn::CentreY })
        c.slots[c.count++] = config::control_slot(fn, 5, 0, config::kCtlFlagGroup);
    config::sanitize_control(c);
    EXPECT_EQ(c.count, 8);
    ControlEval ev;
    uint8_t u[8]{};
    evaluate_control(c, u, sizeof(u), ev);
    EXPECT_TRUE(same_override(ev.ovr[0], EffectOverride{}));
    EXPECT_TRUE(same_override(ev.govr[5], EffectOverride{}));
    const struct {
        int from, to, shape, phaser_only;
    } kBands[] = {
        { 1, 31, config::kAcrossOff, -1 },     { 32, 63, config::kAcrossSweep, 0 },
        { 64, 95, config::kAcrossCircles, 0 }, { 96, 127, config::kAcrossRadar, 0 },
        { 128, 159, config::kAcrossSweep, 1 }, { 160, 191, config::kAcrossCircles, 1 },
        { 192, 255, config::kAcrossRadar, 1 },
    };
    for (const auto& b : kBands)
        for (int v = b.from; v <= b.to; ++v) {
            u[0] = u[4] = static_cast<uint8_t>(v);
            evaluate_control(c, u, sizeof(u), ev);
            for (const EffectOverride* o : { &ev.ovr[0], &ev.govr[5] }) {
                EXPECT_EQ(o->across, b.shape);
                EXPECT_EQ(o->phaser_only, b.phaser_only);
            }
        }
    const int kTurns[][2] = { { 1, 0 },     { 33, 45 },   { 65, 90 },
                              { 129, 180 }, { 193, 270 }, { 255, 357 } };
    for (const auto& t : kTurns) {
        u[1] = u[5] = static_cast<uint8_t>(t[0]);
        evaluate_control(c, u, sizeof(u), ev);
        EXPECT_EQ(ev.ovr[0].turn, t[1]);
        EXPECT_EQ(ev.govr[5].turn, t[1]);
    }
    u[2] = 1;
    u[7] = 255;
    evaluate_control(c, u, sizeof(u), ev);
    EXPECT_EQ(ev.ovr[0].cx, 1);
    EXPECT_EQ(ev.ovr[0].cy, -1);
    EXPECT_EQ(ev.govr[5].cy, 255);
    EXPECT_EQ(ev.ovr[1].across, -1);  // not in the slots' mask

    // On a part: what is asked, over what it does. Its fixture mode asked for
    // brings it back on its fixtures, unless its phaser crosses alone.
    const config::Across own = config::make_across(config::kAcrossCircles, 30, 10, 20);
    EffectOverride o;
    const auto is = [](const config::Across& a, const config::Across& b) {
        return std::memcmp(&a, &b, sizeof(a)) == 0;
    };
    EXPECT_TRUE(is(apply_across_override(own, o), own));
    o.turn = 200;
    o.cy   = 0;
    EXPECT_TRUE(
        is(apply_across_override(own, o), config::make_across(config::kAcrossCircles, 200, 10, 0)));
    o.fix_mode = config::kFixtureModeChain;
    EXPECT_TRUE(is(apply_across_override(own, o), config::Across{}));
    const auto levels = config::make_across(config::kAcrossSweep, 0, 128, 128, true);
    o                 = EffectOverride{};
    o.fix_mode        = config::kFixtureModeChain;
    EXPECT_TRUE(is(apply_across_override(levels, o), levels));
    o.phaser_only = 0;
    EXPECT_TRUE(is(apply_across_override(levels, o), config::Across{}));
    o.across = config::kAcrossRadar;  // both asked: the shape is the one that shows
    EXPECT_TRUE(is(apply_across_override(levels, o), config::make_across(config::kAcrossRadar)));
}

// Colours over colours: a list picked whole replaces what is under it, the
// desk's single ones each stand for one of the list and may make it longer.
static void test_colours_over_colours() {
    const auto colour = [](EffectOverride& o, size_t k, int16_t v) {
        o.color[k][0] = o.color[k][1] = o.color[k][2] = v;
    };
    EffectOverride hand, desk;
    hand.num_colors = 1;
    colour(hand, 0, 10);
    colour(desk, 1, 50);  // color 2
    EffectOverride r = layered(desk, hand);
    EXPECT_EQ(r.num_colors, 2);
    EXPECT_EQ(r.color[0][0], 10);
    EXPECT_EQ(r.color[1][0], 50);
    colour(desk, 0, 40);
    r = layered(desk, hand);
    EXPECT_EQ(r.num_colors, 2);
    EXPECT_EQ(r.color[0][0], 40);

    EffectOverride under;
    under.palette   = 3;
    under.speed     = 77;
    hand.num_colors = 1;
    r               = layered(hand, under);
    EXPECT_EQ(r.palette, -1);
    EXPECT_EQ(r.num_colors, 1);
    EXPECT_EQ(r.color[0][0], 10);
    EXPECT_EQ(r.speed, 77);
}

static void test_control_evaluate() {
    config::ControlConfig c{};
    c.enabled  = 1;
    c.address  = 10;
    c.slots[0] = config::control_slot(config::CtlFn::Master, 0xFF, 0, config::kCtlFlagFine);
    c.slots[1] = config::control_slot(config::CtlFn::Master, 0x0F);  // group dimmer, multiplies
    c.slots[2] = config::control_slot(config::CtlFn::Blackout, 0xF0);
    c.slots[3] = config::control_slot(config::CtlFn::Strobe);
    c.slots[4] = config::control_slot(config::CtlFn::Scene, 0x03);
    c.slots[5] = config::control_slot(config::CtlFn::Red, 0xFF, 1);
    c.slots[6] = config::control_slot(config::CtlFn::Blue, 0xFF, 1);
    c.slots[7] = config::control_slot(config::CtlFn::Fade);
    c.slots[8] = config::control_slot(config::CtlFn::Speed);
    c.count    = 9;
    uint8_t u[512]{};
    u[9]  = 0x80;  // master coarse
    u[10] = 0x00;  // master fine → 0x8000
    u[11] = 255;   // group master full
    u[12] = 200;   // blackout outputs 5-8
    u[13] = 10;    // strobe 1 Hz (0-9: none)
    u[14] = 17;    // scene band 2
    u[15] = 255;   // colour 2 red
    u[16] = 0;     // colour 2 blue
    u[17] = 30;    // 3 s fade
    u[18] = 0;     // speed: the scene's own
    ControlEval ev;
    evaluate_control(c, u, sizeof(u), ev);
    EXPECT_EQ(ev.master[0], 0x8000);
    EXPECT_EQ(ev.master[7], 0x8000);
    EXPECT_EQ(ev.blackout, 0xF0);
    EXPECT_EQ(ev.strobe_hz10[3], 10);
    EXPECT_EQ(ev.n_scene, 1);
    EXPECT_EQ(ev.scene_band[0], 2);
    EXPECT_EQ(ev.scene_mask[0], 0x03);
    EXPECT_EQ(ev.fade_ms, 3000);
    EXPECT_EQ(ev.ovr[0].speed, -1);
    EXPECT_EQ(ev.ovr[0].color[1][0], 255);
    EXPECT_EQ(ev.ovr[0].color[1][1], 0);   // unpatched component reads 0
    EXPECT_EQ(ev.ovr[0].color[0][0], -1);  // colour 1 untouched
    EXPECT_EQ(ev.fseq_band, -1);           // no FSEQ slot
    // Group master: outputs 1-4 at half × half.
    u[11] = 128;
    evaluate_control(c, u, sizeof(u), ev);
    EXPECT_TRUE(ev.master[0] > 0x3F00 && ev.master[0] < 0x4100);
    EXPECT_EQ(ev.master[4], 0x8000);
    // Colour at 0,0,0 = the scene's own; a short packet reads as zeros.
    u[15] = 0;
    evaluate_control(c, u, 12, ev);
    EXPECT_EQ(ev.ovr[0].color[1][0], -1);
    EXPECT_EQ(ev.blackout, 0);
    EXPECT_EQ(ev.fade_ms, 0);
}

// The desk's channels on the effect an output plays: bank, phaser, MAtricks.
static void test_control_effect_functions() {
    using config::CtlFn;
    EXPECT_EQ(phaser_wave_from_dmx(0), -1);  // band 0: the effect's own
    EXPECT_EQ(phaser_wave_from_dmx(7), -1);
    EXPECT_EQ(phaser_wave_from_dmx(8), config::kPhaserNone);  // band 1: no phaser
    EXPECT_EQ(phaser_wave_from_dmx(16), config::kPhaserSin);
    EXPECT_EQ(phaser_wave_from_dmx(8 * config::kPhaserWaveCount + 7), config::kPhaserBump);
    EXPECT_EQ(phaser_wave_from_dmx(8 * config::kPhaserWaveCount + 8), -1);  // past the last wave
    EXPECT_EQ(phaser_wave_from_dmx(255), -1);

    config::ControlConfig c{};
    c.enabled         = 1;
    c.address         = 1;
    const CtlFn fns[] = { CtlFn::Bank,    CtlFn::PhWave, CtlFn::PhRate, CtlFn::PhSpread,
                          CtlFn::PhWidth, CtlFn::Block,  CtlFn::Groups, CtlFn::Wings };
    for (CtlFn fn : fns)
        c.slots[c.count++] = config::control_slot(fn, 0x0F);
    uint8_t u[8] = { 24, 16, 40, 16, 128, 3, 4, 2 };  // effect 3, sine
    ControlEval ev;
    evaluate_control(c, u, sizeof(u), ev);
    const EffectOverride& o = ev.ovr[0];
    EXPECT_EQ(o.bank, 2);
    EXPECT_EQ(o.ph_wave, config::kPhaserSin);
    EXPECT_EQ(o.ph_rate, 40);
    EXPECT_EQ(o.ph_spread, 16);
    EXPECT_EQ(o.ph_width, 128);
    EXPECT_EQ(o.block, 3);
    EXPECT_EQ(o.groups, 4);
    EXPECT_EQ(o.wings, 2);
    EXPECT_EQ(ev.ovr[4].bank, -1);  // outside the slots' group
    EXPECT_EQ(ev.ovr[4].wings, -1);

    // Everything at 0: the effect's own, nothing overridden.
    std::memset(u, 0, sizeof(u));
    evaluate_control(c, u, sizeof(u), ev);
    EXPECT_EQ(o.bank, -1);
    EXPECT_EQ(o.ph_wave, -1);
    EXPECT_EQ(o.ph_rate + o.ph_spread + o.ph_width + o.block + o.groups + o.wings, -6);
    // A PWM's attack and decay, on outputs and on a group.
    config::ControlConfig env{};
    env.enabled        = 1;
    env.address        = 1;
    env.count          = 4;
    env.slots[0]       = config::control_slot(CtlFn::PhAttack, 0x01);
    env.slots[1]       = config::control_slot(CtlFn::PhDecay, 0x01);
    env.slots[2]       = config::control_slot(CtlFn::PhAttack, 2, 0, config::kCtlFlagGroup);
    env.slots[3]       = config::control_slot(CtlFn::PhDecay, 2, 0, config::kCtlFlagGroup);
    const uint8_t x[4] = { 80, 1, 0, 200 };
    ControlEval ee;
    evaluate_control(env, x, sizeof(x), ee);
    EXPECT_EQ(ee.ovr[0].ph_attack, 80);
    EXPECT_EQ(ee.ovr[0].ph_decay, 0);  // 1: none
    EXPECT_EQ(ee.ovr[1].ph_attack, -1);
    EXPECT_EQ(ee.govr[2].ph_attack, -1);  // 0: the effect's own
    EXPECT_EQ(ee.govr[2].ph_decay, 200);
    config::Effect soft{};
    soft.ph_attack = 9;
    apply_effect_override(soft, ee.ovr[0]);
    EXPECT_EQ(soft.ph_attack, 80);
    const uint8_t y[4] = { 0, 0, 90, 0 };  // the other way round
    evaluate_control(env, y, sizeof(y), ee);
    EXPECT_EQ(ee.ovr[0].ph_attack + ee.ovr[0].ph_decay, -2);
    EXPECT_EQ(ee.govr[2].ph_attack, 90);
    EXPECT_EQ(ee.govr[2].ph_decay, -1);
    u[5] = 1;  // 1 switches a count off, which is not "the effect's own"
    evaluate_control(c, u, sizeof(u), ev);
    EXPECT_EQ(o.block, 1);

    // Applied to an effect: only what the desk asked for moves.
    config::Effect e{};
    e.ph_wave = config::kPhaserCos;
    e.ph_rate = 9;
    e.block   = 7;
    e.wings   = 4;
    EffectOverride ask;
    ask.bank      = 5;  // not this function's business: the caller swaps the effect
    ask.ph_wave   = config::kPhaserNone;
    ask.ph_spread = 32;
    ask.ph_width  = 200;
    ask.block     = 1;
    ask.groups    = 6;
    apply_effect_override(e, ask);
    EXPECT_EQ(e.ph_wave, config::kPhaserNone);
    EXPECT_EQ(e.ph_rate, 9);
    EXPECT_EQ(e.ph_spread, 32);
    EXPECT_EQ(e.ph_width, 200);
    EXPECT_EQ(e.block, 1);
    EXPECT_EQ(e.groups, 6);
    EXPECT_EQ(e.wings, 4);
    ask         = EffectOverride{};
    ask.ph_rate = 77;
    ask.wings   = 2;
    apply_effect_override(e, ask);
    EXPECT_EQ(e.ph_rate, 77);
    EXPECT_EQ(e.wings, 2);
}

static void test_effect_override_applies() {
    config::Effect e{};
    e.generator  = config::kSceneFxSolid;
    e.speed      = 10;
    e.num_colors = 1;
    EffectOverride o;
    o.speed       = 200;
    o.generator   = config::kSceneFxChase;
    o.color[2][0] = 9;
    o.color[2][1] = 8;
    o.color[2][2] = 7;
    apply_effect_override(e, o);
    EXPECT_EQ(e.speed, 37);  // a tempo: 200 is x3.7 (10^((200-128)/127)) over the stored 10
    EXPECT_EQ(e.generator, config::kSceneFxChase);
    EXPECT_EQ(config::effect_num_colors(e), 3);  // colour 3 exists now
    EXPECT_EQ(e.colors[2][0], 9);
    EXPECT_EQ(e.colors[2][2], 7);
    EffectOverride none;
    config::Effect before = e;
    apply_effect_override(e, none);
    EXPECT_EQ(std::memcmp(&before, &e, sizeof(e)), 0);

    // The Speed channel is a tempo over the whole look: the generator's
    // motion and the dimmer phaser's rate together, 128 = as stored, log
    // scale to /10 at 1 and x10 at 255. What does not move stays still, a
    // Solid's steady colour 2 (255) is not a strobe to speed up, and an
    // absolute phaser rate beside it wins.
    auto scaled = [](uint8_t speed, uint8_t rate, uint8_t tempo,
                     uint8_t gen = config::kSceneFxChase) {
        config::Effect x{};
        x.generator = gen;
        x.speed     = speed;
        x.ph_rate   = rate;
        EffectOverride t;
        t.speed = tempo;
        apply_effect_override(x, t);
        return x;
    };
    EXPECT_EQ(scaled(100, 40, 128).speed, 100);
    EXPECT_EQ(scaled(100, 40, 128).ph_rate, 40);
    EXPECT_EQ(scaled(100, 40, 255).speed, 255);  // x10, clamped
    EXPECT_EQ(scaled(20, 40, 255).speed, 200);
    EXPECT_EQ(scaled(20, 40, 255).ph_rate, 255);
    EXPECT_EQ(scaled(100, 40, 1).speed, 10);  // /10
    EXPECT_EQ(scaled(100, 40, 1).ph_rate, 4);
    EXPECT_EQ(scaled(3, 0, 1).speed, 1);                             // never down to a halt
    EXPECT_EQ(scaled(0, 0, 255).speed, 0);                           // still stays still
    EXPECT_EQ(scaled(255, 0, 1, config::kSceneFxSolid).speed, 255);  // steady colour 2 stays
    EXPECT_EQ(scaled(60, 0, 1, config::kSceneFxSolid).speed, 6);     // a strobe slows down
    EffectOverride both;
    both.speed   = 255;
    both.ph_rate = 33;
    config::Effect y{};
    y.speed   = 20;
    y.ph_rate = 40;
    apply_effect_override(y, both);
    EXPECT_EQ(y.speed, 200);
    EXPECT_EQ(y.ph_rate, 33);
}

// Largest per-byte change between two frames.
static int max_step(const uint8_t* a, const uint8_t* b, size_t n) {
    int m = 0;
    for (size_t i = 0; i < n; ++i) {
        const int d = a[i] > b[i] ? a[i] - b[i] : b[i] - a[i];
        if (d > m) m = d;
    }
    return m;
}

// The scene clock is 64-bit: crossing 2^32 ms (49.7 days) is just the next
// millisecond for every effect but fire (documented reseed) — no jump.
static void test_scene_clock_has_no_wrap_jump() {
    using namespace pixfrog::config;
    const uint8_t fxs[]   = { kSceneFxSolid,    kSceneFxChase,  kSceneFxRainbow, kSceneFxBlobs,
                              kSceneFxGradient, kSceneFxFade,   kSceneFxTwinkle, kSceneFxScanner,
                              kSceneFxWave,     kSceneFxStripes };
    constexpr uint16_t kN = 60;
    const uint64_t wrap   = 1ull << 32;
    for (uint8_t fx : fxs) {
        SceneV3 s = with_color(mk_scene(fx, 255, 0, 0, 200, 0), 0, 0, 255);
        uint8_t a[kN * 3], b[kN * 3], c[kN * 3], d[kN * 3];
        // Steady state: one ms apart, far from any wrap.
        fill_scene_pattern(a, sizeof(a), kN, 3, s, 1'000'000);
        fill_scene_pattern(b, sizeof(b), kN, 3, s, 1'000'001);
        // Across 2^32 ms.
        fill_scene_pattern(c, sizeof(c), kN, 3, s, wrap - 1);
        fill_scene_pattern(d, sizeof(d), kN, 3, s, wrap);
        const int steady = max_step(a, b, sizeof(a));
        const int across = max_step(c, d, sizeof(c));
        if (across > steady + 16)
            std::printf("effect %u jumps at 2^32 ms: %d vs %d\n", fx, across, steady);
        EXPECT_TRUE(across <= steady + 16);
    }
}

static void test_white_from_rgb() {
    using namespace pixfrog::config;
    uint8_t px[8] = { 200, 120, 80, 0, 10, 0, 50, 30 };  // two RGBW pixels
    white_from_rgb(px, 2, 4, kWhiteSubstitute);
    const uint8_t sub[8] = { 120, 40, 0, 80, 10, 0, 50, 30 };  // no shared white: as it was
    EXPECT_TRUE(std::memcmp(px, sub, 8) == 0);
    uint8_t add[4] = { 200, 120, 80, 200 };  // a W already lit keeps its own on top
    white_from_rgb(add, 1, 4, kWhiteAdd);
    EXPECT_EQ(add[0], 200);
    EXPECT_EQ(add[3], 255);  // clipped
    uint8_t off[4] = { 200, 120, 80, 0 };
    white_from_rgb(off, 1, 4, kWhiteOff);
    EXPECT_EQ(off[3], 0);
    uint8_t rgb[3] = { 200, 120, 80 };  // not an RGBW buffer: untouched
    white_from_rgb(rgb, 1, 3, kWhiteSubstitute);
    EXPECT_EQ(rgb[0], 200);
}

// ── Stage plan geometry ─────────────────────────────────────────────────────

static config::StageItem stage_item(uint8_t output, uint8_t fixture, uint8_t shape, uint8_t arg,
                                    std::initializer_list<float> xy) {
    config::StageItem it{ output, fixture, shape, arg, 0, {} };
    size_t k = 0;
    for (float v : xy) {
        it.points[k / 2][k % 2] = static_cast<int16_t>(v * 4);
        ++k;
    }
    it.count = static_cast<uint8_t>(k / 2);
    return it;
}

static void expect_at(pixfrog::dmx::stage::Point p, float x, float y) {
    EXPECT_EQ(std::lround(p.x * 100), std::lround(x * 100));
    EXPECT_EQ(std::lround(p.y * 100), std::lround(y * 100));
}

static void test_stage_shapes() {
    using pixfrog::dmx::stage::Shape;
    // Two bars of 10 end to end: the pitch is the same across the joint.
    const auto a = stage_item(0, 0, config::kStagePath, 0, { 0, 0, 10, 0 });
    const auto b = stage_item(0, 1, config::kStagePath, 0, { 10, 0, 20, 0 });
    expect_at(Shape(a, 10).led(0), 0.5f, 0);
    expect_at(Shape(a, 10).led(9), 9.5f, 0);
    expect_at(Shape(b, 10).led(0), 10.5f, 0);
    // A bend: half the LEDs along each side.
    const auto l = stage_item(0, 0, config::kStagePath, 0, { 0, 0, 10, 0, 10, 10 });
    expect_at(Shape(l, 20).led(9), 9.5f, 0);
    expect_at(Shape(l, 20).led(10), 10, 0.5f);
    // Closed: the last side goes back to the first point.
    const auto sq = stage_item(0, 0, config::kStagePath, 1, { 0, 0, 10, 0, 10, 10, 0, 10 });
    expect_at(Shape(sq, 40).led(39), 0, 0.5f);
    // Every point on the same spot: so are the LEDs.
    expect_at(Shape(stage_item(0, 0, config::kStagePath, 0, { 3, 3, 3, 3 }), 5).led(4), 3, 3);
    // A ring turns clockwise (y points down), or not.
    const auto cw  = stage_item(0, 0, config::kStageRing, 0, { 0, 0, 10, 0 });
    const auto ccw = stage_item(0, 0, config::kStageRing, 1, { 0, 0, 10, 0 });
    expect_at(Shape(cw, 4).led(0), 10, 0);
    expect_at(Shape(cw, 4).led(1), 0, 10);
    expect_at(Shape(ccw, 4).led(1), 0, -10);
    // A grid of 2 rows, back and forth, then all the same way; 5 LEDs a row.
    const auto snake = stage_item(0, 0, config::kStageGrid, 2, { 0, 0, 5, 0, 0, 2 });
    const auto rows  = stage_item(0, 0, config::kStageGrid, 2 | config::kStageSameWay,
                                  { 0, 0, 5, 0, 0, 2 });
    expect_at(Shape(snake, 10).led(4), 4.5f, 0.5f);
    expect_at(Shape(snake, 10).led(5), 4.5f, 1.5f);
    expect_at(Shape(rows, 10).led(5), 0.5f, 1.5f);
    // More rows than LEDs: one a row.
    expect_at(Shape(stage_item(0, 0, config::kStageGrid, 127, { 0, 0, 1, 0, 0, 127 }), 3).led(2),
              0.5f, 2.5f);
}

static void test_stage_lay_out() {
    namespace stage = pixfrog::dmx::stage;
    static config::ChannelConfig ch[config::kNumChannels];
    for (config::ChannelConfig& c : ch) {
        c          = config::ChannelConfig{};
        c.protocol = led::Protocol::Off;
        config::set_one_fixture(c, 100);
    }
    // Output 1: a dead LED, two bars of 10 with a dead LED between.
    ch[0].protocol    = led::Protocol::WS2815;
    ch[0].gaps[0]     = { 0, 1 };
    ch[0].gaps[1]     = { 11, 1 };
    ch[0].fixtures[0] = config::make_fixture(1, 10);
    ch[0].fixtures[1] = config::make_fixture(12, 10);
    config::count_pixels(ch[0]);
    // Output 3: one fixture of 30 LEDs, one of them dead.
    ch[2].protocol = led::Protocol::WS2815;
    ch[2].gaps[0]  = { 5, 1 };
    config::set_one_fixture(ch[2], 30);

    std::vector<int> seen;
    stage::each_led(ch[0], [&](uint8_t f, uint16_t i, uint32_t p) {
        seen.push_back(static_cast<int>(f) * 10000 + i * 100 + static_cast<int>(p));
    });
    EXPECT_EQ(seen.size(), 20);  // the dead LEDs hang nowhere
    EXPECT_EQ(seen[0], 1);
    EXPECT_EQ(seen[10], 10000 + 12);
    EXPECT_EQ(seen[19], 10000 + 9 * 100 + 21);

    static stage::Unit u[stage::kMaxUnits];
    static config::StageConfig plan;
    plan             = config::StageConfig{};
    const auto chans = [&](size_t o) -> const config::ChannelConfig& { return ch[o]; };
    size_t n         = stage::lay_out(chans, plan, u, stage::kMaxUnits);
    EXPECT_EQ(n, 3);
    EXPECT_EQ(u[1].leds, 10);
    EXPECT_EQ(u[2].at.output, 2);
    EXPECT_EQ(u[2].leds, 30);  // whole, its dead LED included
    // Nothing placed: a row an output, its fixtures side by side.
    expect_at(stage::point_of(u[0].at, 1), 10, 0);
    expect_at(stage::point_of(u[1].at, 0), 12, 0);
    expect_at(stage::point_of(u[2].at, 0), 0, 6);
    EXPECT_TRUE(!u[0].placed);

    // Placed ones stay where they are, the others go below them.
    EXPECT_TRUE(
        config::stage_add(plan, stage_item(0, 1, config::kStageRing, 0, { 50, 50, 50, 40 })));
    EXPECT_TRUE(
        config::stage_add(plan, stage_item(4, 0, config::kStagePath, 0, { 0, 900, 9, 900 })));
    n = stage::lay_out(chans, plan, u, stage::kMaxUnits);
    EXPECT_EQ(n, 3);  // output 5 has nothing: its place is ignored
    EXPECT_TRUE(u[1].placed);
    EXPECT_EQ(u[1].at.shape, config::kStageRing);
    expect_at(stage::point_of(u[0].at, 0), 40, 66);
    expect_at(stage::point_of(u[2].at, 0), 40, 72);

    EXPECT_EQ(stage::lay_out(chans, config::StageConfig{}, u, 2), 2);  // never past the room
}

int main() {
    test_white_from_rgb();
    test_scene_clock_has_no_wrap_jump();
    test_total_bytes_rgb();
    test_total_bytes_rgbw();
    test_universes_used();
    test_universes_off();
    test_auto_patch_cascade();
    test_dmx_port();
    test_t_dma_ws2815();
    test_emission_budget();
    test_capacity_check();
    test_max_pixels_ws2815();
    test_max_pixels_off_and_zero_refresh();
    test_decode_single_universe();
    test_decode_dmx_start_offset();
    test_decode_multi_universe();
    test_decode_missing_universe();
    test_decode_dst_too_small();
    test_decode_dmx_start_in_second_universe();
    test_preview_pattern_colors();
    test_preview_pattern_centade_pink_over_decade();
    test_preview_pattern_last_led_wins_over_marks();
    test_preview_pattern_erase_tail();
    test_preview_pattern_rgbw_white_off();
    test_preview_pattern_single_pixel();
    test_preview_pattern_overflow_is_noop();
    test_failsafe_due_logic();
    test_failsafe_fill_blackout();
    test_failsafe_fill_color_rgb();
    test_failsafe_fill_color_rgbw_white_off();
    test_failsafe_fill_overflow_is_noop();
    test_emitted_leds_non_destructive();
    test_gaps_budget_and_physical_count();
    test_preview_with_gaps();
    test_layout_whole_pixels_never_split_one();
    test_layout_counts_the_start_address();
    test_layout_one_fixture_per_universe();
    test_decode_per_fixture();
    test_one_colour_per_fixture();
    test_auto_patch_compact_and_forced_packing();
    test_patch_clashes();
    test_universe_map_shares_a_universe();
    test_fixture_spans_skip_the_dead_leds();
    test_fixture_spans_follow_grouping();
    test_white_of_fixtures();
    test_fixture_modes_each_chain_mirror();
    test_fixtures_normalize_drops_overlaps();
    test_group_strip_modes();
    test_reversed_fixture_has_the_same_pixels();
    test_scene_solid();
    test_scene_solid_rgbw_white_off();
    test_scene_chase_position_and_width();
    test_scene_rainbow_spans_hues();
    test_scene_overflow_is_noop();
    test_scene_solid_strobe();
    test_scene_chase_one_head_per_colour();
    test_scene_blobs_move_and_stay_in_bounds();
    test_scene_fire_hot_base_dark_tip();
    test_scene_scanner_bounces();
    test_scene_stripes_alternate_palette();
    test_scene_fade_crosses_palette();
    test_migrated_effect_matches_v3_scene();
    test_effect_speed_counts_double();
    test_phaser_waveforms();
    test_phaser_dimmer_rate_spread_and_floor();
    test_a_still_phaser_starts_on_the_first_pixel();
    test_fx_clock_bends_on_a_speed_change();
    test_effect_dimmer_layers();
    test_effect_dimmer_invert();
    test_control_layout();
    test_control_decode_fixture();
    test_shutter_and_strobe();
    test_control_render_fixture();
    test_control_render_channel();
    test_look_fade_settles_then_crossfades();
    test_fixture_effect_fade();
    test_control_auto_patch();
    test_pixels_plus_fixtures();
    test_matricks_layout();
    test_matricks_expand_matches_reference();
    test_matricks_on_an_effect();
    test_scene_all_effects_bounded();
    test_hue_wheel_endpoints();
    test_merge_single_source_passthrough();
    test_merge_htp_two_sources();
    test_merge_ltp_last_frame_wins();
    test_merge_third_source_rejected();
    test_merge_source_timeout_drops();
    test_merge_fresh_claim_zeroes_staging();
    test_merge_drop_and_claim_refresh();
    test_merge_zero_id_coerced();
    test_merge_htp_full_universe();
    test_universe_map_basic();
    test_universe_map_rgbw_fills_pool();
    test_universe_map_pool_exhaustion_is_reported();
    test_universe_map_clamps_at_top_of_range();
    test_universe_routable_range();
    test_show_master_scaling();
    test_show_crossfade_weight_and_blend();
    test_show_strobe();
    test_show_bands_and_effects();
    test_control_presets_and_footprint();
    test_control_sanitize();
    test_control_evaluate();
    test_control_effect_functions();
    test_control_group_slots();
    test_control_across_the_stage();
    test_effect_override_applies();
    test_colours_over_colours();
    test_stage_shapes();
    test_stage_lay_out();

    std::printf("PASS=%d FAIL=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
