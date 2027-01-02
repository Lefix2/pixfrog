// osc.cpp + osc_commands.cpp — the real receive loop and what its addresses do,
// from the datagram to the pixels (real dmx_manager and config_store under it).
// Outputs 1-3 are drawn, a fixture of 60 LEDs each; group "Front Wash" is the first
// two, "Back" the third. The effect has four colours, one a stripe of 12 LEDs:
// stripe k of a fixture shows colour k.

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "esp_timer.h"

#include "config_store.h"
#include "dmx_logic.h"
#include "dmx_manager.h"
#include "fakes/modules_fake.h"
#include "harness.h"
#include "osc.h"
#include "shim_control.h"

using namespace pixfrog;
using Bytes = std::vector<uint8_t>;

namespace {

constexpr size_t kOutputs     = 3;
constexpr size_t kPixels      = 60;
constexpr size_t kBar         = 12;
constexpr uint32_t kColour[4] = { 0xC80000, 0x00B400, 0x000096, 0x646464 };

// ── Datagrams ───────────────────────────────────────────────────────────────

void put(Bytes& p, const std::string& s) {
    p.insert(p.end(), s.begin(), s.end());
    do
        p.push_back(0);
    while (p.size() % 4);
}
void put32(Bytes& p, uint32_t v) {
    for (int shift = 24; shift >= 0; shift -= 8)
        p.push_back(static_cast<uint8_t>(v >> shift));
}
// An argument: an int, a float, a text, or a colour (rgb + alpha).
struct A {
    char type;
    uint32_t word = 0;
    std::string text;
    A(int v) : type('i'), word(static_cast<uint32_t>(v)) {}
    A(double v) : type('f') {
        const auto f = static_cast<float>(v);
        std::memcpy(&word, &f, sizeof(word));
    }
    A(const char* s) : type('s'), text(s) {}
    A(char t, uint32_t w) : type(t), word(w) {}
};
A rgb(uint32_t c) {
    return A('r', c << 8 | 0xFF);
}
const A kNil{ 'N', 0u };
Bytes message(const std::string& address, const std::vector<A>& args) {
    Bytes p;
    put(p, address);
    std::string types = ",";
    for (const A& a : args)
        types += a.type;
    put(p, types);
    for (const A& a : args) {
        if (a.type == 's')
            put(p, a.text);
        else if (a.type != 'N')
            put32(p, a.word);
    }
    return p;
}
// Sends it; whether the box did all of it.
bool say(const std::string& address, const std::vector<A>& args = {}) {
    const auto before = osc::counts();
    const Bytes p     = message(address, args);
    osc::receive(p.data(), p.size());
    const auto after = osc::counts();
    return after.refused == before.refused && after.messages == before.messages + 1;
}

// ── The box ─────────────────────────────────────────────────────────────────

void frame() {
    dmx::swap_universes();
    dmx::update_show_control();
    for (size_t ch = 0; ch < kOutputs; ++ch)
        dmx::decode_pixels_for_channel(ch);
    for (size_t ch = 0; ch < kOutputs; ++ch)
        dmx::swap_pixels(ch);
}
// What the first LED of stripe `bar` of output `ch` shows, a frame later.
uint32_t shows(size_t ch, size_t bar = 0) {
    frame();
    const uint8_t* p = dmx::pixel_front_buffer(ch) + bar * kBar * 3;
    return static_cast<uint32_t>(p[0]) << 16 | static_cast<uint32_t>(p[1]) << 8 | p[2];
}
// What plays on a place, and what is ridden there: everything, then the groups.
enum { kAll, kFront, kBack };
int plays(size_t row = kAll, size_t layer = 0) {
    return dmx::place_view(layer, row).scene;
}
dmx::EffectOverride ridden(size_t row = kAll, size_t layer = 0) {
    return dmx::place_view(layer, row).ride;
}

config::Effect effect(const char* name, uint8_t generator, uint8_t colors) {
    config::Effect e{};
    std::strcpy(e.name, name);
    e.generator  = generator;
    e.num_colors = colors;
    e.param      = kBar;
    for (size_t k = 0; k < 4; ++k)
        for (size_t j = 0; j < 3; ++j)
            e.colors[k][j] = static_cast<uint8_t>(kColour[k] >> (16 - 8 * j));
    return e;
}

void setup() {
    static bool once = false;
    if (!once) {
        shim::nvs_wipe();
        config::init();
        dmx::init();
        once = true;
    }
    shim::net_reset();
    shim::tasks_forget();
    fake::reset_modules();
    auto g          = config::get_global();
    g.failsafe_mode = config::kFailsafeHold;
    g.scene_fade_ms = 0;
    g.priority      = 0;
    g.osc_port      = 0;
    config::set_global(g);
    for (size_t ch = 0; ch < config::kNumChannels; ++ch) {
        auto c        = config::get_channel(ch);
        c.protocol    = ch < kOutputs ? led::Protocol::WS2815 : led::Protocol::Off;
        c.color_order = led::ColorOrder::RGB;
        config::set_one_fixture(c, kPixels);
        c.universe_start = static_cast<uint16_t>(1 + ch);
        config::set_channel(ch, c);
        dmx::mark_channel_dirty(ch);
    }
    dmx::handle_pending_remaps();
    static config::GroupsConfig groups;
    groups       = config::GroupsConfig{};
    groups.count = 2;
    std::strcpy(groups.groups[0].name, "Front Wash");
    groups.groups[0].count      = 2;
    groups.groups[0].members[1] = { 1, 0 };
    std::strcpy(groups.groups[1].name, "Back");
    groups.groups[1].count      = 1;
    groups.groups[1].members[0] = { 2, 0 };
    config::set_groups(groups);
    const config::Effect effects[2] = { effect("Stripes", config::kSceneFxStripes, 4),
                                        effect("Plain", config::kSceneFxSolid, 1) };
    config::replace_effects(effects, 2);
    config::Palette palettes[2]{};
    std::strcpy(palettes[0].name, "Night");
    std::strcpy(palettes[1].name, "Ice Cold");
    palettes[0].num_colors = palettes[1].num_colors = 4;
    for (auto& c : palettes[1].colors)
        c[2] = 77;
    config::replace_palettes(palettes, 2);
    const config::Scene scenes[2] = { config::make_scene("Opening", 0),
                                      config::make_scene("Big Finish", 1) };
    config::replace_scenes(scenes, 2);
    config::Trigger triggers[2]{};
    std::strcpy(triggers[0].name, "Blinder");
    std::strcpy(triggers[1].name, "Front Hit");
    triggers[0].effect = triggers[1].effect = 1;
    triggers[1].groups                      = 1;
    config::replace_triggers(triggers, 2);
    config::set_control(config::default_control());
    dmx::mark_global_dirty();
    dmx::handle_pending_remaps();
    dmx::fade_set(-1);
    dmx::scene_stop();
    dmx::grand_set(dmx::kMasterFull);
    dmx::group_master_set(~0u, dmx::kMasterFull);
    dmx::blackout_set(false);
    dmx::group_blackout_set(~0u, false);
    dmx::strobe_set(0);
    dmx::group_strobe_set(~0u, 0);
    dmx::tempo_set(dmx::kTempoAsStored);
    dmx::freeze_set(false);
    shim::advance_ms(5000);
    frame();
}

}  // namespace

// ── Scenes ──────────────────────────────────────────────────────────────────

TEST(a_scene_starts_by_number_by_name_and_from_a_button) {
    EXPECT_TRUE(say("/pixfrog/scene", { 1 }));
    EXPECT_EQ(plays(), 0);
    EXPECT_EQ(shows(0, 2), kColour[2]);
    EXPECT_TRUE(say("/pixfrog/scene", { 2.0 }));  // a desk that sends floats only
    EXPECT_EQ(plays(), 1);
    EXPECT_TRUE(say("/pixfrog/scene", { "opening" }));
    EXPECT_EQ(plays(), 0);
    EXPECT_TRUE(say("/pixfrog/scene/2", { 1.0 }));
    EXPECT_EQ(plays(), 1);
    EXPECT_TRUE(say("/pixfrog/scene/1", { 0.0 }));  // the button let go
    EXPECT_EQ(plays(), 1);
    EXPECT_TRUE(say("/pixfrog/scene/opening"));
    EXPECT_EQ(plays(), 0);
    EXPECT_TRUE(say("/PixFrog/Scene/big_finish"));
    EXPECT_EQ(plays(), 1);
    EXPECT_TRUE(say("/pixfrog/scene/stop", { 0 }));
    EXPECT_EQ(plays(), 1);
    EXPECT_TRUE(say("/pixfrog/scene/stop", { 1 }));
    EXPECT_EQ(dmx::active_scene(), -1);
    say("/pixfrog/scene", { 1 });
    EXPECT_TRUE(say("/pixfrog/scene", { 0 }));  // number 0: none
    EXPECT_EQ(dmx::active_scene(), -1);
}

TEST(a_scene_goes_to_the_groups_named) {
    EXPECT_TRUE(say("/pixfrog/group/front_wash/scene", { 1 }));
    EXPECT_EQ(plays(kFront), 0);
    EXPECT_EQ(plays(), -1);
    EXPECT_EQ(shows(1, 1), kColour[1]);
    EXPECT_EQ(shows(2, 1), 0);
    EXPECT_TRUE(say("/pixfrog/group/[1-2]/scene/2"));
    EXPECT_EQ(plays(kFront), 1);
    EXPECT_EQ(plays(kBack), 1);
    EXPECT_TRUE(say("/pixfrog/group/1/scene", { "off" }));
    EXPECT_EQ(plays(kFront), -1);
    EXPECT_TRUE(say("/pixfrog/group/*/scene/stop"));
    EXPECT_EQ(dmx::active_scene(), -1);
}

// ── Colours ─────────────────────────────────────────────────────────────────

TEST(the_four_colours_of_a_playing_scene_follow_osc) {
    say("/pixfrog/scene", { 1 });
    for (size_t k = 0; k < 4; ++k)
        EXPECT_EQ(shows(0, k), kColour[k]);
    EXPECT_TRUE(say("/pixfrog/color/1", { rgb(0x102030) }));    // Resolume's type
    EXPECT_TRUE(say("/pixfrog/color/2", { 1.0, 0.0, 0.2 }));    // floats, 0 to 1
    EXPECT_TRUE(say("/pixfrog/color/3", { 12, 34, 56, 255 }));  // integers, 0 to 255
    EXPECT_TRUE(say("/pixfrog/color/4", { "#A0b0C0" }));
    EXPECT_EQ(shows(0, 0), 0x102030);
    EXPECT_EQ(shows(0, 1), 0xFF0033);
    EXPECT_EQ(shows(0, 2), 0x0C2238);
    EXPECT_EQ(shows(0, 3), 0xA0B0C0);
    EXPECT_EQ(plays(), 0);  // the scene goes on
    // A component at a time, as faders send them.
    EXPECT_TRUE(say("/pixfrog/color/1/g", { 1.0 }));
    EXPECT_TRUE(say("/pixfrog/color/1/blue", { 0 }));
    EXPECT_EQ(shows(0, 0), 0x10FF00);
    // Black is a colour here; "off" and nil give the scene's own back.
    EXPECT_TRUE(say("/pixfrog/color/2", { 0, 0, 0 }));
    EXPECT_EQ(shows(0, 1), 0);
    EXPECT_TRUE(say("/pixfrog/color/[1-2]", { "off" }));
    EXPECT_TRUE(say("/pixfrog/color/3", { kNil }));
    EXPECT_EQ(shows(0, 0), kColour[0]);
    EXPECT_EQ(shows(0, 1), kColour[1]);
    EXPECT_EQ(shows(0, 2), kColour[2]);
    EXPECT_EQ(shows(0, 3), 0xA0B0C0);
    EXPECT_TRUE(say("/pixfrog/release"));
    EXPECT_EQ(shows(0, 3), kColour[3]);
}

TEST(all_the_colours_in_one_message_and_in_one_place) {
    say("/pixfrog/scene", { 1 });
    EXPECT_TRUE(say("/pixfrog/colors", { rgb(0x010203), "#040506", rgb(0x070809), rgb(0x0A0B0C) }));
    EXPECT_EQ(shows(0, 0), 0x010203);
    EXPECT_EQ(shows(0, 3), 0x0A0B0C);
    EXPECT_TRUE(say("/pixfrog/colors", { "off" }));
    EXPECT_EQ(shows(0, 0), kColour[0]);
    EXPECT_TRUE(say("/pixfrog/group/back/color/1", { "#0000ff" }));
    EXPECT_EQ(shows(0, 0), kColour[0]);
    EXPECT_EQ(shows(2, 0), 0x0000FF);
    EXPECT_TRUE(say("/pixfrog/group/back/release", { 1 }));
    EXPECT_EQ(shows(2, 0), kColour[0]);
}

TEST(what_is_said_of_all_leaves_the_groups_their_own) {
    say("/pixfrog/scene", { 1 });
    say("/pixfrog/group/back/color/1", { "#0000ff" });
    EXPECT_TRUE(say("/pixfrog/all/color/1", { "#00ff00" }));
    EXPECT_EQ(shows(0, 0), 0x00FF00);
    EXPECT_EQ(shows(2, 0), 0x0000FF);
    EXPECT_TRUE(say("/pixfrog/color/1", { "#ffffff" }));  // everywhere
    EXPECT_EQ(shows(0, 0), 0xFFFFFF);
    EXPECT_EQ(shows(2, 0), 0xFFFFFF);
}

TEST(a_stream_of_colours_lights_nothing_by_itself) {
    EXPECT_TRUE(say("/pixfrog/color/1", { rgb(0xFF0000) }));
    EXPECT_TRUE(say("/pixfrog/group/1/color/2", { rgb(0x00FF00) }));
    EXPECT_EQ(shows(0, 0), 0);
    EXPECT_EQ(plays(), -1);
    say("/pixfrog/scene", { 1 });
    EXPECT_EQ(shows(0, 0), 0xFF0000);  // it was waiting
    EXPECT_EQ(shows(0, 1), 0x00FF00);
    EXPECT_EQ(shows(2, 1), kColour[1]);
}

// ── The look ────────────────────────────────────────────────────────────────

TEST(effects_and_palettes_by_number_or_name) {
    say("/pixfrog/scene", { 1 });
    EXPECT_TRUE(say("/pixfrog/palette", { 2 }));
    EXPECT_EQ(shows(0, 2), 77);
    EXPECT_TRUE(say("/pixfrog/palette", { "night" }));
    EXPECT_EQ(ridden().palette, 0);
    EXPECT_TRUE(say("/pixfrog/palette", { 0 }));  // the scene's own
    EXPECT_EQ(shows(0, 2), kColour[2]);
    EXPECT_TRUE(say("/pixfrog/effect", { "Plain" }));
    EXPECT_EQ(shows(0, 2), kColour[0]);
    EXPECT_TRUE(say("/pixfrog/effect", { "off" }));
    EXPECT_EQ(shows(0, 2), kColour[2]);
    EXPECT_TRUE(say("/pixfrog/effect", { "black" }));
    EXPECT_EQ(shows(0, 2), 0);
    EXPECT_TRUE(say("/pixfrog/effect", { "solid" }));  // the colours alone
    EXPECT_TRUE(shows(0, 2) != 0);
    EXPECT_FALSE(say("/pixfrog/palette", { 3 }));
    EXPECT_FALSE(say("/pixfrog/effect", { "nothing of the kind" }));
}

TEST(the_other_fields_take_the_value_or_a_share_of_it) {
    EXPECT_TRUE(say("/pixfrog/speed", { 200 }));
    EXPECT_EQ(ridden().speed, 200);
    EXPECT_TRUE(say("/pixfrog/speed", { 0.5 }));
    EXPECT_EQ(ridden().speed, 128);  // as stored, in the middle of a fader
    EXPECT_TRUE(say("/pixfrog/speed", { 0.0 }));
    EXPECT_EQ(ridden().speed, 1);  // its bottom is the slowest,
    EXPECT_TRUE(say("/pixfrog/speed", { 0 }));
    EXPECT_EQ(ridden().speed, -1);  // where 0 is "as stored"
    EXPECT_TRUE(say("/pixfrog/param", { 1.0 }));
    EXPECT_EQ(ridden().param, 255);
    EXPECT_TRUE(say("/pixfrog/param", { 999 }));
    EXPECT_EQ(ridden().param, 255);
    EXPECT_TRUE(say("/pixfrog/param", { "off" }));
    EXPECT_EQ(ridden().param, -1);
    EXPECT_TRUE(say("/pixfrog/wave", { "sin" }));
    EXPECT_EQ(ridden().ph_wave, config::kPhaserSin);
    EXPECT_TRUE(say("/pixfrog/turn", { 90 }));
    EXPECT_EQ(ridden().turn, 90);
    EXPECT_FALSE(say("/pixfrog/wave", { "wavy" }));
    EXPECT_FALSE(say("/pixfrog/param", { "a lot" }));
    EXPECT_FALSE(say("/pixfrog/param", { rgb(1) }));
    EXPECT_FALSE(say("/pixfrog/param"));
    EXPECT_FALSE(say("/pixfrog/param/1", { 1 }));
}

// ── Levels ──────────────────────────────────────────────────────────────────

TEST(masters_blackouts_and_strobes) {
    EXPECT_TRUE(say("/pixfrog/master", { 0.5 }));
    EXPECT_EQ(dmx::grand_master(), 32768);
    EXPECT_TRUE(say("/pixfrog/master", { 100 }));
    EXPECT_EQ(dmx::grand_master(), dmx::kMasterFull);
    EXPECT_TRUE(say("/pixfrog/group/1/master", { 2.0 }));  // past the end
    EXPECT_EQ(dmx::group_master_local(0), dmx::kMasterFull);
    EXPECT_TRUE(say("/pixfrog/group/1/master", { 0.0 }));
    EXPECT_EQ(dmx::group_master_local(0), 0);
    EXPECT_EQ(dmx::group_master_local(1), dmx::kMasterFull);
    EXPECT_EQ(dmx::grand_master(), dmx::kMasterFull);
    EXPECT_FALSE(say("/pixfrog/master"));
    EXPECT_FALSE(say("/pixfrog/master", { "half" }));

    EXPECT_TRUE(say("/pixfrog/blackout"));
    EXPECT_TRUE(dmx::blackout_local());
    EXPECT_TRUE(say("/pixfrog/blackout", { 0 }));
    EXPECT_FALSE(dmx::blackout_local());
    EXPECT_TRUE(say("/pixfrog/blackout", { "toggle" }));
    EXPECT_TRUE(dmx::blackout_local());
    EXPECT_TRUE(say("/pixfrog/blackout", { "off" }));
    EXPECT_FALSE(dmx::blackout_local());
    EXPECT_TRUE(say("/pixfrog/group/1/blackout"));
    EXPECT_EQ(dmx::group_blackout_local(), 1u);
    EXPECT_TRUE(say("/pixfrog/group/*/blackout", { "toggle" }));
    EXPECT_EQ(dmx::group_blackout_local(), 3u);
    EXPECT_TRUE(say("/pixfrog/group/*/blackout", { "toggle" }));
    EXPECT_EQ(dmx::group_blackout_local(), 0u);

    EXPECT_TRUE(say("/pixfrog/strobe", { 12.5 }));
    EXPECT_EQ(dmx::strobe_local(), 125);
    EXPECT_TRUE(say("/pixfrog/group/1/strobe", { 4 }));
    EXPECT_EQ(dmx::group_strobe_local(0), 40);
    EXPECT_TRUE(say("/pixfrog/strobe", { "off" }));
    EXPECT_EQ(dmx::strobe_local(), 0);
    EXPECT_FALSE(say("/pixfrog/strobe", { "fast" }));
}

// ── Layers ──────────────────────────────────────────────────────────────────

TEST(a_layer_has_its_looks_its_level_and_its_blend) {
    say("/pixfrog/scene", { 1 });
    EXPECT_TRUE(say("/pixfrog/layer/2/group/back/effect", { "plain" }));
    EXPECT_EQ(shows(0, 1), kColour[1]);
    EXPECT_EQ(shows(2, 1), kColour[0]);  // over the stripes
    EXPECT_TRUE(say("/pixfrog/layer/2/level", { 0.0 }));
    EXPECT_EQ(shows(2, 1), kColour[1]);
    EXPECT_TRUE(say("/pixfrog/layer/2/level", { 100 }));
    EXPECT_TRUE(say("/pixfrog/layer/2/blend", { "add" }));
    EXPECT_EQ(shows(2, 1), kColour[0] + kColour[1]);
    EXPECT_EQ(dmx::layer(1).blend, config::kBlendAdd);
    EXPECT_TRUE(say("/pixfrog/layer/2/scene", { 2 }));
    EXPECT_EQ(plays(kAll, 1), 1);
    EXPECT_EQ(plays(), 0);  // a layer of its own
    EXPECT_TRUE(say("/pixfrog/layer/2/scene", { 0 }));
    EXPECT_TRUE(say("/pixfrog/layer/2/release"));
    EXPECT_EQ(shows(2, 1), kColour[1]);
    EXPECT_EQ(plays(), 0);
    for (const char* address :
         { "/pixfrog/layer", "/pixfrog/layer/2", "/pixfrog/layer/0/level", "/pixfrog/layer/5/level",
           "/pixfrog/layer/one/level", "/pixfrog/layer/2/master", "/pixfrog/layer/2/bpm",
           "/pixfrog/layer/2/group/1/level", "/pixfrog/level" })
        EXPECT_FALSE(say(address, { 1 }));
    EXPECT_FALSE(say("/pixfrog/layer/2/level", { "full" }));
    EXPECT_FALSE(say("/pixfrog/layer/2/blend", { "melt" }));
}

// ── Triggers ────────────────────────────────────────────────────────────────

TEST(a_trigger_is_down_from_one_to_zero) {
    say("/pixfrog/scene", { 1 });
    EXPECT_TRUE(say("/pixfrog/trigger/1", { 1.0 }));
    EXPECT_EQ(shows(0, 2), kColour[0]);
    shim::advance_ms(2 * dmx::kHoldMs);  // as long as it is held
    EXPECT_EQ(shows(0, 2), kColour[0]);
    EXPECT_TRUE(say("/pixfrog/trigger/1", { 0.0 }));
    EXPECT_EQ(shows(0, 2), kColour[2]);
    // A button that says nothing when it comes up: on, then off.
    EXPECT_TRUE(say("/pixfrog/trigger/front_hit"));
    EXPECT_EQ(dmx::triggers_on(), 2u);
    EXPECT_EQ(shows(1, 2), kColour[0]);
    EXPECT_EQ(shows(2, 2), kColour[2]);  // on its group only
    EXPECT_TRUE(say("/pixfrog/trigger/front_hit"));
    EXPECT_EQ(shows(1, 2), kColour[2]);
    EXPECT_FALSE(say("/pixfrog/trigger", { 1 }));
    EXPECT_FALSE(say("/pixfrog/trigger/3", { 1 }));
    EXPECT_FALSE(say("/pixfrog/group/1/trigger/1", { 1 }));
}

// ── Rhythm ──────────────────────────────────────────────────────────────────

TEST(the_tempo_in_bpm_or_as_a_share_of_a_range) {
    EXPECT_TRUE(say("/pixfrog/bpm", { 128 }));
    EXPECT_EQ(dmx::tempo(), 1280);
    EXPECT_TRUE(say("/pixfrog/bpm", { 93.5 }));
    EXPECT_EQ(dmx::tempo(), 935);
    EXPECT_TRUE(say("/pixfrog/bpm/20/500", { 0.25 }));
    EXPECT_EQ(dmx::tempo(), 1400);
    EXPECT_TRUE(say("/pixfrog/bpm", { 9999 }));
    EXPECT_EQ(dmx::tempo(), dmx::kTempoMax);
    EXPECT_TRUE(say("/pixfrog/bpm", { -1 }));
    EXPECT_EQ(dmx::tempo(), 0);
    EXPECT_FALSE(say("/pixfrog/bpm", { "allegro" }));
    EXPECT_FALSE(say("/pixfrog/bpm/20", { 0.5 }));
    EXPECT_FALSE(say("/pixfrog/bpm/low/high", { 0.5 }));
}

TEST(taps_give_the_tempo_and_the_beat) {
    const auto tap = [](int after_ms) {
        shim::advance_ms(after_ms);
        EXPECT_TRUE(say("/pixfrog/tap", { 1 }));
        shim::advance_ms(30);
        EXPECT_TRUE(say("/pixfrog/tap", { 0 }));  // let go
        shim::advance_ms(-30);
    };
    tap(3000);
    EXPECT_EQ(dmx::tempo(), dmx::kTempoAsStored);  // one says nothing yet
    tap(500);
    EXPECT_EQ(dmx::tempo(), 1200);
    tap(20);  // a bounce
    EXPECT_EQ(dmx::tempo(), 1200);
    tap(380);
    EXPECT_TRUE(dmx::tempo() >= 1330 && dmx::tempo() <= 1336);  // 450 ms
    for (int i = 0; i < 12; ++i)
        tap(400);
    EXPECT_EQ(dmx::tempo(), 1500);  // the first ones are forgotten
    tap(5000);                      // a pause: afresh, the tempo as it was
    EXPECT_EQ(dmx::tempo(), 1500);
    tap(1000);
    EXPECT_EQ(dmx::tempo(), 600);
}

TEST(a_beat_puts_the_effects_on_it) {
    shim::advance_ms(170);
    EXPECT_TRUE(say("/pixfrog/beat", { 0 }));
    EXPECT_TRUE(dmx::clocks().show % 500 != 0);
    EXPECT_TRUE(say("/pixfrog/beat"));
    shim::advance_ms(500);  // it may wait for the beat rather than jump back
    const uint64_t off = dmx::clocks().show % 500;
    EXPECT_TRUE(off <= 1 || off >= 499);
}

TEST(freeze_fade_and_files) {
    EXPECT_TRUE(say("/pixfrog/freeze"));
    EXPECT_TRUE(dmx::frozen());
    EXPECT_TRUE(say("/pixfrog/freeze", { "toggle" }));
    EXPECT_FALSE(dmx::frozen());
    EXPECT_TRUE(say("/pixfrog/fade", { 1.5 }));
    EXPECT_EQ(dmx::scene_fade_ms(), 1500u);
    EXPECT_TRUE(say("/pixfrog/fade", { "off" }));
    EXPECT_EQ(dmx::scene_fade_ms(), 0u);
    EXPECT_FALSE(say("/pixfrog/fade"));

    EXPECT_TRUE(say("/pixfrog/fseq/play", { "intro.fseq" }));
    EXPECT_STREQ(fake::modules().fseq_started.c_str(), "intro.fseq");
    EXPECT_FALSE(fake::modules().fseq_loop);
    EXPECT_TRUE(say("/pixfrog/fseq/loop/finale", { 1 }));
    EXPECT_STREQ(fake::modules().fseq_started.c_str(), "finale.fseq");
    EXPECT_TRUE(fake::modules().fseq_loop);
    EXPECT_TRUE(say("/pixfrog/fseq/play/intro", { 0 }));
    EXPECT_STREQ(fake::modules().fseq_started.c_str(), "finale.fseq");
    EXPECT_FALSE(say("/pixfrog/fseq/play", { "missing" }));
    EXPECT_FALSE(say("/pixfrog/fseq/play", { std::string(80, 'a').c_str() }));
    EXPECT_FALSE(say("/pixfrog/fseq/play"));
    EXPECT_TRUE(say("/pixfrog/fseq/stop", { 0 }));
    EXPECT_FALSE(fake::modules().fseq_stopped);
    EXPECT_TRUE(say("/pixfrog/fseq/stop"));
    EXPECT_TRUE(fake::modules().fseq_stopped);
    EXPECT_FALSE(say("/pixfrog/fseq/playlist"));  // an empty one
    EXPECT_FALSE(say("/pixfrog/fseq/rewind"));
}

// ── What it does not know ───────────────────────────────────────────────────

TEST(other_addresses_are_counted_and_do_nothing) {
    for (const char* address : { "/",
                                 "/composition/tempocontroller/tempo",
                                 "/pixfrog",
                                 "/pixfrog/",
                                 "/pixfrog/dance",
                                 "/pixfrog/group",
                                 "/pixfrog/group/9/scene",
                                 "/pixfrog/group/1",
                                 "/pixfrog/group/nobody/scene",
                                 "/pixfrog/group/1/bpm",
                                 "/pixfrog/scene/1/2",
                                 "/pixfrog/output/1/scene",
                                 "/pixfrog/all",
                                 "/pixfrog/all/tap",
                                 "/pixfrog/scene/0",
                                 "/pixfrog/scene/nothing",
                                 "/pixfrog/color",
                                 "/pixfrog/color/5",
                                 "/pixfrog/color/1/x",
                                 "/pixfrog/colors/1",
                                 "/pixfrog/master/1",
                                 "/pixfrog/a/b/c/d/e/f/g" })
        EXPECT_FALSE(say(address, { 1 }));
    EXPECT_FALSE(say("/pixfrog/scene"));
    EXPECT_FALSE(say("/pixfrog/scene", { 3 }));
    EXPECT_FALSE(say("/pixfrog/scene", { rgb(1) }));
    EXPECT_FALSE(say("/pixfrog/color/1", { 1, 2 }));
    EXPECT_FALSE(say("/pixfrog/color/1", { 1, "2", 3 }));
    EXPECT_FALSE(say("/pixfrog/color/1", { "#12345" }));
    EXPECT_FALSE(say("/pixfrog/color/1", { "#12345g" }));
    EXPECT_FALSE(say("/pixfrog/color/1/r", { "red" }));
    EXPECT_FALSE(say("/pixfrog/colors"));
    EXPECT_FALSE(say("/pixfrog/colors", { rgb(1), 2 }));
    EXPECT_FALSE(say("/pixfrog/colors", { rgb(1), rgb(1), rgb(1), rgb(1), rgb(1) }));
    const auto before = osc::counts();
    osc::receive(reinterpret_cast<const uint8_t*>("junk"), 4);
    EXPECT_EQ(osc::counts().refused, before.refused + 1);
    EXPECT_EQ(dmx::active_scene(), -1);
}

// ── The receiver ────────────────────────────────────────────────────────────

namespace {
int g_idles = 0;
void port_becomes(uint16_t port) {
    auto g     = config::get_global();
    g.osc_port = port;
    config::set_global(g);
}
}  // namespace

TEST(the_receiver_listens_on_its_port_and_follows_it) {
    EXPECT_FALSE(osc::is_running());
    shim::net_push(config::kDefaultOscPort, message("/pixfrog/scene", { 1 }));
    // Nobody speaks any more there: the port is changed, then it is stopped.
    shim::net_on_idle(config::kDefaultOscPort, [] {
        EXPECT_EQ(plays(), 0);
        port_becomes(9000);
    });
    shim::net_push(9000, message("/pixfrog/scene", { 2 }));
    shim::net_on_idle(9000, [] { osc::stop(); });
    osc::start();
    osc::start();  // already does
    EXPECT_TRUE(osc::is_running());
    EXPECT_TRUE(shim::run_task("osc_rx"));
    EXPECT_FALSE(osc::is_running());
    EXPECT_EQ(plays(), 1);
    osc::stop();  // already is
}

TEST(a_port_taken_by_another_receiver_is_tried_again) {
    shim::fail_next(shim::Fault::Bind, 2);
    shim::net_push(config::kDefaultOscPort, message("/pixfrog/scene", { 1 }));
    shim::net_on_idle(config::kDefaultOscPort, [] { osc::stop(); });
    osc::start();
    const int64_t before = esp_timer_get_time();
    EXPECT_TRUE(shim::run_task("osc_rx"));
    EXPECT_TRUE(esp_timer_get_time() - before >= 2'000'000);
    EXPECT_EQ(plays(), 0);
}

TEST(a_task_that_cannot_be_created_leaves_it_stopped) {
    shim::fail_next(shim::Fault::TaskCreate);
    osc::start();
    EXPECT_FALSE(osc::is_running());
}

TEST(a_restart_during_the_stop_keeps_the_task) {
    g_idles = 0;
    shim::net_on_idle(config::kDefaultOscPort, [] {
        osc::stop();
        if (++g_idles > 1) return;
        osc::start();
        shim::net_push(config::kDefaultOscPort, message("/pixfrog/scene", { 1 }));
    });
    osc::start();
    EXPECT_TRUE(shim::run_task("osc_rx"));
    EXPECT_EQ(g_idles, 2);
    EXPECT_FALSE(shim::task_created("osc_rx"));
    EXPECT_EQ(plays(), 0);
}

int main(int argc, char** argv) {
    return harness::run_all(argc, argv, setup);
}
