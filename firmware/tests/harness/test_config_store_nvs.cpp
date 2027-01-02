// config_store.cpp — the real NVS load/save/migration paths against the
// in-memory NVS shim. Every case starts from wiped flash and a fresh init()
// ("a reboot"): init() reloads every cached struct from NVS.

#include <chrono>
#include <cstring>

#include "config_store.h"
#include "harness.h"
#include "mbedtls/sha256.h"
#include "shim_control.h"

using namespace pixfrog::config;

namespace {

constexpr const char* kNs = "pixfrog";

void fresh_boot() {
    shim::nvs_wipe();
    init();
}

template <typename T> T load_raw(const char* key) {
    T t{};
    const auto raw = shim::nvs_raw(kNs, key);
    std::memcpy(&t, raw.data(), raw.size() < sizeof(T) ? raw.size() : sizeof(T));
    return t;
}

}  // namespace

TEST(sha256_shim_matches_fips_vectors) {
    auto hex = [](const char* in) {
        mbedtls_sha256_context c;
        mbedtls_sha256_init(&c);
        mbedtls_sha256_starts(&c, 0);
        mbedtls_sha256_update(&c, reinterpret_cast<const unsigned char*>(in), std::strlen(in));
        unsigned char d[32];
        mbedtls_sha256_finish(&c, d);
        static char s[65];
        for (int i = 0; i < 32; ++i)
            std::snprintf(s + 2 * i, 3, "%02x", d[i]);
        return s;
    };
    EXPECT_STREQ(hex("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    EXPECT_STREQ(hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
                 "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

TEST(fresh_flash_gets_defaults_persisted) {
    fresh_boot();
    EXPECT_TRUE(is_persistence_ok());
    EXPECT_TRUE(shim::nvs_has(kNs, "global"));
    for (char k : { '0', '7' })
        EXPECT_TRUE(shim::nvs_has(kNs, std::string("out") + k));
    EXPECT_FALSE(shim::nvs_has(kNs, "scenes"));  // the pre-bank key is not written any more
    EXPECT_EQ(get_global().refresh_rate_hz, kDefaultRefreshHz);
    EXPECT_EQ(num_scenes(), 8);
    EXPECT_EQ(num_effects(), 8);
    EXPECT_EQ(shim::nvs_raw(kNs, "scenes4").size(), scene_bank_bytes(8));
    EXPECT_EQ(shim::nvs_raw(kNs, "effects").size(), effect_bank_bytes(8));
    // Each default scene plays its own effect on every output.
    EXPECT_STREQ(get_scene(1).name, "Chase");
    EXPECT_EQ(scene_mask(get_scene(1)), 0xFF);
    EXPECT_EQ(get_scene(1).parts[0].effect, 1);
    EXPECT_EQ(get_effect(1).generator, kSceneFxChase);
    EXPECT_EQ(get_effect(1).num_colors, 2);
}

TEST(channel_survives_reboot_and_gaps_are_normalized) {
    fresh_boot();
    auto c           = get_channel(3);
    c.protocol       = pixfrog::led::Protocol::WS2815;
    c.universe_start = 42;
    set_one_fixture(c, 300);
    c.gaps[0] = { 200, 2 };
    c.gaps[1] = { 0, 1 };
    c.gaps[2] = { 201, 3 };  // overlaps the first → merged
    EXPECT_TRUE(set_channel(3, c));
    init();  // reboot
    const auto& r = get_channel(3);
    EXPECT_EQ(r.pixel_count, 295);  // of its 300 LEDs, five are dead
    EXPECT_EQ(r.universe_start, 42);
    EXPECT_EQ(r.gaps[0].pos, 0);
    EXPECT_EQ(r.gaps[1].pos, 200);
    EXPECT_EQ(r.gaps[1].len, 4);
    EXPECT_EQ(r.gaps[2].len, 0);
}

TEST(smaller_global_blob_migrates_and_is_resaved) {
    fresh_boot();
    GlobalConfig g = get_global();
    std::strcpy(g.short_name, "old-box");
    g.refresh_rate_hz = 30;
    // An older firmware stored a shorter struct: keep a prefix only.
    const size_t old_size = offsetof(GlobalConfig, web_enabled);
    shim::nvs_put_raw(kNs, "global", &g, old_size);
    init();
    EXPECT_STREQ(get_global().short_name, "old-box");
    EXPECT_EQ(get_global().refresh_rate_hz, 30);
    EXPECT_FALSE(get_global().web_enabled);  // new field: zero default
    EXPECT_EQ(shim::nvs_raw(kNs, "global").size(), sizeof(GlobalConfig));
}

// Fields appended after the blob was written read as zero; the header helpers
// must turn those zeros into the documented defaults, through the real load.
TEST(zero_filled_tails_read_as_defaults) {
    fresh_boot();
    const GlobalConfig g = get_global();
    shim::nvs_put_raw(kNs, "global", &g, offsetof(GlobalConfig, tft_brightness));
    ChannelConfig c = get_channel(2);
    c.protocol      = pixfrog::led::Protocol::WS2815;
    c.clock_hz      = 2'000'000;
    shim::nvs_put_raw(kNs, "out2", &c, offsetof(ChannelConfig, gamma_x10));
    init();
    EXPECT_EQ(tft_brightness_pct(get_global()), 100);
    EXPECT_EQ(get_channel(2).gamma_x10, 10);                             // linear
    EXPECT_EQ(get_channel(2).clock_hz, 2'000'000u);                      // what was there, kept
    EXPECT_EQ(get_channel(2).gaps[0].len, 0);                            // no gap
    EXPECT_EQ(fixture_count(get_channel(2).fixtures, kMaxFixtures), 1);  // one at least
    EXPECT_EQ(fixtures_end(get_channel(2)), kDefaultFixtureLeds);
}

// An output is stored with the fixtures it has, and their settings come back. The
// record of a firmware before them is not read, and goes.
TEST(an_output_is_stored_with_its_fixtures) {
    fresh_boot();
    auto c                   = get_channel(4);
    c.protocol               = pixfrog::led::Protocol::SK6812;
    c.fixtures[0]            = make_fixture(0, 60);
    c.fixtures[1]            = make_fixture(60, 60, true, 2);
    c.fixtures[1].brightness = 90;
    c.fixtures[1].wb[1]      = 0;
    c.fixtures[1].grouping   = 3;
    c.fixtures[1].white      = kWhiteAdd;
    EXPECT_TRUE(set_channel(4, c));
    EXPECT_EQ(shim::nvs_raw(kNs, "out4").size(), offsetof(ChannelConfig, fixtures) + 2 * 12);
    shim::nvs_put_raw(kNs, "ch4", &c, 100);
    init();
    EXPECT_TRUE(shim::nvs_raw(kNs, "ch4").empty());
    const ChannelConfig& now = get_channel(4);
    EXPECT_EQ(fixture_count(now.fixtures, kMaxFixtures), 2u);
    EXPECT_TRUE(std::memcmp(&now.fixtures[1], &c.fixtures[1], sizeof(Fixture)) == 0);
    EXPECT_EQ(now.pixel_count, 80);
}

// The length follows the fixtures, whatever a caller leaves in pixel_count.
TEST(an_output_is_as_long_as_its_fixtures) {
    fresh_boot();
    auto c        = get_channel(0);
    c.fixtures[0] = make_fixture(0, 20);
    c.fixtures[1] = make_fixture(30, 10, true, 3);
    c.gaps[0]     = { 5, 2 };
    c.pixel_count = 999;
    set_channel(0, c);
    EXPECT_EQ(get_channel(0).pixel_count, 28);  // those between the two are in none
    c.fixtures[1] = Fixture{};                  // shorter, and nothing comes back
    set_channel(0, c);
    EXPECT_EQ(get_channel(0).pixel_count, 18);
    EXPECT_EQ(fixture_count(get_channel(0).fixtures, kMaxFixtures), 1);
    c.fixtures[0] = Fixture{};  // none: the default one
    set_channel(0, c);
    EXPECT_EQ(fixtures_end(get_channel(0)), kDefaultFixtureLeds);
    c.fixtures[0] = make_fixture(1000, 100, true, 2);  // cut at the wire's last LED
    set_channel(0, c);
    EXPECT_EQ(fixtures_end(get_channel(0)), 1024);
    EXPECT_TRUE(get_channel(0).fixtures[0].reversed);
    c.fixtures[0] = make_fixture(0, 4);
    c.gaps[0]     = { 0, 8 };  // every LED dead leaves nothing to drive: the list goes
    set_channel(0, c);
    EXPECT_EQ(get_channel(0).pixel_count, 4);
    EXPECT_EQ(get_channel(0).gaps[0].len, 0);
}

// A DMX512 port of a box whose V2 shield is gone loads off, the rest as it was.
TEST(a_dmx512_port_loads_as_off_without_the_v2_shield) {
    fresh_boot();
    ChannelConfig c = get_channel(4);
    c.protocol      = pixfrog::led::Protocol::DMX512;
    set_one_fixture(c, 512);
    shim::nvs_put_raw(kNs, "out4", &c, sizeof(c));
    init();
    EXPECT_TRUE(get_channel(4).protocol == pixfrog::led::Protocol::Off);
    EXPECT_EQ(get_channel(4).pixel_count, 512);  // the rest is kept
}

// What belongs to the V2 shield comes and goes with it: RibBit, and the cards of
// the RibBit lines.
TEST(ribbit_needs_the_v2_shield) {
    using pixfrog::led::Protocol;
    namespace ribbit = pixfrog::ribbit;
    set_shield(Shield::V1);
    fresh_boot();
    EXPECT_FALSE(shield_v2());
    EXPECT_TRUE(shim::nvs_raw(kNs, "shield").empty());  // a V1 leaves no trace
    ChannelConfig c = get_channel(2);
    c.protocol      = Protocol::RibBit;
    set_channel(2, c);
    EXPECT_TRUE(get_channel(2).protocol == Protocol::Off);
    ribbit::Line line{};
    line.count    = 2;
    line.cards[0] = { ribbit::kSupply, 0, 0, 6700, 0, {}, {} };
    line.cards[1] = { ribbit::kBar, 0x13, 120, 480, 0, { 1, 2, 3, 4, 5 }, {} };
    EXPECT_FALSE(set_line(2, line));
    EXPECT_EQ(get_line(2).count, 0);

    set_shield(Shield::V2);
    init();
    EXPECT_TRUE(shield_v2());
    set_channel(2, c);
    EXPECT_TRUE(get_channel(2).protocol == Protocol::RibBit);
    EXPECT_TRUE(set_line(2, line));
    EXPECT_FALSE(set_line(kNumChannels, line));
    EXPECT_EQ(get_line(kNumChannels).count, 0);
    EXPECT_TRUE(shim::nvs_raw(kNs, "line2").size() < 64);  // the cards there are, no more
    set_shield(Shield::V2);
    init();  // a reboot
    EXPECT_EQ(get_line(2).count, 2);
    EXPECT_EQ(get_line(2).cards[1].serial[4], 5);

    // The bus did not work at boot: the shield of the last one.
    set_shield(Shield::Unknown);
    init();
    EXPECT_TRUE(shield_v2());
    EXPECT_TRUE(get_channel(2).protocol == Protocol::RibBit);

    // On a V1, off; back on a V2, as it was.
    set_shield(Shield::V1);
    init();
    EXPECT_TRUE(get_channel(2).protocol == Protocol::Off);
    EXPECT_EQ(get_line(2).count, 0);
    set_shield(Shield::Unknown);
    init();
    EXPECT_FALSE(shield_v2());
    set_shield(Shield::V2);
    init();
    EXPECT_TRUE(get_channel(2).protocol == Protocol::RibBit);
    EXPECT_EQ(get_line(2).count, 2);

    reset_to_defaults();
    EXPECT_TRUE(shield_v2());  // the board is still there
    EXPECT_EQ(get_line(2).count, 0);
    EXPECT_TRUE(shim::nvs_raw(kNs, "line2").empty());
    set_shield(Shield::V1);
    fresh_boot();
}

// The fixtures of a line are its bars, whoever writes the output.
TEST(the_bars_of_a_line_are_its_fixtures) {
    using pixfrog::led::Protocol;
    namespace ribbit = pixfrog::ribbit;
    set_shield(Shield::V2);
    fresh_boot();
    const auto strip = [] {
        ChannelConfig c = get_channel(1);
        std::memset(c.fixtures, 0, sizeof(c.fixtures));
        c.fixtures[0] = make_fixture(0, 50);
        c.fixtures[1] = make_fixture(55, 50);
        c.gaps[0]     = { 50, 5 };
        return c;
    };
    ChannelConfig c = strip();
    c.protocol      = Protocol::RibBit;
    set_channel(1, c);  // nobody knows the bars yet: as it is written
    EXPECT_EQ(get_channel(1).pixel_count, 100);
    EXPECT_TRUE(refuse_fixtures(1, strip()) == nullptr);

    ribbit::Line line{};
    line.count    = 4;
    line.cards[0] = { ribbit::kSupply, 0, 0, 6700, 0, {}, {} };
    line.cards[1] = { ribbit::kBar, 0x13, 120, 480, 0, {}, {} };
    line.cards[2] = { ribbit::kBar, 0x13, 0, 480, 0, {}, {} };  // dark: no fixture
    line.cards[3] = { ribbit::kBar, 0x13, 60, 480, 0, {}, {} };
    set_line(1, line);
    set_channel(1, c);
    EXPECT_EQ(get_channel(1).pixel_count, 180);
    EXPECT_EQ(fixture_count(get_channel(1).fixtures, kMaxFixtures), 2u);
    EXPECT_EQ(get_channel(1).fixtures[1].pos, 120);
    EXPECT_EQ(pixfrog::led::gap_count(get_channel(1).gaps, pixfrog::led::kMaxPixelGaps), 0u);

    // By hand: the way round and the profile, nothing else.
    c             = get_channel(1);
    c.fixtures[1] = make_fixture(120, 60, true, 3);
    EXPECT_TRUE(refuse_fixtures(1, c) == nullptr);
    set_channel(1, c);
    EXPECT_TRUE(get_channel(1).fixtures[1].reversed);
    EXPECT_EQ(get_channel(1).fixtures[1].profile, 3);
    for (const Fixture& other : { make_fixture(120, 61), make_fixture(125, 60), Fixture{} }) {
        c.fixtures[1] = other;
        EXPECT_TRUE(refuse_fixtures(1, c) != nullptr);
    }
    c         = get_channel(1);
    c.gaps[0] = { 3, 1 };
    EXPECT_TRUE(refuse_fixtures(1, c) != nullptr);
    set_channel(1, c);  // a backup: the bars hold
    EXPECT_EQ(pixfrog::led::gap_count(get_channel(1).gaps, pixfrog::led::kMaxPixelGaps), 0u);

    // A strip again, then the line: its bars come back.
    c          = strip();
    c.protocol = Protocol::WS2815;
    EXPECT_TRUE(refuse_fixtures(1, c) == nullptr);
    set_channel(1, c);
    EXPECT_EQ(get_channel(1).pixel_count, 100);
    c.protocol = Protocol::RibBit;
    EXPECT_TRUE(refuse_fixtures(1, c) == nullptr);
    set_channel(1, c);
    EXPECT_EQ(get_channel(1).pixel_count, 180);
    set_shield(Shield::V1);
    fresh_boot();
}

TEST(larger_global_blob_is_rejected_for_defaults) {
    fresh_boot();
    std::vector<uint8_t> big(sizeof(GlobalConfig) + 16, 0xAB);
    shim::nvs_put_raw(kNs, "global", big.data(), big.size());
    init();
    EXPECT_EQ(get_global().refresh_rate_hz, kDefaultRefreshHz);
    EXPECT_EQ(shim::nvs_raw(kNs, "global").size(), sizeof(GlobalConfig));
}

TEST(out_of_range_refresh_falls_back_to_default) {
    fresh_boot();
    auto g            = load_raw<GlobalConfig>("global");
    g.refresh_rate_hz = 7;
    shim::nvs_put_raw(kNs, "global", &g, sizeof(g));
    init();
    EXPECT_EQ(get_global().refresh_rate_hz, kDefaultRefreshHz);
    EXPECT_EQ(load_raw<GlobalConfig>("global").refresh_rate_hz, kDefaultRefreshHz);
}

// Names an earlier firmware cut within an accent are whole again.
TEST(names_cut_within_a_character_are_repaired_on_load) {
    fresh_boot();
    auto g = load_raw<GlobalConfig>("global");
    std::strcpy(g.short_name, "Grand th\xC3\xA9\xC3\xA2tre \xC3");
    shim::nvs_put_raw(kNs, "global", &g, sizeof(g));
    auto fx = load_raw<EffectBank>("effects");
    std::strcpy(fx.effects[0].name, "For\xC3\xAAt enchant\xC3");
    shim::nvs_put_raw(kNs, "effects", &fx, shim::nvs_raw(kNs, "effects").size());
    init();
    EXPECT_STREQ(get_global().short_name, "Grand théâtre ");
    EXPECT_STREQ(get_effect(0).name, "Forêt enchant");
    EXPECT_STREQ(get_effect(1).name, fx.effects[1].name);
}

TEST(scene_blob_v1_migrates_through_the_real_load_path) {
    shim::nvs_wipe();
    uint8_t v1[kLegacyNumScenes * kSceneV1Size] = {};
    for (size_t i = 0; i < kLegacyNumScenes; ++i) {
        uint8_t* rec = v1 + i * kSceneV1Size;
        std::snprintf(reinterpret_cast<char*>(rec), kSceneNameMax, "v1-%u", unsigned(i));
        rec[16] = static_cast<uint8_t>(1u << i);           // mask
        rec[17] = i == 1 ? kSceneFxChase : kSceneFxSolid;  // effect
        rec[21] = 90;                                      // speed
    }
    shim::nvs_put_raw(kNs, "scenes", v1, sizeof(v1));
    init();
    EXPECT_EQ(num_scenes(), kLegacyNumScenes);
    EXPECT_EQ(num_effects(), kLegacyNumScenes);
    EXPECT_STREQ(get_scene(5).name, "v1-5");
    EXPECT_STREQ(get_effect(5).name, "v1-5");
    EXPECT_EQ(get_scene(5).num_parts, 1);
    EXPECT_EQ(get_scene(5).parts[0].mask, 0x20);
    EXPECT_EQ(get_scene(5).parts[0].effect, 5);
    EXPECT_EQ(get_effect(0).speed, 0);   // solid: strobe must not start
    EXPECT_EQ(get_effect(1).speed, 45);  // chase: same pace on the doubled scale
    // The old list stays as it was for a rolled-back firmware.
    const auto left = shim::nvs_raw(kNs, "scenes");
    EXPECT_EQ(left.size(), sizeof(v1));
    EXPECT_EQ(std::memcmp(left.data(), v1, sizeof(v1)), 0);
    EXPECT_EQ(shim::nvs_raw(kNs, "scenes4").size(), scene_bank_bytes(kLegacyNumScenes));
    EXPECT_EQ(shim::nvs_raw(kNs, "effects").size(), effect_bank_bytes(kLegacyNumScenes));
}

TEST(scene_blob_v2_and_garbage) {
    shim::nvs_wipe();
    SceneV3 v2[kLegacyNumScenes] = {};
    std::strcpy(v2[6].name, "v2-six");
    v2[6].num_colors   = 2;
    v2[6].channel_mask = 0xFF;
    shim::nvs_put_raw(kNs, "scenes", v2, sizeof(v2));
    init();
    EXPECT_EQ(num_scenes(), kLegacyNumScenes);
    EXPECT_STREQ(get_scene(6).name, "v2-six");
    EXPECT_EQ(effect_num_colors(get_effect(6)), 2);

    shim::nvs_wipe();
    const uint8_t junk[37] = { 5 };
    shim::nvs_put_raw(kNs, "scenes", junk, sizeof(junk));
    init();
    EXPECT_EQ(num_scenes(), 8);  // defaults
    EXPECT_STREQ(get_scene(0).name, "Warm white");
    EXPECT_STREQ(get_effect(0).name, "Warm white");
}

namespace {

// A v3 scene list as the previous firmware stored it: `count` scenes named
// "old-<i>", scene i a chase at speed 100 + i on output i.
std::vector<uint8_t> v3_blob(uint8_t count) {
    static SceneBankV3 bank;
    std::memset(&bank, 0, sizeof(bank));
    bank.count = count;
    for (size_t i = 0; i < count; ++i) {
        SceneV3& sc = bank.scenes[i];
        std::snprintf(sc.name, sizeof(sc.name), "old-%u", unsigned(i));
        sc.channel_mask = static_cast<uint8_t>(1u << (i % 8));
        sc.effect       = kSceneFxChase;
        sc.speed        = static_cast<uint8_t>(100 + i);
        sc.fixture_mode = kFixtureModeChain;
        sc.num_colors   = 1;
        sc.r            = static_cast<uint8_t>(i + 1);
    }
    const auto* p = reinterpret_cast<const uint8_t*>(&bank);
    return std::vector<uint8_t>(p, p + scene_bank_v3_bytes(count));
}

void put_v3(uint8_t count) {
    const auto blob = v3_blob(count);
    const uint8_t v = 3;
    shim::nvs_put_raw(kNs, "scenes", blob.data(), blob.size());
    shim::nvs_put_raw(kNs, "v_scenes", &v, 1);
}

}  // namespace

TEST(scene_blob_v3_becomes_effects_and_scenes_once) {
    shim::nvs_wipe();
    put_v3(12);
    init();
    EXPECT_EQ(num_scenes(), 12);
    EXPECT_EQ(num_effects(), 12);
    EXPECT_STREQ(get_scene(11).name, "old-11");
    EXPECT_EQ(get_scene(11).parts[0].mask, 0x08);
    EXPECT_EQ(get_scene(11).parts[0].effect, 11);
    EXPECT_EQ(get_scene(11).parts[0].fixture_mode, kFixtureModeChain);
    EXPECT_EQ(get_effect(11).generator, kSceneFxChase);
    EXPECT_EQ(get_effect(11).speed, 56);  // (111 + 1) / 2
    EXPECT_EQ(get_effect(11).colors[0][0], 12);
    // Rollback-safe: the v3 list and its version entry are left alone.
    EXPECT_TRUE(shim::nvs_raw(kNs, "scenes") == v3_blob(12));
    EXPECT_EQ(shim::nvs_raw(kNs, "v_scenes")[0], 3);

    // Converted once: an edit survives a reboot although the old list is
    // still there, and a list a rolled-back firmware rewrote is not re-read.
    auto e  = get_effect(11);
    e.speed = 7;
    EXPECT_TRUE(set_effect(11, e));
    EXPECT_TRUE(delete_scene(0));
    put_v3(3);
    init();
    EXPECT_EQ(num_scenes(), 11);
    EXPECT_EQ(num_effects(), 12);
    EXPECT_EQ(get_effect(11).speed, 7);
    EXPECT_STREQ(get_scene(0).name, "old-1");
}

// The scene list is written after the effect bank: flash holding only the
// bank is a conversion cut short, and it starts over from the old list.
TEST(a_conversion_cut_between_the_two_writes_starts_over) {
    shim::nvs_wipe();
    put_v3(4);
    init();
    Effect e = get_effect(2);
    std::strcpy(e.name, "half-written");
    set_effect(2, e);
    shim::nvs_erase_key(kNs, "scenes4");
    init();
    EXPECT_EQ(num_scenes(), 4);
    EXPECT_EQ(num_effects(), 4);
    EXPECT_STREQ(get_effect(2).name, "old-2");
    EXPECT_TRUE(shim::nvs_has(kNs, "scenes4"));
}

TEST(unreadable_banks_fall_back_without_touching_the_rest) {
    // A scene list whose size disagrees with its count: defaults (no old list).
    fresh_boot();
    auto raw = shim::nvs_raw(kNs, "scenes4");
    raw.push_back(0);
    shim::nvs_put_raw(kNs, "scenes4", raw.data(), raw.size());
    Effect e = get_effect(0);
    std::strcpy(e.name, "edited");
    set_effect(0, e);
    init();
    EXPECT_EQ(num_scenes(), 8);
    EXPECT_STREQ(get_effect(0).name, "Warm white");
    EXPECT_EQ(shim::nvs_raw(kNs, "scenes4").size(), scene_bank_bytes(8));

    // The effect bank alone is gone: the scenes stay, and play black.
    shim::nvs_erase_key(kNs, "effects");
    init();
    EXPECT_EQ(num_scenes(), 8);
    EXPECT_EQ(num_effects(), 0);
    Effect out{};
    ScenePart part{};
    EXPECT_TRUE(copy_scene_part(1, 0, out, part));                         // the part is there
    EXPECT_EQ(out.colors[0][0] + out.colors[0][1] + out.colors[0][2], 0);  // its effect is not
    EXPECT_EQ(part.effect, 1);

    // A count past the capacity is not trusted either.
    fresh_boot();
    raw    = shim::nvs_raw(kNs, "effects");
    raw[0] = kMaxEffects + 1;
    shim::nvs_put_raw(kNs, "effects", raw.data(), raw.size());
    init();
    EXPECT_EQ(num_effects(), 0);
}

TEST(scene_list_edits_persist_and_remap_references) {
    fresh_boot();
    auto g           = get_global();
    g.boot_scene     = 3;  // scene index 2
    g.failsafe_scene = 5;
    g.failsafe_mode  = kFailsafeScene;
    set_global(g);

    EXPECT_EQ(add_scene(make_scene("extra", 0x03, 4)), 8);
    EXPECT_TRUE(move_scene(8, 0));  // everything shifts down by one
    EXPECT_EQ(get_global().boot_scene, 4);
    EXPECT_EQ(get_global().failsafe_scene, 6);
    EXPECT_TRUE(delete_scene(6));  // the failsafe scene goes
    EXPECT_EQ(get_global().failsafe_mode, kFailsafeBlackout);
    EXPECT_TRUE(delete_scene(3));  // the boot scene goes
    EXPECT_EQ(get_global().boot_scene, 0);

    init();  // reboot: all of it came from NVS
    EXPECT_EQ(num_scenes(), 7);
    EXPECT_STREQ(get_scene(0).name, "extra");
    EXPECT_EQ(get_scene(0).parts[0].mask, 0x03);
    EXPECT_EQ(get_scene(0).parts[0].effect, 4);
    EXPECT_EQ(get_global().boot_scene, 0);
    EXPECT_EQ(get_global().failsafe_mode, kFailsafeBlackout);
}

TEST(scene_list_capacity_and_bounds) {
    fresh_boot();
    Scene s{};
    while (num_scenes() < kMaxScenes)
        EXPECT_TRUE(add_scene(s) >= 0);
    EXPECT_EQ(add_scene(s), -1);
    EXPECT_FALSE(delete_scene(kMaxScenes));
    EXPECT_FALSE(move_scene(0, kMaxScenes));
    EXPECT_FALSE(set_scene(kMaxScenes, s));
    EXPECT_EQ(get_scene(99).num_parts, 0);  // blank, not an alias of scene 0

    static Scene many[kMaxScenes + 5];
    EXPECT_TRUE(replace_scenes(many, kMaxScenes + 5));
    EXPECT_EQ(num_scenes(), kMaxScenes);
    s           = make_scene("twice", 0x0F, 1);
    s.num_parts = 2;
    s.parts[1]  = { 0x1F, 2, 200, 0, {} };  // overlapping, no such group → sanitized on write
    EXPECT_TRUE(set_scene(0, s));
    EXPECT_EQ(get_scene(0).parts[1].mask, 0x10);
    EXPECT_EQ(get_scene(0).parts[1].fixture_mode, kFixtureModeEach);
}

TEST(effect_bank_edits_persist_and_the_scenes_follow) {
    fresh_boot();
    Effect e{};
    std::strcpy(e.name, "ninth");
    e.generator = 200;  // out of range → sanitized on write
    EXPECT_EQ(add_effect(e), 8);
    EXPECT_EQ(get_effect(8).generator, kSceneFxSolid);
    EXPECT_EQ(get_effect(8).num_colors, 1);
    EXPECT_FALSE(effect_in_use(8));
    EXPECT_TRUE(effect_in_use(3));

    // A scene of two parts on effects 2 and 8.
    Scene s     = make_scene("two", 0x0F, 2);
    s.num_parts = 2;
    s.parts[1]  = { 0xF0, 8, kFixtureModeChain, 0, {} };
    EXPECT_TRUE(set_scene(0, s));

    EXPECT_FALSE(delete_effect(8));  // in use: the scene would lose its look
    EXPECT_FALSE(delete_effect(40));
    EXPECT_TRUE(move_effect(8, 0));  // every other effect shifts down by one
    EXPECT_STREQ(get_effect(0).name, "ninth");
    EXPECT_EQ(get_scene(0).parts[0].effect, 3);
    EXPECT_EQ(get_scene(0).parts[1].effect, 0);
    EXPECT_EQ(get_scene(5).parts[0].effect, 6);
    EXPECT_TRUE(move_effect(0, 0));
    EXPECT_FALSE(move_effect(0, 99));
    EXPECT_FALSE(set_effect(99, e));

    // Effect 1 ("Warm white", once effect 0) is free now that scene 0 moved on.
    EXPECT_FALSE(effect_in_use(1));
    EXPECT_TRUE(delete_effect(1));
    EXPECT_EQ(num_effects(), 8);
    EXPECT_EQ(get_scene(0).parts[0].effect, 2);  // followed its effect down
    EXPECT_EQ(get_scene(0).parts[1].effect, 0);  // before the hole: unchanged
    EXPECT_STREQ(get_effect(get_scene(5).parts[0].effect).name, "Twinkle");

    // What an output plays, read as one.
    Effect out{};
    ScenePart part{};
    EXPECT_TRUE(copy_scene_part(0, 6, out, part));
    EXPECT_STREQ(out.name, "ninth");
    EXPECT_EQ(part.fixture_mode, kFixtureModeChain);
    EXPECT_TRUE(copy_scene_part(0, 1, out, part));
    EXPECT_STREQ(out.name, "Rainbow");
    EXPECT_EQ(part.fixture_mode, kFixtureModeEach);
    EXPECT_EQ(part.mask, 0x0F);
    EXPECT_FALSE(copy_scene_part(99, 0, out, part));  // no such scene: blanked
    EXPECT_EQ(out.name[0], 0);
    EXPECT_EQ(part.mask, 0);
    EXPECT_TRUE(copy_effect(0, out));
    EXPECT_STREQ(out.name, "ninth");
    EXPECT_FALSE(copy_effect(99, out));
    EXPECT_EQ(out.name[0], 0);
    EXPECT_EQ(get_effect(99).name[0], 0);  // blank, not an alias of effect 0

    init();  // reboot: all of it came from NVS
    EXPECT_EQ(num_effects(), 8);
    EXPECT_STREQ(get_effect(0).name, "ninth");
    EXPECT_EQ(get_scene(0).parts[0].effect, 2);

    while (num_effects() < kMaxEffects)
        EXPECT_TRUE(add_effect(e) >= 0);
    EXPECT_EQ(add_effect(e), -1);
    static Effect many[kMaxEffects + 3];
    EXPECT_TRUE(replace_effects(many, kMaxEffects + 3));
    EXPECT_EQ(num_effects(), kMaxEffects);
    EXPECT_TRUE(replace_effects(many, 2));
    EXPECT_EQ(shim::nvs_raw(kNs, "effects").size(), effect_bank_bytes(2));
}

TEST(palette_bank_edits_persist_and_the_scenes_follow) {
    fresh_boot();
    const size_t n = num_palettes();
    EXPECT_EQ(n, 16);  // the factory set
    EXPECT_STREQ(get_palette(0).name, "Red");
    EXPECT_EQ(palette_num_colors(get_palette(n - 1)), 4);

    Palette p{ "Mine", 2, { { 1, 2, 3 }, { 4, 5, 6 } }, {} };
    EXPECT_EQ(add_palette(p), static_cast<int>(n));
    p.num_colors = 200;  // sanitized on write
    EXPECT_TRUE(set_palette(n, p));
    EXPECT_EQ(get_palette(n).num_colors, kSceneColorsMax);
    p.num_colors = 2;
    EXPECT_TRUE(set_palette(n, p));
    EXPECT_FALSE(set_palette(99, p));

    Effect run{};
    run.num_colors = 3;
    run.generator  = kSceneFxChase;
    set_effect(2, run);
    Scene s            = make_scene("In colours", 0x0F, 2);
    s.parts[0].palette = static_cast<uint8_t>(n + 1);
    s.parts[1]         = { 0, 3, pack_scene_mode(kFixtureModeChain, false, 1), 1, {} };
    s.num_parts        = 2;
    EXPECT_TRUE(set_scene(0, s));
    EXPECT_TRUE(palette_in_use(n));
    EXPECT_TRUE(palette_in_use(0));
    EXPECT_FALSE(palette_in_use(1));
    EXPECT_FALSE(delete_palette(n));  // the scene would lose its colours

    // The scene's part, in its palette — or in the desk's pick of the banks.
    Effect out{};
    ScenePart part{};
    EXPECT_TRUE(copy_scene_part(0, 0, out, part));
    EXPECT_EQ(out.generator, kSceneFxChase);
    EXPECT_EQ(out.num_colors, 2);
    EXPECT_EQ(out.colors[1][2], 6);
    EXPECT_TRUE(copy_scene_part(0, 0, out, part, 1, -1));  // effect 1, still in its colours
    EXPECT_STREQ(out.name, get_effect(1).name);
    EXPECT_EQ(out.colors[0][0], 1);
    EXPECT_TRUE(copy_scene_part(0, 0, out, part, -1, 3));  // in palette 3
    EXPECT_EQ(out.num_colors, 1);
    EXPECT_EQ(out.colors[0][1], 255);
    EXPECT_TRUE(copy_scene_part(0, 0, out, part, 99, 99));  // past the banks: its own
    EXPECT_EQ(out.generator, kSceneFxChase);
    EXPECT_EQ(out.colors[0][0], 1);
    EXPECT_FALSE(copy_scene_part(0, 7, out, part, 1, 1));  // an output it leaves alone
    EXPECT_TRUE(copy_scene_look(0, 1, out, part));         // the part on that group
    EXPECT_EQ(scene_mode_of(part.fixture_mode), kFixtureModeChain);
    EXPECT_EQ(out.colors[0][0], 255);
    EXPECT_TRUE(copy_scene_look(0, 5, out, part));  // no part on it: the first one
    EXPECT_EQ(out.generator, kSceneFxChase);
    EXPECT_FALSE(copy_scene_look(99, 0, out, part));

    EXPECT_TRUE(move_palette(n, 0));  // the others shift down, the parts follow
    EXPECT_EQ(part_palette(get_scene(0).parts[0]), 0);
    EXPECT_EQ(part_palette(get_scene(0).parts[1]), 1);
    EXPECT_EQ(part_palette(get_scene(1).parts[0]), -1);  // none: still none
    EXPECT_TRUE(move_palette(0, 0));
    EXPECT_FALSE(move_palette(0, 99));
    EXPECT_TRUE(delete_palette(2));
    EXPECT_FALSE(delete_palette(99));
    EXPECT_EQ(part_palette(get_scene(0).parts[1]), 1);  // before the hole
    EXPECT_TRUE(move_palette(1, 4));
    EXPECT_EQ(part_palette(get_scene(0).parts[1]), 4);
    EXPECT_TRUE(delete_palette(2));
    EXPECT_EQ(part_palette(get_scene(0).parts[1]), 3);

    init();  // reboot: all of it came from NVS
    EXPECT_EQ(num_palettes(), n - 1);
    EXPECT_STREQ(get_palette(0).name, "Mine");
    EXPECT_EQ(part_palette(get_scene(0).parts[1]), 3);
    EXPECT_TRUE(copy_palette(0, p));
    EXPECT_EQ(p.colors[1][1], 5);
    EXPECT_FALSE(copy_palette(99, p));
    EXPECT_EQ(get_palette(99).name[0], 0);

    while (num_palettes() < kMaxPalettes)
        EXPECT_TRUE(add_palette(p) >= 0);
    EXPECT_EQ(add_palette(p), -1);
    static Palette many[kMaxPalettes + 3];
    EXPECT_TRUE(replace_palettes(many, kMaxPalettes + 3));
    EXPECT_EQ(num_palettes(), kMaxPalettes);
    EXPECT_TRUE(replace_palettes(many, 2));
    EXPECT_EQ(shim::nvs_raw(kNs, "palettes").size(), palette_bank_bytes(2));
    reset_to_defaults();
    EXPECT_EQ(num_palettes(), 16);
}

// A box from before the palettes: it gains the factory set, its scenes keep
// their look, and one that had a default group plays its first part there.
TEST(a_store_from_before_the_palettes_upgrades) {
    fresh_boot();
    auto raw = shim::nvs_raw(kNs, "scenes4");
    // Scene 2 as those firmwares wrote it: a group (+ 1) after the part count.
    raw[4 + sizeof(SceneRecord) + offsetof(SceneRecord, legacy_group)] = 3;
    shim::nvs_put_raw(kNs, "scenes4", raw.data(), raw.size());
    shim::nvs_erase_key(kNs, "palettes");
    init();
    EXPECT_EQ(num_palettes(), 16);
    EXPECT_EQ(shim::nvs_raw(kNs, "palettes").size(), palette_bank_bytes(16));
    EXPECT_EQ(part_palette(get_scene(0).parts[0]), -1);
    EXPECT_EQ(scene_mask(get_scene(0)), 0xFF);
    EXPECT_EQ(scene_mask(get_scene(1)), 0);
    EXPECT_EQ(scene_groups(get_scene(1)), 1u << 2);
    EXPECT_EQ(get_scene(1).parts[0].effect, 1);
}

namespace {
bool same(const Across& a, const Across& b) {
    return std::memcmp(&a, &b, sizeof(a)) == 0;
}
}  // namespace

// How the scenes cross the stage is kept beside their list, which stays the one
// an earlier firmware reads.
TEST(scenes_that_cross_the_stage_are_stored) {
    fresh_boot();
    EXPECT_FALSE(shim::nvs_has(kNs, "across"));
    const auto list = shim::nvs_raw(kNs, "scenes4");

    Scene sc           = get_scene(2);
    sc.parts[0].mask   = 0x0F;
    sc.parts[0].across = make_across(kAcrossSweep, 315);
    sc.parts[1]        = { 0xF0, 1, kFixtureModeEach, 0, {} };
    sc.parts[2]        = { 0, 2, pack_scene_mode(kFixtureModeEach, true, 5), 0,
                           make_across(kAcrossRadar, 90, 0, 255, true) };
    sc.num_parts       = 3;
    EXPECT_TRUE(set_scene(2, sc));
    Scene other           = get_scene(5);
    other.parts[0].across = make_across(kAcrossCircles, 0, 10, 200);
    EXPECT_TRUE(set_scene(5, other));
    EXPECT_EQ(shim::nvs_raw(kNs, "scenes4").size(), list.size());
    EXPECT_EQ(shim::nvs_raw(kNs, "across").size(), 1 + (4 + 2 * 4) + (4 + 4));
    init();
    EXPECT_TRUE(std::memcmp(&get_scene(2), &sc, sizeof(sc)) == 0);
    EXPECT_TRUE(std::memcmp(&get_scene(5), &other, sizeof(other)) == 0);
    EXPECT_EQ(across_shape(get_scene(1).parts[0].across), kAcrossOff);

    // They move with their scenes, and leave nothing behind.
    EXPECT_TRUE(move_scene(5, 0));
    EXPECT_TRUE(delete_scene(3));  // the first one, a place further
    init();
    EXPECT_TRUE(same(get_scene(0).parts[0].across, other.parts[0].across));
    for (size_t i = 1; i < num_scenes(); ++i)
        EXPECT_EQ(across_shape(get_scene(i).parts[0].across), kAcrossOff);
    other.parts[0].across = {};
    EXPECT_TRUE(set_scene(0, other));
    EXPECT_FALSE(shim::nvs_has(kNs, "across"));
}

// An earlier firmware, booted for a while, moves and edits the scenes without a
// thought for what it does not know: each finds its own again, but one that is
// no longer the same.
TEST(scenes_an_earlier_firmware_moved_cross_the_stage_again) {
    fresh_boot();
    const auto at = [](size_t i) { return make_across(kAcrossSweep, static_cast<int>(i) * 40); };
    for (size_t i = 1; i < 6; ++i) {
        Scene sc           = get_scene(i);
        sc.parts[0].across = at(i);
        EXPECT_TRUE(set_scene(i, sc));
    }
    auto bank = load_raw<SceneBankRecord>("scenes4");
    std::swap(bank.scenes[1], bank.scenes[4]);
    bank.scenes[2].parts[0][0] = 0x01;  // on output 1 only
    for (size_t i = 3; i + 1 < bank.count; ++i)
        bank.scenes[i] = bank.scenes[i + 1];
    --bank.count;
    shim::nvs_put_raw(kNs, "scenes4", &bank, scene_bank_bytes(bank.count));
    init();
    EXPECT_EQ(num_scenes(), 7);
    EXPECT_EQ(across_shape(get_scene(0).parts[0].across), kAcrossOff);
    EXPECT_TRUE(same(get_scene(1).parts[0].across, at(4)));
    EXPECT_EQ(across_shape(get_scene(2).parts[0].across), kAcrossOff);  // edited
    EXPECT_TRUE(same(get_scene(3).parts[0].across, at(1)));             // was 4th, then 3rd
    EXPECT_TRUE(same(get_scene(4).parts[0].across, at(5)));
    for (size_t i = 5; i < 7; ++i)
        EXPECT_EQ(across_shape(get_scene(i).parts[0].across), kAcrossOff);
}

TEST(every_scene_may_cross_the_stage_with_every_part) {
    fresh_boot();
    static SceneBank full;
    full.count = kMaxScenes;
    for (size_t i = 0; i < kMaxScenes; ++i) {
        // All alike but for how they cross it: the place tells them apart.
        Scene& sc    = full.scenes[i];
        sc           = make_scene("Same", 0x01, 0);
        sc.num_parts = kMaxSceneParts;
        for (size_t k = 0; k < kMaxSceneParts; ++k)
            sc.parts[k] = { static_cast<uint8_t>(1u << k), 0, kFixtureModeEach, 0,
                            make_across(static_cast<uint8_t>(1 + (i + k) % 3),
                                        static_cast<int>(i * 11 + k), static_cast<uint8_t>(i * 8),
                                        static_cast<uint8_t>(k * 32), (k & 1) != 0) };
    }
    EXPECT_TRUE(replace_scenes(full.scenes, full.count));
    EXPECT_EQ(shim::nvs_raw(kNs, "across").size(), kAcrossBytesMax);
    init();
    EXPECT_EQ(num_scenes(), kMaxScenes);
    for (size_t i = 0; i < kMaxScenes; ++i)
        EXPECT_TRUE(std::memcmp(&get_scene(i), &full.scenes[i], sizeof(Scene)) == 0);

    // Cut short anywhere, or anything else: what can be read is, nothing more.
    auto raw = shim::nvs_raw(kNs, "across");
    for (size_t n = 1; n < raw.size(); n += 7) {
        shim::nvs_put_raw(kNs, "across", raw.data(), n);
        init();
        EXPECT_EQ(num_scenes(), kMaxScenes);
        EXPECT_EQ(across_shape(get_scene(0).parts[0].across) != kAcrossOff, n >= 9);
        EXPECT_EQ(across_shape(get_scene(31).parts[7].across), kAcrossOff);
    }
    uint32_t seed = 1;
    for (int round = 0; round < 64; ++round) {
        for (size_t n = 1; n < raw.size(); ++n)
            raw[n] = static_cast<uint8_t>((seed = seed * 1664525u + 1013904223u) >> 24);
        shim::nvs_put_raw(kNs, "across", raw.data(), raw.size());
        init();
    }
    raw[0] = 2;  // a layout to come
    shim::nvs_put_raw(kNs, "across", raw.data(), raw.size());
    init();
    for (size_t i = 0; i < kMaxScenes; ++i)
        for (const ScenePart& p : get_scene(i).parts)
            EXPECT_EQ(across_shape(p.across), kAcrossOff);
}

TEST(fixture_profiles_default_persist_and_reset) {
    fresh_boot();
    EXPECT_EQ(get_profiles().count, 4);  // absent from flash: the presets
    EXPECT_STREQ(get_profiles().profiles[2].name, "RGB FX");

    ProfileBank b = get_profiles();
    b.count       = 5;
    std::strcpy(b.profiles[4].name, "Mine");
    b.profiles[4].count    = 2;
    b.profiles[4].slots[0] = profile_slot(FixFn::Dimmer, kProfileArgFine);
    b.profiles[4].slots[1] = profile_slot(FixFn::Bank, 0x7F);  // a stray arg: cleared on write
    EXPECT_TRUE(set_profiles(b));
    EXPECT_EQ(get_profiles().profiles[4].slots[1].arg, 0);
    EXPECT_EQ(shim::nvs_raw(kNs, "profiles").size(), sizeof(ProfileBank));

    // A fixture's profile index is part of its channel blob.
    auto c        = get_channel(3);
    c.fixtures[0] = make_fixture(30, 10, false, 4);
    c.fixtures[1] = make_fixture(0, 10, true, 2);
    set_channel(3, c);
    init();  // reboot
    EXPECT_EQ(get_profiles().count, 5);
    EXPECT_STREQ(get_profiles().profiles[4].name, "Mine");
    EXPECT_EQ(profile_footprint(get_profiles().profiles[4]), 3);
    EXPECT_EQ(get_channel(3).fixtures[0].profile, 2);  // sorted by position
    EXPECT_EQ(get_channel(3).fixtures[1].profile, 4);
    EXPECT_EQ(get_channel(3).fixtures[1].len, 10);

    reset_to_defaults();
    init();
    EXPECT_EQ(get_profiles().count, 4);
}

// A bank written before the Shutter was split: its "shutter" slots were the
// manual strobe, and they come back as such.
TEST(an_older_profile_bank_keeps_its_strobe) {
    fresh_boot();
    ProfileBank old          = default_profiles();
    old.format               = 0;
    old.profiles[0].count    = 2;
    old.profiles[0].slots[0] = profile_slot(FixFn::Dimmer);
    old.profiles[0].slots[1] = profile_slot(FixFn::Shutter);
    shim::nvs_put_raw(kNs, "profiles", &old, sizeof(old));
    init();  // reboot on the older record
    EXPECT_EQ(get_profiles().profiles[0].slots[1].fn, static_cast<uint8_t>(FixFn::Strobe));
    EXPECT_EQ(get_profiles().format, kProfileFormat);
    reset_to_defaults();
    init();
}

TEST(web_password_hash_and_check) {
    fresh_boot();
    EXPECT_FALSE(web_password_set());
    EXPECT_TRUE(set_web_password("s3cret"));
    EXPECT_TRUE(web_password_set());
    EXPECT_TRUE(check_web_password("s3cret"));
    EXPECT_FALSE(check_web_password("s3cre"));
    EXPECT_FALSE(check_web_password(""));
    init();  // reboot: hash + salt persisted
    EXPECT_TRUE(check_web_password("s3cret"));
    EXPECT_TRUE(set_web_password(""));  // clears
    EXPECT_FALSE(web_password_set());
}

TEST(nvs_init_failure_recovers_by_erasing) {
    shim::nvs_wipe();
    shim::nvs_fail_init(1);  // first init fails, erase + retry succeeds
    init();
    EXPECT_TRUE(is_persistence_ok());
    EXPECT_TRUE(shim::nvs_has(kNs, "global"));
}

TEST(nvs_unrecoverable_runs_on_ram_defaults) {
    shim::nvs_wipe();
    shim::nvs_fail_init(5);
    shim::nvs_fail_erase(5);
    init();
    EXPECT_FALSE(is_persistence_ok());
    EXPECT_EQ(get_global().refresh_rate_hz, kDefaultRefreshHz);
    auto c = get_channel(0);
    set_one_fixture(c, 77);
    EXPECT_FALSE(set_channel(0, c));            // not persisted…
    EXPECT_EQ(get_channel(0).pixel_count, 77);  // …but the cache follows
}

TEST(nvs_open_failure_recovers) {
    shim::nvs_wipe();
    shim::nvs_fail_open(1);
    init();
    EXPECT_TRUE(is_persistence_ok());
}

TEST(rollback_record_roundtrip_survives_factory_reset) {
    fresh_boot();
    RollbackRecord r{};
    EXPECT_FALSE(get_rollback(r));
    std::strcpy(r.rejected_version, "v9.9.9");
    std::strcpy(r.rejected_slot, "ota_1");
    r.reset_reason = 4;
    EXPECT_TRUE(set_rollback(r));
    reset_to_defaults();
    RollbackRecord back{};
    EXPECT_TRUE(get_rollback(back));
    EXPECT_STREQ(back.rejected_version, "v9.9.9");
    EXPECT_EQ(back.reset_reason, 4);
}

TEST(factory_reset_restores_defaults_in_nvs) {
    fresh_boot();
    auto c = get_channel(1);
    set_one_fixture(c, 999);
    set_channel(1, c);
    add_scene(Scene{});
    add_effect(Effect{});
    const uint8_t old[1] = { 0 };  // an empty pre-bank scene list left behind
    shim::nvs_put_raw(kNs, "scenes", old, sizeof(old));
    reset_to_defaults();
    EXPECT_FALSE(shim::nvs_has(kNs, "scenes"));
    init();
    EXPECT_TRUE(get_channel(1).pixel_count != 999);
    EXPECT_EQ(num_scenes(), 8);
    EXPECT_EQ(num_effects(), 8);
}

TEST(ip_fallback_ids_and_the_artnet_address) {
    EXPECT_EQ(ip_fallback_from_id("linklocal"), kIpFallbackLinkLocal);
    EXPECT_EQ(ip_fallback_from_id("artnet"), kIpFallbackArtnet);
    EXPECT_EQ(ip_fallback_from_id("dhcp"), -1);
    EXPECT_STREQ(ip_fallback_id(kIpFallbackArtnet), "artnet");
    EXPECT_STREQ(ip_fallback_id(7), "linklocal");
    const uint8_t mac[6] = { 0x30, 0xED, 0xA0, 0xEA, 0x7A, 0x6F };
    EXPECT_EQ(artnet_fallback_ip(mac), 0x02EA7A6Fu);  // the bench board: 2.234.122.111
    const uint8_t zero[6] = {}, ones[6] = { 0, 0, 0, 0xFF, 0xFF, 0xFF };
    EXPECT_EQ(artnet_fallback_ip(zero), 0x02000001u);  // never the /8 network
    EXPECT_EQ(artnet_fallback_ip(ones), 0x02FFFFFEu);  // nor its broadcast
    EXPECT_TRUE(is_link_local(0xA9FE0001));
    EXPECT_FALSE(is_link_local(0xA9FF0001));
    // An out-of-range stored value reads back as link-local.
    auto g        = get_global();
    g.ip_fallback = 9;
    set_global(g);
    init();
    EXPECT_EQ(get_global().ip_fallback, kIpFallbackLinkLocal);
}

TEST(copy_scene_and_the_config_lock) {
    Scene sc{};
    EXPECT_TRUE(copy_scene(0, sc));
    EXPECT_STREQ(sc.name, get_scene(0).name);
    Scene past{};
    std::strcpy(past.name, "x");
    EXPECT_FALSE(copy_scene(num_scenes(), past));  // past the end: blanked
    EXPECT_EQ(past.name[0], 0);
    {
        // A caller's read-modify-write holds the lock across the setter (the
        // lock is recursive); an unbalanced unlock would abort the shim.
        ScopedLock lock;
        auto g           = get_global();
        g.home_timeout_s = 42;
        EXPECT_TRUE(set_global(g));
        ScopedLock nested;
        EXPECT_TRUE(move_scene(0, 1));
        EXPECT_TRUE(move_scene(1, 0));
    }
    EXPECT_EQ(get_global().home_timeout_s, 42);
}

// A blob in its first layout records no version, and one an earlier firmware
// recorded goes at the next save: it makes room in a small partition. One
// written by a newer firmware (a downgrade) is not misread — defaults instead.
TEST(blobs_record_their_layout_version) {
    for (const char* k :
         { "v_global", "v_out0", "v_out7", "v_effects", "v_scenes4", "v_control", "v_playlist" })
        EXPECT_FALSE(shim::nvs_has("pixfrog", k));
    const uint8_t first = 1, newer = 9;
    auto c = get_channel(2);
    set_one_fixture(c, 77);
    set_channel(2, c);
    shim::nvs_put_raw("pixfrog", "v_out2", &first, 1);
    init();
    EXPECT_EQ(get_channel(2).pixel_count, 77);  // as an earlier firmware left it
    set_channel(2, c);
    EXPECT_FALSE(shim::nvs_has("pixfrog", "v_out2"));
    shim::nvs_put_raw("pixfrog", "v_out2", &newer, 1);
    init();
    EXPECT_TRUE(get_channel(2).pixel_count != 77);     // not read: a future layout
    EXPECT_FALSE(shim::nvs_has("pixfrog", "v_out2"));  // rewritten by this firmware
}

namespace {
std::string hex(const uint8_t* b, size_t n) {
    static const char* d = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < n; ++i) {
        out += d[b[i] >> 4];
        out += d[b[i] & 15];
    }
    return out;
}
}  // namespace

TEST(pbkdf2_sha256_matches_the_published_vectors) {
    uint8_t out[32];
    const auto* pw   = reinterpret_cast<const uint8_t*>("password");
    const auto* salt = reinterpret_cast<const uint8_t*>("salt");
    pbkdf2_sha256(pw, 8, salt, 4, 1, out);
    EXPECT_TRUE(hex(out, 32) == "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b");
    pbkdf2_sha256(pw, 8, salt, 4, 4096, out);
    EXPECT_TRUE(hex(out, 32) == "c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a");
}

// A password set by an older firmware (single SHA-256) still logs in, and the
// login upgrades it to the KDF.
TEST(a_legacy_password_hash_is_upgraded_on_login) {
    EXPECT_TRUE(set_web_password("régie"));
    EXPECT_EQ(get_global().web_auth_kdf, kWebAuthPbkdf2);
    EXPECT_TRUE(check_web_password("régie"));
    EXPECT_FALSE(check_web_password("regie"));
    auto g         = get_global();
    const char* pw = "lumière";
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    mbedtls_sha256_update(&ctx, g.web_auth_salt, 8);
    mbedtls_sha256_update(&ctx, reinterpret_cast<const unsigned char*>(pw), std::strlen(pw));
    mbedtls_sha256_finish(&ctx, g.web_auth_hash);
    mbedtls_sha256_free(&ctx);
    g.web_auth_kdf = kWebAuthSha256;  // as stored before the KDF
    set_global(g);
    EXPECT_FALSE(check_web_password("lumiere"));
    EXPECT_EQ(get_global().web_auth_kdf, kWebAuthSha256);  // a wrong one upgrades nothing
    EXPECT_TRUE(check_web_password(pw));
    EXPECT_EQ(get_global().web_auth_kdf, kWebAuthPbkdf2);  // re-hashed
    EXPECT_TRUE(check_web_password(pw));
    EXPECT_TRUE(set_web_password(""));
    EXPECT_FALSE(web_password_set());
}

// Basic auth re-sends the password on every request: the accepted one is
// remembered so the KDF runs once, and any change of the stored hash (new
// password, restored backup, clear) drops that memory.
TEST(an_accepted_password_skips_the_kdf_until_the_hash_changes) {
    using clk = std::chrono::steady_clock;
    EXPECT_TRUE(set_web_password("régie"));
    const auto t0 = clk::now();
    EXPECT_TRUE(check_web_password("régie"));  // full KDF
    const auto t1 = clk::now();
    for (int i = 0; i < 10; ++i)
        EXPECT_TRUE(check_web_password("régie"));  // remembered
    const auto t2 = clk::now();
    EXPECT_TRUE((t2 - t1) < (t1 - t0));  // ten hits cost less than one KDF
    EXPECT_FALSE(check_web_password("regie"));

    const GlobalConfig before = get_global();
    EXPECT_TRUE(set_web_password("lumière"));
    EXPECT_FALSE(check_web_password("régie"));
    EXPECT_TRUE(check_web_password("lumière"));
    set_global(before);  // a backup restore brings the old hash back
    EXPECT_FALSE(check_web_password("lumière"));
    EXPECT_TRUE(check_web_password("régie"));
    EXPECT_TRUE(set_web_password(""));
    EXPECT_TRUE(check_web_password("anything"));  // auth off
}

int main(int argc, char** argv) {
    return harness::run_all(argc, argv);
}

// ── DMX control universe + scene fade ───────────────────────────────────────

TEST(control_defaults_off_and_round_trip_through_nvs) {
    fresh_boot();
    const ControlConfig& d = get_control();
    EXPECT_EQ(d.enabled, 0);  // an upgrade changes nothing until switched on
    EXPECT_EQ(d.universe, kDefaultControlUniverse);
    EXPECT_EQ(d.count, 5);
    EXPECT_TRUE(shim::nvs_has(kNs, "control"));

    ControlConfig c = d;
    c.enabled       = 1;
    c.universe      = 321;
    c.address       = 40;
    control_apply_preset(c, ControlPreset::Full);
    c.slots[4] = control_slot(CtlFn::Scene, 0x0F);
    EXPECT_TRUE(set_control(c));
    init();  // reboot
    EXPECT_EQ(get_control().enabled, 1);
    EXPECT_EQ(get_control().universe, 321);
    EXPECT_EQ(get_control().address, 40);
    EXPECT_EQ(get_control().count, 15);
    EXPECT_EQ(get_control().slots[4].mask, 0x0F);
}

TEST(corrupt_control_blob_is_sanitized_on_load) {
    fresh_boot();
    ControlConfig c = default_control();
    c.count         = 200;
    c.address       = 999;
    c.slots[0].fn   = 77;
    shim::nvs_put_raw(kNs, "control", &c, sizeof(c));
    init();
    EXPECT_EQ(get_control().count, kMaxControlSlots);
    EXPECT_EQ(get_control().address, 1);
    EXPECT_TRUE(get_control().slots[0].fn == static_cast<uint8_t>(CtlFn::None));
}

TEST(scene_fade_is_a_zero_filled_global_tail) {
    fresh_boot();
    GlobalConfig g = get_global();
    shim::nvs_put_raw(kNs, "global", &g, offsetof(GlobalConfig, scene_fade_ms));
    init();
    EXPECT_EQ(get_global().scene_fade_ms, 0);  // instant, as before fades
    g               = get_global();
    g.scene_fade_ms = 60000;  // out of range from a bad writer
    shim::nvs_put_raw(kNs, "global", &g, sizeof(g));
    init();
    EXPECT_EQ(get_global().scene_fade_ms, kMaxSceneFadeMs);
}

// The lists that rarely fill up take the flash of what they hold.
TEST(groups_and_the_stage_plan_are_stored_to_their_last_item) {
    fresh_boot();
    static GroupsConfig g;
    g       = GroupsConfig{};
    g.count = 2;
    std::strcpy(g.groups[1].name, "Bars");
    g.groups[1].count      = 1;
    g.groups[1].members[0] = { 3, 4 };
    EXPECT_TRUE(set_groups(g));
    EXPECT_EQ(shim::nvs_raw(kNs, "groups").size(),
              offsetof(GroupsConfig, groups) + 2 * sizeof(FixtureGroup));
    static StageConfig s;
    s = StageConfig{};
    StageItem it{};
    it.output       = 3;
    it.fixture      = 4;
    it.shape        = kStageRing;
    it.count        = 2;
    it.points[1][1] = -48;
    EXPECT_TRUE(stage_add(s, it));
    EXPECT_TRUE(set_stage(s));
    EXPECT_EQ(shim::nvs_raw(kNs, "stage").size(), offsetof(StageConfig, data) + 13);
    init();  // reboot
    EXPECT_EQ(get_groups().count, 2);
    EXPECT_STREQ(get_groups().groups[1].name, "Bars");
    EXPECT_EQ(get_groups().groups[1].members[0].fixture, 4);
    EXPECT_EQ(get_groups().groups[2].count, 0);
    EXPECT_EQ(get_stage().bytes, 13);
    EXPECT_EQ(stage_read(get_stage(), 0, it), 13u);
    EXPECT_EQ(it.points[1][1], -48);

    // A whole blob, as before, reads the same; a damaged plan is an empty one.
    shim::nvs_put_raw(kNs, "groups", &g, sizeof(g));
    std::memset(s.data, 0xFF, 13);
    shim::nvs_put_raw(kNs, "stage", &s, offsetof(StageConfig, data) + 13);
    init();
    EXPECT_EQ(get_groups().count, 2);
    EXPECT_EQ(get_stage().bytes, 0);

    reset_to_defaults();
    EXPECT_EQ(get_groups().count, 0);
    EXPECT_EQ(shim::nvs_raw(kNs, "stage").size(), offsetof(StageConfig, data));
}

// The MIDI map: kept to its last link; a pad stays on its scene, its effect or
// its palette when the list is edited, and goes with it when it is deleted.
TEST(the_midi_map_follows_what_it_points_at) {
    fresh_boot();
    EXPECT_EQ(get_midi().count, 0);
    const auto on = [](MidiDo d, uint8_t arg) {
        return MidiLink{ static_cast<uint8_t>(static_cast<uint8_t>(MidiFrom::Note) << 4 | 9), arg,
                         static_cast<uint8_t>(d), arg };
    };
    const auto key = [](uint8_t number, MidiDo d, uint8_t arg) {
        return MidiLink{ static_cast<uint8_t>(static_cast<uint8_t>(MidiFrom::Key) << 4), number,
                         static_cast<uint8_t>(static_cast<uint8_t>(d) | kMidiHeld), arg };
    };
    MidiMap m{};
    EXPECT_TRUE(midi_add(m, on(MidiDo::Scene, 1)));
    EXPECT_TRUE(midi_add(m, on(MidiDo::Scene, 2)));
    EXPECT_TRUE(midi_add(m, key(30, MidiDo::Scene, 3)));
    EXPECT_TRUE(midi_add(m, key(31, MidiDo::Effect, 2)));
    EXPECT_TRUE(midi_add(m, key(32, MidiDo::Effect, kSteadyEffect)));
    EXPECT_TRUE(midi_add(m, key(33, MidiDo::Palette, 12)));
    EXPECT_TRUE(midi_add(m, key(34, MidiDo::Palette, kMidiAll)));
    EXPECT_TRUE(midi_add(m, key(35, MidiDo::Level, 2)));
    EXPECT_FALSE(midi_add(m, key(35, MidiDo::Level, 3)));  // that key has its job
    EXPECT_TRUE(set_midi(m));
    EXPECT_EQ(shim::nvs_raw(kNs, "midi").size(), offsetof(MidiMap, links) + 8 * sizeof(MidiLink));

    EXPECT_TRUE(move_scene(3, 0));    // 3 comes first, 1 and 2 go down one
    EXPECT_TRUE(delete_scene(2));     // what was 1
    EXPECT_TRUE(move_effect(2, 5));   // the steady look is no index
    EXPECT_TRUE(delete_palette(11));  // the one before: 12 becomes 11
    EXPECT_TRUE(move_palette(11, 4));
    init();  // reboot: the edits kept the stored map up to date
    const MidiMap& r = get_midi();
    EXPECT_EQ(r.count, 7);
    EXPECT_EQ(r.links[0].number, 2);
    EXPECT_EQ(r.links[0].arg, 2);  // scene 2, moved to 3, then up again
    EXPECT_EQ(r.links[1].arg, 0);
    EXPECT_EQ(r.links[1].does, static_cast<uint8_t>(MidiDo::Scene) | kMidiHeld);
    EXPECT_EQ(r.links[2].arg, 5);
    EXPECT_EQ(r.links[3].arg, kSteadyEffect);
    EXPECT_EQ(r.links[4].arg, 4);
    EXPECT_EQ(r.links[5].arg, kMidiAll);
    EXPECT_EQ(r.links[6].arg, 2);  // an output is no list item
    EXPECT_EQ(r.links[7].does, 0);

    // An edit that moves no link leaves the stored map alone.
    shim::nvs_put_raw(kNs, "midi", "gone", 4);
    EXPECT_TRUE(move_scene(4, 5));
    EXPECT_EQ(shim::nvs_raw(kNs, "midi").size(), 4u);
    reset_to_defaults();
    EXPECT_EQ(get_midi().count, 0);
    EXPECT_EQ(shim::nvs_raw(kNs, "midi").size(), offsetof(MidiMap, links));
}

TEST(a_damaged_midi_map_keeps_its_good_links) {
    fresh_boot();
    MidiMap m{};
    m.count = 200;  // more than there are
    for (MidiLink& l : m.links)
        l = { 0x00, 36, 0x01, 3 };
    m.links[0]   = { 0x00, 36, 0x01, 29 };  // note 36: the last scene. The next ones: note 36 again
    m.links[2]   = { 0x00, 128, 0x01, 3 };  // no such note
    m.links[3]   = { 0x00, 37, 0x01, 30 };  // no such scene
    m.links[4]   = { 0x00, 38, 0x01, 0xFF };      // a scene has no "own"
    m.links[5]   = { 0x21, 1, 0x04, 0xFF };       // a bend has no number
    m.links[6]   = { 0x31, 1, 0x04, 0xFF };       // an APC mini has no channel
    m.links[7]   = { 0x50, 1, 0x04, 0xFF };       // no such kind of control
    m.links[8]   = { 0x10, 7, 0x7E, 0 };          // no such action
    m.links[9]   = { 0x10, 8, 0x0A, 1 };          // a speed takes no argument
    m.links[10]  = { 0x2F, 0, 0x04, 0xFF };       // the bend of channel 16: everything's level
    m.links[127] = { 0x40, 5, 0x80 | 0x06, 23 };  // key B: group 16 dark while held
    shim::nvs_put_raw(kNs, "midi", &m, sizeof(m));
    init();
    const MidiMap& r = get_midi();
    EXPECT_EQ(r.count, 3);
    EXPECT_EQ(r.links[0].arg, 29);
    EXPECT_EQ(r.links[1].from, 0x2F);
    EXPECT_EQ(r.links[2].arg, 23);
    EXPECT_EQ(r.links[3].from, 0);
}

TEST(factory_reset_restores_the_control_default) {
    fresh_boot();
    ControlConfig c = get_control();
    c.enabled       = 1;
    set_control(c);
    reset_to_defaults();
    EXPECT_EQ(get_control().enabled, 0);
    init();
    EXPECT_EQ(get_control().enabled, 0);
}

TEST(nvs_reinit_failure_after_erase_runs_on_defaults) {
    shim::nvs_wipe();
    shim::nvs_fail_init(2);  // init fails, erase works, the re-init fails too
    init();
    EXPECT_FALSE(is_persistence_ok());
    shim::nvs_fail_open(2);  // namespace unopenable, even after the hard reset
    init();
    EXPECT_FALSE(is_persistence_ok());
    fresh_boot();
    EXPECT_TRUE(is_persistence_ok());
}
