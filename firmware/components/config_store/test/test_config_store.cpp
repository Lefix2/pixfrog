// Host-side unit tests for config_store struct layout and NVS blob migration.
//
// What these tests verify:
//   1. GlobalConfig / ChannelConfig struct layout is stable (regression guard
//      against accidental field reordering that would silently corrupt NVS).
//   2. The forward-migration logic (blob smaller than current struct → zero-fill
//      the new tail) correctly defaults new fields and preserves old ones.
//   3. The downgrade-detection path (stored blob larger than current struct)
//      returns false, preventing corrupt reads.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "config_store.h"

using namespace pixfrog::config;
using namespace pixfrog::led;

static int g_pass = 0, g_fail = 0;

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

// ── Migration data ───────────────────────────────────────────────────────────
//
// Builds the zero-filled-tail struct nvs_load_blob produces from an older,
// shorter blob, to check what the header helpers (sanitize_channel,
// tft_*_pct, …) make of it. This is a model of the load, not the load itself:
// the real NVS path (config_store.cpp) runs in tests/harness/
// test_config_store_nvs.cpp against an in-memory NVS.

template <typename T> bool migrate_blob(const void* old_data, size_t old_size, T& dst) {
    if (old_size > sizeof(T)) return false;
    std::memset(&dst, 0, sizeof(T));
    std::memcpy(&dst, old_data, old_size);
    return true;
}

// ── Layout invariants ────────────────────────────────────────────────────────

// Pre-web_enabled snapshot of GlobalConfig (matches the struct at the commit
// before feat/web-config). Used to simulate a firmware upgrade scenario.
// Fields must stay in the same order and with the same types as the old struct.
struct GlobalConfigPreWeb {
    bool use_dhcp;
    uint32_t static_ip;
    uint32_t static_mask;
    uint32_t static_gateway;
    uint8_t artnet_net;
    uint8_t artnet_subnet;
    char short_name[18];
    char long_name[64];
    bool artnet_poll_reply_unicast;
    uint8_t refresh_rate_hz;
    uint16_t home_timeout_s;
};

// The new struct must be strictly larger (web_enabled was appended).
static_assert(sizeof(GlobalConfig) > sizeof(GlobalConfigPreWeb),
              "GlobalConfig must be larger than pre-web snapshot");

// web_enabled must live after home_timeout_s.
static_assert(offsetof(GlobalConfig, web_enabled) >=
                  offsetof(GlobalConfig, home_timeout_s) + sizeof(uint16_t),
              "web_enabled must follow home_timeout_s in struct");

// ── Migration tests ──────────────────────────────────────────────────────────

static void test_migrate_from_pre_web_fields_preserved() {
    // Build a realistic old blob with known non-default values.
    GlobalConfigPreWeb old{};
    old.use_dhcp       = false;
    old.static_ip      = 0xC0A801C8u;  // 192.168.1.200
    old.static_mask    = 0xFFFFFF00u;
    old.static_gateway = 0xC0A80101u;  // 192.168.1.1
    old.artnet_net     = 3;
    old.artnet_subnet  = 7;
    std::strncpy(old.short_name, "myfrog", sizeof(old.short_name) - 1);
    std::strncpy(old.long_name, "My pixfrog controller", sizeof(old.long_name) - 1);
    old.artnet_poll_reply_unicast = true;
    old.refresh_rate_hz           = 30;
    old.home_timeout_s            = 120;

    GlobalConfig loaded{};
    EXPECT_TRUE(migrate_blob(&old, sizeof(old), loaded));

    EXPECT_EQ(loaded.use_dhcp, false);
    EXPECT_EQ(loaded.static_ip, 0xC0A801C8u);
    EXPECT_EQ(loaded.static_mask, 0xFFFFFF00u);
    EXPECT_EQ(loaded.static_gateway, 0xC0A80101u);
    EXPECT_EQ(loaded.artnet_net, 3);
    EXPECT_EQ(loaded.artnet_subnet, 7);
    EXPECT_TRUE(std::strcmp(loaded.short_name, "myfrog") == 0);
    EXPECT_TRUE(std::strcmp(loaded.long_name, "My pixfrog controller") == 0);
    EXPECT_EQ(loaded.artnet_poll_reply_unicast, true);
    EXPECT_EQ(loaded.refresh_rate_hz, 30);
    EXPECT_EQ(loaded.home_timeout_s, 120);
}

static void test_migrate_from_pre_web_new_field_is_false() {
    GlobalConfigPreWeb old{};
    old.use_dhcp = true;

    GlobalConfig loaded{};
    EXPECT_TRUE(migrate_blob(&old, sizeof(old), loaded));

    // web_enabled must default to false after migration from an old blob.
    EXPECT_EQ(loaded.web_enabled, false);
}

// Backlight fields appended after `language`: a config written by a
// pre-dimming firmware zero-fills them, and the accessors must read that back
// as "full brightness, never dimmed" — the behaviour that firmware had.
static void test_migrate_backlight_defaults_to_full_brightness() {
    GlobalConfigPreWeb old{};
    old.use_dhcp = true;

    GlobalConfig loaded{};
    EXPECT_TRUE(migrate_blob(&old, sizeof(old), loaded));

    EXPECT_EQ(loaded.tft_brightness, 0);  // unset
    EXPECT_EQ(loaded.tft_idle_dim, 0);
    EXPECT_EQ(loaded.tft_dim_delay_s, 0);
    EXPECT_EQ(tft_brightness_pct(loaded), 100);
    EXPECT_EQ(tft_idle_dim_pct(loaded), 0);
    EXPECT_EQ(tft_dim_delay_s(loaded), 0);
    EXPECT_TRUE(!tft_dim_enabled(loaded));  // no delay, no attenuation

    // An explicitly stored level is returned as-is; out-of-range values clamp.
    loaded.tft_brightness = 45;
    EXPECT_EQ(tft_brightness_pct(loaded), 45);
    loaded.tft_brightness = 3;
    EXPECT_EQ(tft_brightness_pct(loaded), kTftBrightnessMin);
    loaded.tft_brightness = 200;
    EXPECT_EQ(tft_brightness_pct(loaded), 100);
    loaded.tft_idle_dim = 200;
    EXPECT_EQ(tft_idle_dim_pct(loaded), 100);
    loaded.tft_dim_delay_s = 9'000;
    EXPECT_EQ(tft_dim_delay_s(loaded), kTftDimDelayMaxS);

    // Dimming needs both halves — either one at 0 leaves the panel alone.
    loaded.tft_idle_dim    = 60;
    loaded.tft_dim_delay_s = 30;
    EXPECT_TRUE(tft_dim_enabled(loaded));
    loaded.tft_dim_delay_s = 0;
    EXPECT_TRUE(!tft_dim_enabled(loaded));
    loaded.tft_dim_delay_s = 30;
    loaded.tft_idle_dim    = 0;
    EXPECT_TRUE(!tft_dim_enabled(loaded));
}

static void test_migrate_exact_size_ok() {
    // Exact-size load (no migration needed): all fields should come through.
    GlobalConfig src{};
    src.use_dhcp        = false;
    src.static_ip       = 0x0A000001u;
    src.artnet_net      = 5;
    src.refresh_rate_hz = 60;
    src.web_enabled     = true;

    GlobalConfig loaded{};
    EXPECT_TRUE(migrate_blob(&src, sizeof(src), loaded));

    EXPECT_EQ(loaded.use_dhcp, false);
    EXPECT_EQ(loaded.static_ip, 0x0A000001u);
    EXPECT_EQ(loaded.artnet_net, 5);
    EXPECT_EQ(loaded.refresh_rate_hz, 60);
    EXPECT_EQ(loaded.web_enabled, true);
}

static void test_migrate_rejects_downgrade() {
    // Simulate a downgrade: the stored blob is LARGER than the current struct.
    // migrate_blob must return false without touching dst.
    const size_t oversized = sizeof(GlobalConfig) + 16;
    uint8_t big_blob[oversized];
    std::memset(big_blob, 0xAB, oversized);

    GlobalConfig loaded{};
    std::memset(&loaded, 0xCC, sizeof(loaded));  // sentinel pattern
    EXPECT_TRUE(!migrate_blob(big_blob, oversized, loaded));

    // dst must be untouched when migration returns false.
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&loaded);
    bool untouched   = true;
    for (size_t i = 0; i < sizeof(loaded); ++i)
        if (p[i] != 0xCC) {
            untouched = false;
            break;
        }
    EXPECT_TRUE(untouched);
}

static void test_migrate_zero_size_blob_all_zero() {
    // Migrating from a zero-length blob (e.g. first boot after NVS erase)
    // must give a fully-zeroed struct. Default init should then be applied
    // separately (tested here as: are all bytes zero after migration?).
    GlobalConfig loaded{};
    std::memset(&loaded, 0xFF, sizeof(loaded));

    uint8_t empty[1] = { 0 };
    EXPECT_TRUE(migrate_blob(empty, 0, loaded));

    const uint8_t* p = reinterpret_cast<const uint8_t*>(&loaded);
    bool all_zero    = true;
    for (size_t i = 0; i < sizeof(loaded); ++i)
        if (p[i] != 0) {
            all_zero = false;
            break;
        }
    EXPECT_TRUE(all_zero);
}

// ── ChannelConfig layout guard ───────────────────────────────────────────────

// A record stops with the last fixture in use, and what it does not hold loads as
// zeros: sanitize gives every field a value that works.
static_assert(sizeof(Fixture) == 12);
static_assert(offsetof(ChannelConfig, fixtures) + kMaxFixtures * sizeof(Fixture) +
                  alignof(ChannelConfig) >
              sizeof(ChannelConfig));

static void test_channel_record_and_sanitize() {
    ChannelConfig c{};
    c.protocol               = Protocol::WS2815;
    c.gamma_x10              = 22;
    c.fixtures[0]            = make_fixture(0, 60);
    c.fixtures[1]            = make_fixture(60, 60, true, 3);
    c.fixtures[1].brightness = 128;
    c.fixtures[1].wb[2]      = 0;
    c.fixtures[1].grouping   = 2;
    c.fixtures[1].white      = kWhiteAdd;
    sanitize_channel(c);
    EXPECT_EQ(c.pixel_count, 90);
    EXPECT_EQ(live_leds(c), 120u);
    EXPECT_EQ(fixtures_end(c), 120);
    EXPECT_EQ(channel_bytes(c), offsetof(ChannelConfig, fixtures) + 2 * 12);
    ChannelConfig loaded{};
    std::memcpy(&loaded, &c, channel_bytes(c));
    sanitize_channel(loaded);
    EXPECT_TRUE(std::memcmp(&loaded, &c, sizeof(c)) == 0);

    // Settings out of bounds.
    c.fixtures[0].grouping = 0;
    c.fixtures[0].white    = 9;
    c.fixtures[1].grouping = 200;
    c.fixtures[1].profile  = kMaxProfiles;
    sanitize_channel(c);
    EXPECT_EQ(c.fixtures[0].grouping, 1);
    EXPECT_EQ(c.fixtures[0].white, kWhiteSubstitute);
    EXPECT_EQ(c.fixtures[1].grouping, kMaxGrouping);
    EXPECT_EQ(c.fixtures[1].profile, 0);
    EXPECT_EQ(c.fixtures[1].brightness, 128);
    EXPECT_EQ(c.fixtures[1].wb[2], 0);  // no blue at all: as asked

    // Nothing at all: one fixture, as a new box has.
    ChannelConfig zero{};
    sanitize_channel(zero);
    EXPECT_EQ(fixture_count(zero.fixtures, kMaxFixtures), 1u);
    EXPECT_EQ(zero.pixel_count, kDefaultFixtureLeds);
    EXPECT_EQ(zero.fixtures[0].brightness, 255);
    EXPECT_EQ(zero.gamma_x10, 10);
}

// The bars of a line take the place of its fixtures: the settings stay with the
// rank, as long as the bar is as long; the white LED does what the bar says.
static void test_bars_keep_the_settings_of_their_place() {
    const auto card = [](uint8_t model, uint16_t pixels, uint8_t per_led, uint8_t white) {
        pixfrog::ribbit::Card k{};
        k.model  = model;
        k.pixels = pixels;
        k.strip  = per_led;
        k.kinds  = static_cast<uint8_t>(white << 6);
        return k;
    };
    using namespace pixfrog::ribbit;
    pixfrog::ribbit::Line line{};
    line.cards[0] = card(kSupply, 0, 0, 0);
    line.cards[1] = card(kBar, 120, 4, kWhiteOff);
    line.cards[2] = card(kBar, 60, 3, 0);
    line.cards[3] = card(kBar, 120, 4, kWhiteAdd);
    line.count    = 4;
    ChannelConfig c{};
    c.protocol = Protocol::RibBit;
    c.gaps[0]  = { 3, 1 };
    for (uint16_t k = 0; k < 3; ++k) {
        c.fixtures[k]            = make_fixture(static_cast<uint16_t>(k * 120), 120, k == 2, 1);
        c.fixtures[k].brightness = static_cast<uint8_t>(100 + k);
        c.fixtures[k].white      = kWhiteSubstitute;
    }
    EXPECT_EQ(take_bars(c, line), 3u);
    EXPECT_EQ(c.fixtures[0].brightness, 100);
    EXPECT_EQ(c.fixtures[0].white, kWhiteOff);
    EXPECT_EQ(c.fixtures[1].pos, 120);
    EXPECT_EQ(c.fixtures[1].len, 60);
    EXPECT_EQ(c.fixtures[1].brightness, 255);  // another length: another bar
    EXPECT_EQ(c.fixtures[1].profile, 0);
    EXPECT_EQ(c.fixtures[2].pos, 180);
    EXPECT_EQ(c.fixtures[2].brightness, 102);
    EXPECT_TRUE(c.fixtures[2].reversed);
    EXPECT_EQ(c.fixtures[2].white, kWhiteAdd);
    EXPECT_EQ(c.pixel_count, 300);
    EXPECT_EQ(c.gaps[0].len, 0);
    EXPECT_TRUE(has_white_led(c, line, 0));
    EXPECT_TRUE(!has_white_led(c, line, 1));
    EXPECT_TRUE(!has_white_led(c, line, 3));
    c.protocol = Protocol::SK6812;  // a strip: all of them, or none
    EXPECT_TRUE(has_white_led(c, line, 1));
    c.protocol = Protocol::WS2815;
    EXPECT_TRUE(!has_white_led(c, line, 0));
}

// The LEDs past `leds` go, and the pixels with them.
static void test_cut_wire() {
    ChannelConfig c{};
    c.protocol    = Protocol::WS2815;
    c.fixtures[0] = make_fixture(0, 60);
    c.fixtures[1] = make_fixture(60, 60);
    c.fixtures[2] = make_fixture(130, 60);
    count_pixels(c);
    EXPECT_EQ(c.pixel_count, 180);
    cut_wire(c, 1000);
    EXPECT_EQ(c.pixel_count, 180);
    cut_wire(c, 100);
    EXPECT_EQ(c.pixel_count, 100);
    EXPECT_EQ(fixture_count(c.fixtures, kMaxFixtures), 2u);
    EXPECT_EQ(c.fixtures[1].len, 40);
}

// A clock below kMinClockHz inflates a clocked frame past
// kMaxSamplesPerFrame; the output backend then refuses every frame and the
// channel goes dark. sanitize_channel is the last line of defence for values
// that reached NVS before the write paths were bounded.
// A W order on a 3-channel protocol (a protocol changed under it) drops W; an
// RGB order on an RGBW protocol takes W last — the wire bytes it already sent.
static void test_sanitize_keeps_order_in_protocol_family() {
    ChannelConfig c = {};
    c.protocol      = Protocol::WS2815;
    c.color_order   = ColorOrder::WGRB;
    sanitize_channel(c);
    EXPECT_TRUE(c.color_order == ColorOrder::GRB);
    c.protocol = Protocol::SK6812;
    sanitize_channel(c);
    EXPECT_TRUE(c.color_order == ColorOrder::GRBW);
    c.color_order = static_cast<ColorOrder>(200);
    c.protocol    = Protocol::WS2812B;
    sanitize_channel(c);
    EXPECT_TRUE(c.color_order == ColorOrder::RGB);
}

static void test_sanitize_clamps_clock_hz() {
    ChannelConfig c{};

    // 0 is a pre-clock blob, not a slow request: it takes the default, not the
    // floor, or a legacy channel silently drops from 4 MHz to 500 kHz.
    c.clock_hz = 0;
    sanitize_channel(c);
    EXPECT_EQ(c.clock_hz, kDefaultClockHz);

    // The value that used to reach the encoder from the console and web API.
    c.clock_hz = 100'000;
    sanitize_channel(c);
    EXPECT_EQ(c.clock_hz, kMinClockHz);

    c.clock_hz = kMaxClockHz + 1;
    sanitize_channel(c);
    EXPECT_EQ(c.clock_hz, kMaxClockHz);

    // In-range values are left alone.
    c.clock_hz = 4'000'000;
    sanitize_channel(c);
    EXPECT_EQ(c.clock_hz, 4'000'000u);
}

// What drives an output from the network: two switches in the packing byte,
// and a fixture address in what was the record's tail padding.
static void test_dmx_modes_and_the_fixture_address() {
    ChannelConfig c{};
    // A blob of before the switches: pixel mapping alone.
    EXPECT_TRUE(pixel_mapped(c) && !fixture_controlled(c));
    EXPECT_EQ(fix_universe(c), 0);
    EXPECT_EQ(fix_dmx_start(c), 1);

    set_pixel_layout(c, kPackWholePixels);
    set_dmx_modes(c, true, true);
    set_fix_address(c, 32767, 512);
    EXPECT_TRUE(pixel_mapped(c) && fixture_controlled(c));
    EXPECT_EQ(pixel_layout(c), kPackWholePixels);
    EXPECT_EQ(fix_universe(c), 32767);
    EXPECT_EQ(fix_dmx_start(c), 512);
    set_fix_address(c, 300, 17);
    EXPECT_EQ(fix_universe(c), 300);
    EXPECT_EQ(fix_dmx_start(c), 17);
    set_fix_address(c, 300, 0);  // out of range: the first channel
    EXPECT_EQ(fix_dmx_start(c), 1);
    set_fix_address(c, 300, 600);
    EXPECT_EQ(fix_dmx_start(c), 1);
    // The switches leave the layout alone, the layout leaves the switches.
    set_dmx_modes(c, false, false);
    EXPECT_TRUE(!pixel_mapped(c) && !fixture_controlled(c));
    EXPECT_EQ(pixel_layout(c), kPackWholePixels);
    set_pixel_layout(c, kPackFixtureColour);
    EXPECT_TRUE(!pixel_mapped(c) && !fixture_controlled(c));
    EXPECT_TRUE(std::strcmp(packing_id(c.packing), "colour") == 0);
    sanitize_channel(c);
    EXPECT_TRUE(!pixel_mapped(c) && !fixture_controlled(c));
    EXPECT_EQ(pixel_layout(c), kPackFixtureColour);

    EXPECT_EQ(white_mode_from_id("off"), kWhiteOff);
    EXPECT_EQ(white_mode_from_id("lol"), -1);

    // Bits this firmware does not know, a layout past the last: dropped.
    ChannelConfig odd{};
    odd.packing = 0x38 | 6 | kChanFixtureCtl;
    sanitize_channel(odd);
    EXPECT_EQ(odd.packing, kPackContinuous | kChanFixtureCtl);
}

// ── main ──────────────────────────────────────────────────────────────────────

// Groups: counts capped, out-of-range and repeated members dropped (order
// kept), names terminated, slots past the count cleared.
static void test_groups_sanitize() {
    static GroupsConfig g{};
    g.count = 20;  // past kMaxGroups
    std::memset(g.groups[0].name, 'x', sizeof(g.groups[0].name));
    g.groups[0].count      = 5;
    g.groups[0].members[0] = { 2, 3 };
    g.groups[0].members[1] = { 9, 0 };   // no output 9
    g.groups[0].members[2] = { 2, 3 };   // repeated
    g.groups[0].members[3] = { 1, 40 };  // no fixture 40
    g.groups[0].members[4] = { 0, 1 };
    sanitize_groups(g);
    EXPECT_EQ(g.count, kMaxGroups);
    EXPECT_EQ(g.groups[0].count, 2);
    EXPECT_EQ(g.groups[0].members[1].output, 0);
    EXPECT_EQ(g.groups[0].name[kGroupNameMax - 1], 0);
    g.count = 1;
    sanitize_groups(g);
    EXPECT_EQ(g.groups[1].count, 0);
}

static void test_effect_sanitize() {
    Effect bad{};
    std::memset(&bad, 0xFF, sizeof(bad));
    sanitize_effect(bad);
    EXPECT_EQ(bad.name[kEffectNameMax - 1], '\0');
    EXPECT_EQ(bad.generator, kSceneFxSolid);
    EXPECT_EQ(bad.num_colors, kSceneColorsMax);
    EXPECT_EQ(bad.ph_wave, kPhaserNone);
    EXPECT_EQ(bad.flags, kEffectFlagsMask);
    EXPECT_EQ(bad.reserved[0] + bad.reserved[4], 0);
    EXPECT_EQ(bad.ph_attack + bad.ph_decay, 510);  // any share is valid: the wave splits them
    EXPECT_EQ(bad.block, 255);  // any count is valid: the renderer clamps to the run

    Effect zero{};
    sanitize_effect(zero);
    EXPECT_EQ(zero.num_colors, 1);
    EXPECT_EQ(effect_num_colors(Effect{}), 1);
}

// A part per place of a layer: the first one keeps it. Places, palettes and blends
// past their bounds go, and the layers no part is on.
static void test_scene_parts_sanitize() {
    Scene s{};
    std::memset(s.name, 'y', sizeof(s.name));
    s.num_parts = 200;  // past the capacity
    s.parts[0]  = { 0, 3, kFixtureModeChain, kMaxPalettes + 1, {} };
    s.parts[1]  = { kRows, 4, 0, 0, {} };  // no such group: dropped
    s.parts[2]  = { 2, 5, pack_scene_mode(kFixtureModeStep, true, 1), kMaxPalettes, {} };
    s.parts[3]  = { 0, 6, 0, 0, {} };  // everything is taken on this layer: dropped
    s.parts[4]  = { 0, 7, pack_scene_mode(kFixtureModeEach, false, 1), 0, {} };  // on that one not
    s.parts[11] = { 16, kBlackEffect, kFixtureModeMirror, 0, {} };
    for (size_t k = 5; k < 11; ++k)
        s.parts[k].row = 99;
    s.layers[0]   = { kBlendCount, 9 };
    s.layers[1]   = { kBlendMask, 200 };
    s.layers[3]   = { kBlendAdd, 7 };
    s.reserved[1] = 5;
    sanitize_scene(s);
    EXPECT_EQ(s.name[kSceneNameMax - 1], '\0');
    EXPECT_EQ(s.num_parts, 4);
    EXPECT_EQ(s.parts[0].effect, 3);
    EXPECT_EQ(s.parts[0].fixture_mode, kFixtureModeChain);
    EXPECT_EQ(part_palette(s.parts[0]), -1);
    EXPECT_EQ(part_group(s.parts[0]), -1);
    EXPECT_EQ(part_group(s.parts[1]), 1);
    EXPECT_EQ(part_layer(s.parts[1]), 1);
    EXPECT_EQ(s.parts[1].fixture_mode, pack_scene_mode(kFixtureModeStep, true, 1));
    EXPECT_EQ(part_palette(s.parts[1]), kMaxPalettes - 1);
    EXPECT_EQ(s.parts[2].effect, 7);
    EXPECT_EQ(part_group(s.parts[3]), 15);
    EXPECT_EQ(s.parts[4].row + s.parts[11].row, 0);
    EXPECT_EQ(s.reserved[1], 0);
    EXPECT_EQ(s.layers[0].blend + s.layers[0].dim, 0);
    EXPECT_EQ(s.layers[1].blend, kBlendMask);
    EXPECT_EQ(s.layers[1].dim, 200);
    EXPECT_EQ(s.layers[3].dim, 0);

    EXPECT_EQ(scene_rows(s), 1u | 1u << 2 | 1u << 16);
    EXPECT_EQ(scene_rows(s, 0), 1u | 1u << 16);
    EXPECT_EQ(scene_rows(s, 1), 1u | 1u << 2);
    EXPECT_EQ(scene_rows(s, 2), 0u);
    EXPECT_TRUE(scene_part(s, 0, 2) == nullptr);
    EXPECT_TRUE(scene_part(s, 1, 2) == &s.parts[1]);

    const Scene one = make_scene("A very long scene name", 2, 3, kFixtureModeChain);
    EXPECT_EQ(std::strlen(one.name), kSceneNameMax - 1);
    EXPECT_EQ(one.num_parts, 1);
    EXPECT_EQ(one.parts[0].row, 3);
    EXPECT_EQ(one.parts[0].effect, 2);
    EXPECT_EQ(one.parts[0].fixture_mode, kFixtureModeChain);
    EXPECT_EQ(scene_rows(Scene{}), 0u);
}

// Called on a place no part is aimed at, a scene plays what everything plays there,
// or its first part; on a layer it has nothing on, those of the first one's.
static void test_scene_part_for() {
    Scene s     = make_scene("Mixed", 4, row_of_group(2));
    s.num_parts = 3;
    s.parts[1]  = { 0, 5, kFixtureModeEach, 0, {} };
    s.parts[2]  = { row_of_group(0), 6, pack_scene_mode(kFixtureModeChain, false, 2), 3, {} };
    EXPECT_TRUE(scene_part_for(s, 0, row_of_group(2)) == &s.parts[0]);
    EXPECT_TRUE(scene_part_for(s, 0, row_of_group(7)) == &s.parts[1]);
    EXPECT_TRUE(scene_part_for(s, 2, row_of_group(0)) == &s.parts[2]);
    EXPECT_TRUE(scene_part_for(s, 2, row_of_group(7)) == nullptr);
    EXPECT_EQ(scene_layer_for(s, 2), 2);
    EXPECT_EQ(scene_layer_for(s, 1), 0);
    EXPECT_TRUE(scene_part_for(s, 1, row_of_group(2)) == &s.parts[0]);
    s.num_parts = 1;
    EXPECT_TRUE(scene_part_for(s, 0, row_of_group(7)) == &s.parts[0]);
    EXPECT_TRUE(scene_part_for(Scene{}, 0, 0) == nullptr);
    EXPECT_EQ(scene_layer_for(Scene{}, 3), 3);
}

static void test_modes_and_names() {
    for (uint8_t mode = 0; mode < kFixtureModeCount; ++mode)
        for (uint8_t layer = 0; layer < kLayers; ++layer) {
            const uint8_t packed = pack_scene_mode(mode, (mode & 1) != 0, layer);
            EXPECT_EQ(scene_mode_of(packed), mode);
            EXPECT_EQ(scene_layer_of(packed), layer);
            EXPECT_EQ(scene_reverse_of(packed), (mode & 1) != 0);
        }
    EXPECT_EQ(scene_mode_of(pack_scene_mode(kFixtureModeCount)), kFixtureModeEach);
    EXPECT_EQ(std::strcmp(fixture_mode_id(kFixtureModeStep), "step"), 0);
    EXPECT_EQ(std::strcmp(blend_id(kBlendMask), "mask"), 0);
    EXPECT_EQ(std::strcmp(blend_id(kBlendCount), "cover"), 0);
    EXPECT_EQ(std::strcmp(trigger_mode_id(kTriggerOnce), "once"), 0);
    EXPECT_EQ(std::strcmp(trigger_mode_id(kTriggerCount), "held"), 0);
    EXPECT_EQ(group_of_row(row_of_group(15)), 15);
    EXPECT_EQ(group_of_row(kRowEverything), -1);
    // What the API calls them, both ways.
    for (const uint8_t e :
         { uint8_t{ 0 }, uint8_t{ 30 }, kSteadyEffect, kSameEffect, kBlackEffect })
        EXPECT_EQ(effect_of_number(effect_number(e)), e);
    EXPECT_EQ(effect_number(kSteadyEffect), -1);
    EXPECT_EQ(effect_number(kBlackEffect), -3);
}

// Scenes go to the store to their last part, and a blob that is not that is refused.
static void test_scenes_pack() {
    static SceneBank bank, back;
    static uint8_t blob[kSceneBytesMax];
    std::memset(&bank, 0, sizeof(bank));
    bank.count     = 3;
    bank.scenes[0] = make_scene("One", 1);
    bank.scenes[1] = make_scene("Two", 2, 5, kFixtureModeStep);
    EXPECT_EQ(scene_set_part(bank.scenes[1], 1, { 6, 3, pack_scene_mode(0, true, 2), 9, {} }), 1);
    bank.scenes[1].layers[2] = { kBlendAdd, 50 };
    const size_t bytes       = pack_scenes(bank, blob);
    EXPECT_EQ(bytes, 1 + 3 * kSceneHead + 3 * sizeof(ScenePart));
    EXPECT_TRUE(unpack_scenes(blob, bytes, back));
    EXPECT_TRUE(std::memcmp(&bank, &back, sizeof(bank)) == 0);

    for (size_t cut = 0; cut < bytes; ++cut)
        EXPECT_TRUE(!unpack_scenes(blob, cut, back));
    EXPECT_EQ(back.count, 0);
    EXPECT_TRUE(!unpack_scenes(blob, bytes + 1, back));
    EXPECT_EQ(back.count + back.scenes[0].num_parts, 0);
    blob[0] = kMaxScenes + 1;
    EXPECT_TRUE(!unpack_scenes(blob, bytes, back));
    blob[0]                              = 3;
    blob[1 + offsetof(Scene, num_parts)] = kMaxSceneParts + 1;
    EXPECT_TRUE(!unpack_scenes(blob, bytes, back));

    bank.count = kMaxScenes;
    for (Scene& s : bank.scenes)
        s.num_parts = kMaxSceneParts;
    EXPECT_EQ(pack_scenes(bank, blob), kSceneBytesMax);
    EXPECT_TRUE(unpack_scenes(blob, kSceneBytesMax, back));

    // The other banks: a 4-byte header then the records, nothing in between.
    EXPECT_EQ(effect_bank_bytes(0), 4);
    EXPECT_EQ(effect_bank_bytes(kMaxEffects), sizeof(EffectBank));
    EXPECT_EQ(trigger_bank_bytes(kMaxTriggers), sizeof(TriggerBank));
}

static void test_trigger_sanitize() {
    Trigger bad;
    std::memset(&bad, 0xFF, sizeof(bad));
    sanitize_trigger(bad);
    EXPECT_EQ(bad.name[kEffectNameMax - 1], '\0');
    EXPECT_EQ(bad.scene + bad.palette + bad.mode + bad.blend + bad.reserved, 0);
    EXPECT_EQ(bad.fixture_mode, pack_scene_mode(kFixtureModeStep, true));
    EXPECT_EQ(bad.strobe_hz10, kMaxTriggerHz10);
    EXPECT_EQ(bad.fade_in, kMaxTriggerMs);
    EXPECT_EQ(bad.length, kMaxTriggerMs);
    EXPECT_EQ(bad.groups, 0xFFFFu);
    Trigger once{};
    once.mode   = kTriggerOnce;
    once.effect = kSameEffect;  // there is none to follow
    sanitize_trigger(once);
    EXPECT_EQ(once.length, 1000);
    EXPECT_EQ(once.effect, kSteadyEffect);
}

// How a part crosses the stage: read back as it was asked, and zero when it does
// not — parts are compared as bytes.
static void test_across() {
    for (uint8_t shape = kAcrossSweep; shape < kAcrossCount; ++shape)
        for (int turn = 0; turn < kAcrossTurns; ++turn) {
            const auto x = static_cast<uint8_t>(turn), y = static_cast<uint8_t>(turn * 7);
            const Across a = make_across(shape, turn, x, y, (turn & 1) != 0);
            EXPECT_EQ(across_shape(a), shape);
            EXPECT_EQ(across_turn(a), turn);
            EXPECT_EQ(across_x(a), x);
            EXPECT_EQ(across_y(a), y);
            EXPECT_EQ(across_phaser_only(a), (turn & 1) != 0);
            const Across again = sanitize_across(a);
            EXPECT_TRUE(std::memcmp(&a, &again, sizeof(a)) == 0);
        }
    EXPECT_EQ(across_turn(make_across(kAcrossSweep, -90)), 270);
    EXPECT_EQ(across_turn(make_across(kAcrossSweep, 765)), 45);

    const Across none{};
    const Across off[] = { make_across(kAcrossOff, 200, 1, 2, true), make_across(kAcrossCount),
                           sanitize_across(Across{ 0xFC, 9, 9, 9 }) };
    for (const Across& a : off)
        EXPECT_TRUE(std::memcmp(&a, &none, sizeof(a)) == 0);
    // 0x1FF is no turn, and the bits without a meaning yet are dropped.
    const Across wild = sanitize_across(Across{ 0xFA, 0xFF, 0, 0 });
    EXPECT_EQ(wild.bits, kAcrossCircles);
    EXPECT_EQ(across_turn(wild), 511 - 360);
    EXPECT_EQ(across_x(wild), 128);

    EXPECT_EQ(std::strcmp(across_id(kAcrossOff), "off"), 0);
    EXPECT_EQ(std::strcmp(across_id(kAcrossRadar), "radar"), 0);
    EXPECT_EQ(std::strcmp(across_id(kAcrossCount), "off"), 0);
}

// Editing one part: one that was on its new place goes.
static void test_scene_set_part() {
    Scene s     = make_scene("Edit", 0);
    s.num_parts = 3;
    s.parts[1]  = { 1, 1, 0, 0, {} };
    s.parts[2]  = { 5, 2, 0, 0, {} };
    ScenePart p = s.parts[1];
    p.row       = 0;  // where part 0 is
    EXPECT_EQ(scene_set_part(s, 1, p), 0);
    EXPECT_EQ(s.num_parts, 2);
    EXPECT_EQ(s.parts[0].effect, 1);
    EXPECT_EQ(s.parts[1].row, 5);
    EXPECT_EQ(scene_set_part(s, 2, { 5, 9, 0, 0, {} }), 1);  // a new one
    EXPECT_EQ(s.num_parts, 2);                               // it took the group over
    EXPECT_EQ(s.parts[1].effect, 9);
    EXPECT_EQ(scene_set_part(s, 2, { 5, 8, pack_scene_mode(0, false, 3), 0, {} }), 2);
    EXPECT_EQ(s.num_parts, 3);  // on another layer: next to it
    EXPECT_EQ(s.parts[3].row + s.parts[3].effect, 0);

    Scene full{};
    for (uint8_t r = 0; r < kMaxSceneParts; ++r)
        full.parts[r] = { r, r, 0, 0, {} };
    full.num_parts = kMaxSceneParts;
    EXPECT_EQ(scene_set_part(full, kMaxSceneParts, { 15, 0, 0, 0, {} }), -1);
    EXPECT_EQ(full.num_parts, kMaxSceneParts);  // untouched
    EXPECT_EQ(full.parts[11].row, 11);
    EXPECT_EQ(scene_set_part(full, kMaxSceneParts, { 11, 3, 0, 0, {} }), 11);  // room made
    EXPECT_EQ(full.parts[11].effect, 3);
}

// An effect takes a number of colours; a palette gives them.
static void test_palettes() {
    Palette bad{};
    std::memset(&bad, 0xFF, sizeof(bad));
    sanitize_palette(bad);
    EXPECT_EQ(bad.name[kEffectNameMax - 1], '\0');
    EXPECT_EQ(bad.num_colors, kSceneColorsMax);
    EXPECT_EQ(bad.reserved[0] + bad.reserved[2], 0);
    EXPECT_EQ(palette_num_colors(Palette{}), 1);

    Effect e{};
    e.num_colors = 3;
    e.speed      = 77;
    std::memset(e.colors, 9, sizeof(e.colors));
    Effect two = e, one = e, many = e;
    apply_palette(two, Palette{ "", 2, { { 1, 2, 3 }, { 4, 5, 6 } }, {} });
    EXPECT_EQ(two.num_colors, 2);  // fewer than it takes: it runs on those
    EXPECT_EQ(two.colors[0][2], 3);
    EXPECT_EQ(two.colors[1][0], 4);
    EXPECT_EQ(two.colors[2][0], 1);  // past them: the palette again
    EXPECT_EQ(two.speed, 77);
    apply_palette(one, Palette{ "", 1, { { 7, 0, 0 } }, {} });
    EXPECT_EQ(one.num_colors, 1);
    EXPECT_EQ(one.colors[3][0], 7);
    apply_palette(many, Palette{ "", 4, { { 1 }, { 2 }, { 3 }, { 4 } }, {} });
    EXPECT_EQ(many.num_colors, 3);  // it takes three: the fourth is left aside
    EXPECT_EQ(many.colors[2][0], 3);
    EXPECT_EQ(palette_bank_bytes(kMaxPalettes), sizeof(PaletteBank));
}

// What a MIDI control does is checked against what it takes: a value, a place.
static void test_midi_links() {
    MidiMap m{};
    EXPECT_TRUE(midi_link_valid(MidiLink{}));  // nothing, on purpose
    const auto link = [](MidiDo does, uint8_t arg = 0, uint8_t at = kMidiHere) {
        MidiLink l{};
        l.from   = static_cast<uint8_t>(MidiFrom::Note);
        l.number = 36;
        l.does   = static_cast<uint8_t>(does);
        l.arg    = arg;
        l.at     = at;
        return l;
    };
    EXPECT_TRUE(midi_link_valid(link(MidiDo::Trigger, 31)));
    EXPECT_TRUE(!midi_link_valid(link(MidiDo::Trigger, 32)));
    EXPECT_TRUE(midi_link_valid(link(MidiDo::Palette, kMidiOwn, 1)));
    EXPECT_TRUE(!midi_link_valid(link(MidiDo::Palette, 0, kRows + 1)));
    EXPECT_TRUE(midi_link_valid(link(MidiDo::Level, 0, kRows)));
    EXPECT_TRUE(!midi_link_valid(link(MidiDo::Pick)));  // of what?
    EXPECT_TRUE(!midi_link_valid(link(MidiDo::Beat, 0, 1)));
    EXPECT_TRUE(midi_add(m, link(MidiDo::Beat)));
    EXPECT_TRUE(!midi_add(m, link(MidiDo::Stop)));  // the control does something already
    EXPECT_EQ(m.count, 1);
}

// The settings of a fixture follow it where the sort puts it.
static void test_fixtures_are_sorted_with_their_settings() {
    const Fixture f = make_fixture(40, 1024, true, 5);
    EXPECT_EQ(f.len, 1024);
    EXPECT_TRUE(f.reversed);
    EXPECT_EQ(f.profile, 5);
    const Fixture there = moved_fixture(f, 7, 8);
    EXPECT_EQ(there.pos, 7);
    EXPECT_EQ(there.len, 8);
    EXPECT_EQ(there.profile, 5);
    EXPECT_TRUE(there.reversed);

    Fixture list[kMaxFixtures] = {};
    list[0]                    = make_fixture(50, 10, false, 3);
    list[1]                    = make_fixture(0, 10, true, 6);
    list[2]                    = make_fixture(55, 10, false, 1);  // overlaps the first: dropped
    list[3]                    = make_fixture(20, 0, false, 2);   // no LED: not a fixture
    EXPECT_EQ(normalize_fixtures(list, kMaxFixtures), 2);
    EXPECT_EQ(list[0].pos, 0);
    EXPECT_EQ(list[0].profile, 6);
    EXPECT_TRUE(list[0].reversed);
    EXPECT_EQ(list[1].pos, 50);
    EXPECT_EQ(list[1].profile, 3);
    EXPECT_EQ(fixture_count(list, kMaxFixtures), 2);
}

static void test_profile_presets_and_sanitize() {
    static_assert(sizeof(ProfileBank) == 548, "ProfileBank NVS image");
    ProfileBank b = default_profiles();
    EXPECT_EQ(b.count, 4);
    EXPECT_TRUE(std::strcmp(b.profiles[0].name, "RGB") == 0);
    EXPECT_EQ(profile_footprint(b.profiles[0]), 3);
    EXPECT_EQ(profile_footprint(b.profiles[1]), 4);
    EXPECT_EQ(profile_footprint(b.profiles[2]), 6);
    EXPECT_EQ(profile_footprint(b.profiles[3]), 16);  // 15 slots, a 16-bit dimmer
    EXPECT_EQ(b.profiles[3].count, 15);
    // RGB FX: R, G, B, effect bank, effect speed, strobe.
    const Profile& fx = b.profiles[2];
    EXPECT_EQ(fx.slots[0].fn, static_cast<uint8_t>(FixFn::Red));
    EXPECT_EQ(fx.slots[3].fn, static_cast<uint8_t>(FixFn::Bank));
    EXPECT_EQ(fx.slots[4].fn, static_cast<uint8_t>(FixFn::Speed));
    EXPECT_EQ(fx.slots[5].fn, static_cast<uint8_t>(FixFn::Strobe));
    EXPECT_EQ(b.profiles[3].slots[1].fn,
              static_cast<uint8_t>(FixFn::Shutter));  // Full: the pro one
    EXPECT_EQ(b.format, kProfileFormat);
    // A bank of before the split: its Shutter slots were the manual strobe.
    ProfileBank old = b;
    old.format      = 0;
    migrate_profiles_format(old);
    EXPECT_EQ(old.profiles[3].slots[1].fn, static_cast<uint8_t>(FixFn::Strobe));
    EXPECT_EQ(old.format, kProfileFormat);
    migrate_profiles_format(old);  // once only
    EXPECT_EQ(old.profiles[2].slots[5].fn, static_cast<uint8_t>(FixFn::Strobe));
    EXPECT_EQ(b.profiles[3].slots[5].arg, 1);  // Full: the second colour's red
    for (uint8_t fn = 0; fn < static_cast<uint8_t>(FixFn::Count); ++fn)
        EXPECT_EQ(fix_fn_from_id(fix_fn_id(fn)), fn);
    EXPECT_EQ(fix_fn_from_id("nope"), -1);
    EXPECT_TRUE(std::strcmp(fix_fn_id(200), "none") == 0);
    EXPECT_TRUE(std::strcmp(profile_preset_id(ProfilePreset::RgbFx), "rgb_fx") == 0);

    // An empty bank (a blob absent or zeroed) reads as the presets.
    ProfileBank empty{};
    sanitize_profiles(empty);
    EXPECT_EQ(empty.count, 4);
    EXPECT_EQ(profile_footprint(empty.profiles[2]), 6);

    ProfileBank bad{};
    std::memset(&bad, 0xFF, sizeof(bad));
    sanitize_profiles(bad);
    EXPECT_EQ(bad.count, kMaxProfiles);
    EXPECT_EQ(bad.reserved[0], 0);
    EXPECT_EQ(bad.profiles[0].name[kProfileNameMax - 1], '\0');
    EXPECT_EQ(bad.profiles[0].count, kMaxProfileSlots);
    EXPECT_EQ(bad.profiles[0].slots[0].fn, 0);  // an unknown function is a spare channel
    EXPECT_EQ(bad.profiles[0].slots[0].arg, 0);

    // Flags stay on the functions they belong to; an empty profile is plain
    // RGB under its own name; what is past the counts is cleared.
    ProfileBank m{};
    m.count                = 2;
    m.profiles[0].count    = 3;
    m.profiles[0].slots[0] = profile_slot(FixFn::Dimmer, kProfileArgFine | 3);
    m.profiles[0].slots[1] = profile_slot(FixFn::Red, kProfileArgFine | 2);
    m.profiles[0].slots[2] = profile_slot(FixFn::Shutter, 0xFF);
    m.profiles[0].slots[9] = profile_slot(FixFn::Blue);  // past the count
    std::strcpy(m.profiles[1].name, "Bare");
    m.profiles[5].count = 4;  // past the bank's count
    sanitize_profiles(m);
    EXPECT_EQ(m.profiles[0].slots[0].arg, kProfileArgFine);
    EXPECT_EQ(m.profiles[0].slots[1].arg, 2);
    EXPECT_EQ(m.profiles[0].slots[2].arg, 0);
    EXPECT_EQ(m.profiles[0].slots[9].fn, 0);
    EXPECT_EQ(profile_footprint(m.profiles[0]), 4);
    EXPECT_TRUE(std::strcmp(m.profiles[1].name, "Bare") == 0);
    EXPECT_EQ(profile_footprint(m.profiles[1]), 3);
    EXPECT_EQ(m.profiles[5].count, 0);
}

static void test_scene_index_remap() {
    // Delete scene 2 of [0 1 2 3 4].
    EXPECT_EQ(remap_scene_index(1, SceneEdit::Delete, 2), 1);
    EXPECT_EQ(remap_scene_index(2, SceneEdit::Delete, 2), -1);
    EXPECT_EQ(remap_scene_index(3, SceneEdit::Delete, 2), 2);
    EXPECT_EQ(remap_scene_index(-1, SceneEdit::Delete, 2), -1);
    // Move 1 → 3: [0 2 3 1 4].
    EXPECT_EQ(remap_scene_index(1, SceneEdit::Move, 1, 3), 3);
    EXPECT_EQ(remap_scene_index(2, SceneEdit::Move, 1, 3), 1);
    EXPECT_EQ(remap_scene_index(3, SceneEdit::Move, 1, 3), 2);
    EXPECT_EQ(remap_scene_index(0, SceneEdit::Move, 1, 3), 0);
    EXPECT_EQ(remap_scene_index(4, SceneEdit::Move, 1, 3), 4);
    // Move 3 → 1: [0 3 1 2 4].
    EXPECT_EQ(remap_scene_index(3, SceneEdit::Move, 3, 1), 1);
    EXPECT_EQ(remap_scene_index(1, SceneEdit::Move, 3, 1), 2);
    EXPECT_EQ(remap_scene_index(2, SceneEdit::Move, 3, 1), 3);
    EXPECT_EQ(remap_scene_index(4, SceneEdit::Move, 3, 1), 4);
    EXPECT_EQ(remap_scene_index(2, SceneEdit::Move, 2, 2), 2);
}

static StageItem stage_bar(uint8_t output, uint8_t fixture, int16_t y) {
    StageItem it{};
    it.output       = output;
    it.fixture      = fixture;
    it.shape        = kStagePath;
    it.count        = 2;
    it.points[0][0] = -5;
    it.points[0][1] = y;
    it.points[1][0] = 235;
    it.points[1][1] = y;
    return it;
}

static void test_stage_plan() {
    // What an item can be.
    StageItem it = stage_bar(7, 31, 0);
    EXPECT_TRUE(stage_item_valid(it));
    it.fixture = kMaxFixtures;
    EXPECT_TRUE(!stage_item_valid(it));
    it = stage_bar(8, 0, 0);
    EXPECT_TRUE(!stage_item_valid(it));
    it       = stage_bar(0, 0, 0);
    it.count = 1;
    EXPECT_TRUE(!stage_item_valid(it));
    it.count = kStagePointsMax + 1;
    EXPECT_TRUE(!stage_item_valid(it));
    it.count = 3;
    it.shape = kStageRing;  // a centre and a first LED, no more
    EXPECT_TRUE(!stage_item_valid(it));
    it.shape = kStageGrid;  // no rows
    EXPECT_TRUE(!stage_item_valid(it));
    it.arg = kStageSameWay;
    EXPECT_TRUE(!stage_item_valid(it));
    it.arg = kStageSameWay | 8;
    EXPECT_TRUE(stage_item_valid(it));
    it.shape = kStageShapeCount;
    EXPECT_TRUE(!stage_item_valid(it));
    EXPECT_TRUE(!std::strcmp(stage_shape_id(kStageGrid), "grid"));
    EXPECT_TRUE(!std::strcmp(stage_shape_id(kStageShapeCount), "?"));

    // A plan reads back as it was written, and holds a thing once.
    static StageConfig s;
    s = StageConfig{};
    EXPECT_EQ(stage_read(s, 0, it), 0u);
    EXPECT_TRUE(stage_add(s, stage_bar(1, 4, -8)));
    EXPECT_TRUE(!stage_add(s, stage_bar(1, 4, 100)));
    EXPECT_EQ(s.bytes, 13);
    StageItem ring{};
    ring.output  = 1;
    ring.fixture = 9;
    ring.shape   = kStageRing;
    ring.arg     = 1;
    ring.count   = 2;
    EXPECT_TRUE(stage_add(s, ring));
    const size_t second = stage_read(s, 0, it);
    EXPECT_EQ(second, 13u);
    EXPECT_EQ(it.fixture, 4);
    EXPECT_EQ(it.points[0][0], -5);
    EXPECT_EQ(it.points[1][0], 235);
    EXPECT_EQ(it.points[1][1], -8);
    EXPECT_EQ(stage_read(s, second, it), 26u);
    EXPECT_EQ(it.shape, kStageRing);
    EXPECT_EQ(it.arg, 1);
    EXPECT_EQ(stage_read(s, 26, it), 0u);

    // Full: the next one is refused, the plan as it was.
    s        = StageConfig{};
    size_t n = 0;
    for (uint8_t o = 0; o < kNumChannels; ++o)
        for (uint8_t f = 0; f < kMaxFixtures; ++f)
            n += stage_add(s, stage_bar(o, f, 0));
    EXPECT_EQ(n, kStageBytesMax / 13);
    EXPECT_EQ(s.bytes, n * 13);

    // Damaged flash: what comes before the damage stays.
    s = StageConfig{};
    stage_add(s, stage_bar(0, 0, 0));
    stage_add(s, stage_bar(0, 1, 40));
    s.data[13] = 200;  // no such output
    sanitize_stage(s);
    EXPECT_EQ(s.bytes, 13);
    EXPECT_EQ(s.data[13], 0);
    s.bytes = 0xFFFF;  // longer than the blob: read to its end at most
    sanitize_stage(s);
    EXPECT_TRUE(s.bytes >= 13 && s.bytes <= kStageBytesMax);
    s.bytes = 12;  // an item cut short
    sanitize_stage(s);
    EXPECT_EQ(s.bytes, 0);
}

// A name is cut between two characters, never within one. What is no character
// reads '?'; what is one stays as it is.
static void test_text_is_made_utf8() {
    const struct {
        const char *from, *to;
    } kCases[] = {
        { "", "" },
        { "Ramp 2", "Ramp 2" },
        { "For\xC3\xAAt", "For\xC3\xAAt" },
        { "\xE2\x82\xAC \xEF\xBF\xBD", "\xE2\x82\xAC \xEF\xBF\xBD" },
        { "\xF0\x9F\x90\xB8\xF4\x8F\xBF\xBF", "\xF0\x9F\x90\xB8\xF4\x8F\xBF\xBF" },
        // Cut: two, three and four bytes long.
        { "For\xC3\xAAt enchant\xC3", "For\xC3\xAAt enchant" },
        { "5 \xE2", "5 " },
        { "5 \xE2\x82", "5 " },
        { "\xF0\x9F\x90", "" },
        // Another code page.
        { "\x90t\x82.fseq", "?t?.fseq" },
        { "Sc\xE8ne", "Sc?ne" },
        // Bytes no text has: too long a form, a surrogate, past the last one.
        { "\xC0\xAF.", "??." },
        { "\xE0\x80\xAF.", "???." },
        { "\xF0\x80\x80\xAF.", "????." },
        { "\xED\xA0\x80.", "???." },
        { "\xF4\x90\x80\x80.", "????." },
        { "\xF5\x80.", "??." },
        { "\xE2\x82 5", "?? 5" },
    };
    for (const auto& c : kCases) {
        char s[24] = {};
        std::strcpy(s, c.from);
        make_utf8(s);
        char want[24] = {};
        std::strcpy(want, c.to);
        EXPECT_TRUE(std::memcmp(s, want, sizeof(s)) == 0);  // and zeroes after it
    }
    char name[6];
    std::memcpy(name, "caf\xC3\xA9s", sizeof(name));  // not ended
    close_name(name);
    EXPECT_TRUE(std::memcmp(name, "caf\xC3\xA9", sizeof(name)) == 0);
    std::memcpy(name, "cafe\xC3\xA9", sizeof(name));  // the end falls within the accent
    close_name(name);
    EXPECT_TRUE(std::memcmp(name, "cafe\0", sizeof(name)) == 0);
}

int main() {
    test_text_is_made_utf8();
    test_migrate_from_pre_web_fields_preserved();
    test_migrate_from_pre_web_new_field_is_false();
    test_migrate_backlight_defaults_to_full_brightness();
    test_migrate_exact_size_ok();
    test_migrate_rejects_downgrade();
    test_migrate_zero_size_blob_all_zero();
    test_channel_record_and_sanitize();
    test_bars_keep_the_settings_of_their_place();
    test_cut_wire();
    test_sanitize_keeps_order_in_protocol_family();
    test_sanitize_clamps_clock_hz();
    test_dmx_modes_and_the_fixture_address();
    test_effect_sanitize();
    test_scene_parts_sanitize();
    test_scene_part_for();
    test_modes_and_names();
    test_scenes_pack();
    test_trigger_sanitize();
    test_across();
    test_scene_set_part();
    test_palettes();
    test_midi_links();
    test_fixtures_are_sorted_with_their_settings();
    test_profile_presets_and_sanitize();
    test_scene_index_remap();
    test_groups_sanitize();
    test_stage_plan();

    std::printf("PASS=%d FAIL=%d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
