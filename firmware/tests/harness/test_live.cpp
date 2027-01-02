// The live controls over the real dmx_manager.cpp: looks ridden on everything and on
// groups, the layers, what they keep and drop, their crossfades, the triggers, the
// tempo. Outputs 1-3 are drawn, five bars of 12 LEDs each; group "Top" chains outputs
// 1 and 2, "Centre" is the first bar of both, "Third" is output 3.

#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <utility>

#include "config_store.h"
#include "dmx_logic.h"
#include "dmx_manager.h"
#include "harness.h"
#include "shim_control.h"

using namespace pixfrog;
using dmx::Targets;

namespace {

constexpr size_t kOutputs = 3;
constexpr size_t kPixels  = 60;  // the reference bar: a generator's px are its px
constexpr size_t kBar     = 12;
constexpr size_t kLast    = kPixels - 1;
constexpr int kNone       = -1;
const Targets kAll{};
const Targets kTop{ 1u << 1 };
const Targets kCentre{ 1u << 2 };
const Targets kThird{ 1u << 3 };
const Targets kEverything{ 1u << 0 };  // its own row, the groups left alone
constexpr size_t kRowTop = 1, kRowCentre = 2, kRowThird = 3;
Targets at(size_t layer, const Targets& on = kAll) {
    return Targets{ on.rows, static_cast<int8_t>(layer) };
}

// One frame, as compose_task and the output stage run it.
void frame() {
    dmx::swap_universes();
    dmx::update_show_control();
    for (size_t ch = 0; ch < kOutputs; ++ch)
        dmx::decode_pixels_for_channel(ch);
    for (size_t ch = 0; ch < kOutputs; ++ch)
        dmx::swap_pixels(ch);
}
void later(uint32_t ms) {
    shim::advance_ms(ms);
    frame();
}

struct Rgb {
    int r, g, b;
    bool operator==(const Rgb& o) const { return r == o.r && g == o.g && b == o.b; }
};
Rgb px(size_t ch, size_t i = 0) {
    const uint8_t* p = dmx::pixel_front_buffer(ch) + i * 3;
    return { p[0], p[1], p[2] };
}
constexpr Rgb kDark{ 0, 0, 0 }, kRed{ 200, 0, 0 }, kBlue{ 0, 0, 150 }, kGreen{ 0, 180, 0 };

// The first lit LED of an output (a one-LED chase).
int head(size_t ch) {
    for (size_t i = 0; i < kPixels; ++i)
        if (!(px(ch, i) == kDark)) return static_cast<int>(i);
    return -1;
}

config::Effect effect(uint8_t generator, Rgb c, uint8_t speed = 0) {
    config::Effect e{};
    std::strcpy(e.name, "Test");
    e.generator    = generator;
    e.num_colors   = 1;
    e.colors[0][0] = static_cast<uint8_t>(c.r);
    e.colors[0][1] = static_cast<uint8_t>(c.g);
    e.colors[0][2] = static_cast<uint8_t>(c.b);
    e.speed        = speed;
    e.param        = 1;
    return e;
}

// Effects of the bank, and the scenes playing them.
enum { kFxRed, kFxBlue, kFxChase, kFxCount };
enum { kSceneRed, kSceneBlue, kSceneChase, kSceneTop, kSceneLayers, kSceneCount };
enum { kPalGreen, kPalDesert };

dmx::OverrideEdit edit(std::initializer_list<std::pair<const char*, int>> fields) {
    dmx::OverrideEdit e;
    for (const auto& f : fields)
        for (size_t n = 0; n < dmx::kNumOverrideFields; ++n)
            if (std::strcmp(dmx::kOverrideFields[n].id, f.first) == 0) {
                e.to.*dmx::kOverrideFields[n].at  = static_cast<int16_t>(f.second);
                e.fields                         |= 1u << n;
            }
    return e;
}
// A palette picked by hand, as the web API builds it.
dmx::OverrideEdit colours(std::initializer_list<Rgb> of) {
    dmx::OverrideEdit e;
    e.colors        = true;
    e.to.num_colors = static_cast<int16_t>(of.size());
    for (size_t k = 0; k < config::kSceneColorsMax; ++k) {
        const Rgb& c     = of.begin()[k % of.size()];
        e.to.color[k][0] = static_cast<int16_t>(c.r);
        e.to.color[k][1] = static_cast<int16_t>(c.g);
        e.to.color[k][2] = static_cast<int16_t>(c.b);
    }
    return e;
}

// What plays on a place of a layer.
int plays(size_t row = config::kRowEverything, size_t layer = 0) {
    return dmx::place_view(layer, row).scene;
}
dmx::EffectOverride ridden(size_t row = config::kRowEverything) {
    return dmx::place_view(0, row).ride;
}

config::ScenePart part(size_t row, uint8_t effect, uint8_t palette = 0, uint8_t layer = 0,
                       uint8_t mode = config::kFixtureModeEach) {
    return {
        static_cast<uint8_t>(row), effect, config::pack_scene_mode(mode, false, layer), palette, {}
    };
}
// The triggers of the tests: blue over everything, white on group Centre, the red scene.
enum { kTrigBlue, kTrigCentre, kTrigScene, kTrigCount };
config::Trigger trigger(const char* name, uint8_t effect, uint32_t groups = 0) {
    config::Trigger t{};
    std::strncpy(t.name, name, sizeof(t.name) - 1);
    t.effect = effect;
    t.groups = groups;
    return t;
}

void setup() {
    static bool once = false;
    if (!once) {
        shim::nvs_wipe();
        config::init();
        dmx::init();
        once = true;
    }
    auto g            = config::get_global();
    g.failsafe_mode   = config::kFailsafeHold;
    g.scene_fade_ms   = 0;
    g.refresh_rate_hz = 60;
    g.priority        = 0;
    config::set_global(g);
    for (size_t ch = 0; ch < config::kNumChannels; ++ch) {
        auto c        = config::get_channel(ch);
        c.protocol    = ch < kOutputs ? led::Protocol::WS2815 : led::Protocol::Off;
        c.color_order = led::ColorOrder::RGB;
        config::set_one_fixture(c, kPixels);
        c.universe_start = static_cast<uint16_t>(1 + ch);
        std::memset(c.fixtures, 0, sizeof(c.fixtures));
        for (uint16_t k = 0; k < 5; ++k)
            c.fixtures[k] = { static_cast<uint16_t>(k * kBar), kBar };
        config::set_channel(ch, c);
        dmx::mark_channel_dirty(ch);
    }
    dmx::handle_pending_remaps();
    static config::GroupsConfig groups;
    groups       = config::GroupsConfig{};
    groups.count = 3;
    std::strcpy(groups.groups[0].name, "Top");
    groups.groups[0].count = 10;
    for (uint8_t k = 0; k < 10; ++k)
        groups.groups[0].members[k] = { static_cast<uint8_t>(k / 5), static_cast<uint8_t>(k % 5) };
    std::strcpy(groups.groups[1].name, "Centre");
    groups.groups[1].count      = 2;
    groups.groups[1].members[0] = { 0, 0 };
    groups.groups[1].members[1] = { 1, 0 };
    std::strcpy(groups.groups[2].name, "Third");
    groups.groups[2].count = 5;
    for (uint8_t k = 0; k < 5; ++k)
        groups.groups[2].members[k] = { 2, k };
    config::set_groups(groups);

    const config::Effect effects[kFxCount] = { effect(config::kSceneFxSolid, kRed),
                                               effect(config::kSceneFxSolid, kBlue),
                                               effect(config::kSceneFxChase, kRed, 50) };
    config::replace_effects(effects, kFxCount);
    config::Palette palettes[2]{};
    std::strcpy(palettes[kPalGreen].name, "Green");
    std::strcpy(palettes[kPalDesert].name, "Desert");
    for (auto& c : palettes[kPalGreen].colors)
        c[1] = 180;
    palettes[kPalDesert].colors[0][0] = 100;
    config::replace_palettes(palettes, 2);
    config::Scene scenes[kSceneCount] = {
        config::make_scene("Red", kFxRed), config::make_scene("Blue", kFxBlue),
        config::make_scene("Chase", kFxChase, config::kRowEverything, config::kFixtureModeChain),
        config::make_scene("Top", kFxRed, kRowTop), config::make_scene("Layers", kFxRed)
    };
    // Red everywhere, group Third in green; blue added over group Centre.
    config::Scene& sc = scenes[kSceneLayers];
    sc.parts[1]       = part(kRowThird, config::kSameEffect, kPalGreen + 1);
    sc.parts[2]       = part(kRowCentre, kFxBlue, 0, 1);
    sc.num_parts      = 3;
    sc.layers[1]      = { config::kBlendAdd, 0 };
    config::replace_scenes(scenes, kSceneCount);
    config::Trigger triggers[kTrigCount] = { trigger("Blue", kFxBlue),
                                             trigger("Centre", config::kSteadyEffect, 1u << 1),
                                             trigger("Scene", 0) };
    triggers[kTrigScene].scene           = kSceneBlue + 1;
    config::replace_triggers(triggers, kTrigCount);

    config::set_control(config::default_control());
    dmx::mark_global_dirty();
    dmx::handle_pending_remaps();
    for (uint8_t i = 0; i < config::kMaxTriggers; ++i)
        dmx::trigger_release(i, true);
    dmx::fade_set(-1);
    dmx::scene_stop();
    for (size_t l = 0; l < config::kLayers; ++l) {
        dmx::layer_level_set(l, 255);
        dmx::layer_blend_set(l, config::kBlendCover);
    }
    dmx::grand_set(dmx::kMasterFull);
    dmx::group_master_set(~0u, dmx::kMasterFull);
    dmx::blackout_set(false);
    dmx::group_blackout_set(~0u, false);
    dmx::strobe_set(0);
    dmx::group_strobe_set(~0u, 0);
    dmx::tempo_set(dmx::kTempoAsStored);
    dmx::freeze_set(false);
    const uint8_t dark[kPixels * 3]{};  // what the last test left on the network
    for (size_t ch = 0; ch < kOutputs; ++ch)
        dmx::write_universe_from_source(static_cast<uint16_t>(1 + ch), dark, sizeof(dark), 1,
                                        dmx::kArtnetMergeTimeoutUs);
    shim::advance_ms(5000);
    frame();
}

// ── The three sources ───────────────────────────────────────────────────────

void prefer(const char* order, uint16_t fade_ms = 0) {
    auto g          = config::get_global();
    g.priority      = static_cast<uint8_t>(config::priority_from_id(order));
    g.scene_fade_ms = fade_ms;
    config::set_global(g);
}

// The desk: the scene and the first colour everywhere, the palette and the
// scene of group Top.
constexpr uint16_t kDeskUni = 100;
void desk_on() {
    using config::control_slot;
    using config::CtlFn;
    auto c     = config::default_control();
    c.enabled  = 1;
    c.universe = kDeskUni;
    c.count    = 0;
    for (const auto& s :
         { control_slot(CtlFn::Scene), control_slot(CtlFn::Red), control_slot(CtlFn::Green),
           control_slot(CtlFn::Blue), control_slot(CtlFn::Palette, kRowTop),
           control_slot(CtlFn::Scene, kRowTop), control_slot(CtlFn::Trigger, 0, kTrigBlue),
           control_slot(CtlFn::Layer, 0, 0, 1 << 4), control_slot(CtlFn::Master, kRowCentre) })
        c.slots[c.count++] = s;
    config::set_control(c);
    dmx::mark_global_dirty();
    dmx::handle_pending_remaps();
}
struct Desk {
    int scene = -1;
    Rgb colour{ 0, 0, 0 };
    int top_palette = -1;
    int top_scene   = -1;
    int trigger     = 0;
    int level       = 255;  // of layer 2
    int centre      = 255;
};
void desk(const Desk& d) {
    const uint8_t u[9] = { static_cast<uint8_t>((d.scene + 1) * 8),
                           static_cast<uint8_t>(d.colour.r),
                           static_cast<uint8_t>(d.colour.g),
                           static_cast<uint8_t>(d.colour.b),
                           static_cast<uint8_t>((d.top_palette + 1) * 4),
                           static_cast<uint8_t>((d.top_scene + 1) * 8),
                           static_cast<uint8_t>(d.trigger),
                           static_cast<uint8_t>(d.level),
                           static_cast<uint8_t>(d.centre) };
    dmx::write_universe_from_source(kDeskUni, u, sizeof(u), 1, dmx::kArtnetMergeTimeoutUs);
    frame();
}

// The network lights output `ch` in one colour, and draws a frame.
constexpr Rgb kNet{ 9, 90, 9 };
void pixels(size_t ch, Rgb c = kNet) {
    uint8_t u[kPixels * 3];
    for (size_t i = 0; i < kPixels; ++i) {
        u[i * 3]     = static_cast<uint8_t>(c.r);
        u[i * 3 + 1] = static_cast<uint8_t>(c.g);
        u[i * 3 + 2] = static_cast<uint8_t>(c.b);
    }
    const auto uni = static_cast<uint16_t>(1 + ch);
    dmx::write_universe_from_source(uni, u, sizeof(u), 1, dmx::kArtnetMergeTimeoutUs);
    dmx::note_universe_activity(uni);
    frame();
}

void osc_scene(int scene, Targets on = kAll) {
    dmx::scene_start_at(static_cast<uint8_t>(scene), on, dmx::kDefaultFade, {}, dmx::By::Osc);
}
// Colour `k` alone.
dmx::OverrideEdit colour(size_t k, int r, int g, int b) {
    dmx::OverrideEdit e;
    e.slots          = static_cast<uint8_t>(1u << k);
    e.to.color[k][0] = static_cast<int16_t>(r);
    e.to.color[k][1] = static_cast<int16_t>(g);
    e.to.color[k][2] = static_cast<int16_t>(b);
    return e;
}

}  // namespace

TEST(a_palette_recolours_what_plays) {
    dmx::scene_start(kSceneTop);
    frame();
    EXPECT_TRUE(px(0) == kRed);
    dmx::live_ride(kAll, edit({ { "palette", kPalGreen } }));
    frame();
    EXPECT_TRUE(px(0) == kGreen && px(1) == kGreen);
    EXPECT_TRUE(px(2) == kDark);  // nothing plays there: it stays so
    EXPECT_EQ(plays(kRowTop), kSceneTop);
    EXPECT_EQ(plays(), kNone);
    dmx::live_clear(kAll);
    frame();
    EXPECT_TRUE(px(0) == kRed);
}

TEST(a_look_lights_a_rig_that_plays_nothing) {
    dmx::live_ride(kAll, edit({ { "effect", kFxBlue } }));
    frame();
    for (size_t ch = 0; ch < kOutputs; ++ch)
        EXPECT_TRUE(px(ch) == kBlue);
    EXPECT_EQ(plays(), dmx::kLiveLook);
    EXPECT_EQ(dmx::active_scene(), kNone);                // no scene plays
    dmx::live_ride(kAll, edit({ { "effect", kNone } }));  // the pad, tapped again
    frame();
    EXPECT_TRUE(px(0) == kDark);
    EXPECT_EQ(plays(), kNone);
}

TEST(a_colour_or_a_palette_alone_is_a_still_look) {
    dmx::live_ride(kThird, colours({ kRed }));  // chained along the group
    frame();
    EXPECT_TRUE(px(0) == kDark);
    EXPECT_TRUE(px(2, 0) == kRed && px(2, kLast) == kRed);
    dmx::live_ride(kThird, colours({ kRed, kBlue }));  // blended along it
    frame();
    EXPECT_TRUE(px(2, 0) == kRed && px(2, kPixels / 2) == kBlue);
    // A palette takes the place of the colours set by hand, a speed says nothing.
    dmx::live_ride(kThird, edit({ { "palette", kPalGreen } }));
    EXPECT_EQ(ridden(kRowThird).num_colors, kNone);
    dmx::live_ride(kTop, edit({ { "speed", 200 } }));
    frame();
    EXPECT_TRUE(px(2, 0) == kGreen && px(2, kLast) == kGreen);
    EXPECT_EQ(plays(kRowTop), kNone);
}

TEST(hand_picked_colours_stand_in_for_the_palette) {
    config::Effect stripes = effect(config::kSceneFxStripes, kRed);
    stripes.param          = 12;  // LEDs a stripe
    config::set_effect(kFxRed, stripes);
    config::Scene sc = config::make_scene("Red", kFxRed);
    sc.parts[0]      = part(0, kFxRed, kPalGreen + 1, 0, config::kFixtureModeChain);
    config::set_scene(kSceneRed, sc);
    dmx::scene_start_at(kSceneRed, kThird);
    frame();
    EXPECT_TRUE(px(2) == kGreen && px(2, kBar) == kDark);  // one colour, and black
    stripes.num_colors   = 2;
    stripes.colors[1][2] = 150;
    config::set_effect(kFxRed, stripes);
    dmx::live_ride(kThird, colours({ kBlue, kRed, kGreen }));
    frame();
    EXPECT_TRUE(px(2) == kBlue && px(2, kBar) == kRed);  // two of the three
    dmx::live_ride(kThird, colours({ kBlue }));
    frame();
    EXPECT_TRUE(px(2) == kBlue && px(2, kBar) == kDark);
    EXPECT_EQ(ridden(kRowThird).palette, kNone);
    dmx::OverrideEdit off;
    off.colors = true;  // given back
    dmx::live_ride(kThird, off);
    frame();
    EXPECT_TRUE(px(2) == kGreen);
}

TEST(an_effect_comes_as_it_is_and_the_colours_stay) {
    dmx::scene_start(kSceneChase);
    dmx::live_ride(kAll, edit({ { "param", 8 }, { "wings", 2 }, { "palette", kPalGreen } }));
    EXPECT_EQ(ridden().param, 8);
    dmx::live_ride(kAll, edit({ { "effect", kFxBlue } }));
    EXPECT_EQ(ridden().param, kNone);
    EXPECT_EQ(ridden().wings, kNone);
    EXPECT_EQ(ridden().palette, kPalGreen);
    frame();
    EXPECT_TRUE(px(0) == kGreen);
    dmx::live_ride(kAll, edit({ { "effect", config::kSteadyEffect } }));  // the colours alone
    frame();
    EXPECT_TRUE(px(0) == kGreen);
}

// What a hand put on a scene goes with it; a colour another program sends all the time
// is there for the next one.
TEST(a_scene_started_drops_the_ride_of_a_hand_and_keeps_that_of_osc) {
    dmx::scene_start(kSceneRed);
    const auto ride = edit({ { "palette", kPalGreen }, { "speed", 200 }, { "reverse", 1 } });
    dmx::live_ride(kAll, ride);
    dmx::scene_start(kSceneBlue);
    frame();
    EXPECT_TRUE(px(0) == kBlue && px(2) == kBlue);
    EXPECT_FALSE(dmx::override_asks(ridden()));
    dmx::live_ride(kAll, ride, 0, dmx::By::Osc);
    osc_scene(kSceneRed);
    frame();
    EXPECT_TRUE(px(0) == kGreen);
    EXPECT_EQ(ridden().speed, 200);
    EXPECT_EQ(ridden().reverse, kNone);
    dmx::scene_stop();  // and nothing outlives a stop of the show
    dmx::scene_start(kSceneBlue);
    frame();
    EXPECT_TRUE(px(0) == kBlue);
}

// ── Everything and the groups ───────────────────────────────────────────────

TEST(a_group_recoloured_shows_the_same_picture_in_its_colours) {
    shim::set_time_us(3'600'000'000);  // a whole number of laps
    dmx::scene_start(kSceneChase);     // one LED over the 180 of the rig
    frame();
    later(130);
    EXPECT_EQ(head(0), 37);  // to 39: 0.1 LED a ms on the reference bar, three times that here
    dmx::live_ride(kTop, edit({ { "palette", kPalGreen } }));
    frame();
    EXPECT_EQ(plays(kRowTop), dmx::kLiveLook);
    EXPECT_TRUE(px(0, 39) == kGreen);
    EXPECT_EQ(head(1), kNone);
    later(300);  // 129: on output 3, in red
    EXPECT_EQ(head(0), kNone);
    EXPECT_TRUE(px(2, 9) == kRed);
    // Its colour given back, the group is over.
    dmx::live_ride(kTop, edit({ { "palette", kNone } }));
    EXPECT_EQ(plays(kRowTop), kNone);
}

TEST(a_group_with_an_effect_of_its_own_runs_it_along_its_fixtures) {
    shim::set_time_us(3'600'000'000);
    dmx::live_ride(kAll, edit({ { "effect", kFxBlue } }));
    dmx::live_ride(kAll, edit({ { "palette", kPalGreen } }));
    dmx::live_ride(kTop, edit({ { "effect", kFxChase } }));
    frame();
    EXPECT_TRUE(px(0, 0) == kGreen && px(0, 30) == kDark);  // the colours of everything
    EXPECT_TRUE(px(2, 0) == kGreen && px(2, kLast) == kGreen);
    later(330);  // twice 33 LEDs: over the 120 of the group
    EXPECT_EQ(head(0), kNone);
    EXPECT_EQ(head(1), 5);  // and 6
    dmx::live_ride(kTop, edit({ { "mode", config::kFixtureModeEach } }));
    frame();
    EXPECT_EQ(head(0), head(1));
}

TEST(a_group_in_steps_lights_one_fixture_after_the_other) {
    shim::set_time_us(3'600'000'000);
    dmx::live_ride(kTop, edit({ { "effect", kFxChase }, { "mode", config::kFixtureModeStep } }));
    int seen = 0;
    for (int i = 0; i < 60; ++i) {  // a lap in 600 ms, a bar a tenth of it
        later(10);
        int lit = 0;
        for (size_t k = 0; k < 10; ++k) {
            const Rgb a = px(k / 5, k % 5 * kBar), b = px(k / 5, k % 5 * kBar + kBar - 1);
            EXPECT_TRUE(a == b);  // the whole bar
            if (!(a == kDark)) {
                ++lit;
                seen |= 1 << k;
            }
        }
        EXPECT_EQ(lit, 1);
    }
    EXPECT_EQ(seen, 0x3FF);
}

TEST(the_group_taken_last_shows_where_two_meet) {
    dmx::scene_start(kSceneTop);
    dmx::live_ride(kCentre, edit({ { "effect", kFxBlue } }));
    frame();
    EXPECT_TRUE(px(0, 0) == kBlue && px(1, 0) == kBlue && px(0, kBar) == kRed);
    dmx::live_ride(kTop, edit({ { "speed", 90 } }));  // no look: nobody moves
    frame();
    EXPECT_TRUE(px(0, 0) == kBlue);
    dmx::live_ride(kTop, edit({ { "palette", kPalGreen } }));
    frame();
    EXPECT_EQ(plays(kRowTop), kSceneTop);  // still the scene, in green, on all its bars
    EXPECT_TRUE(px(0, 0) == kGreen && px(0, kBar) == kGreen && px(1, 0) == kGreen);
    dmx::scene_stop_at(kTop);
    frame();
    EXPECT_TRUE(px(0, 0) == kBlue && px(0, kBar) == kDark);
}

TEST(an_effect_asked_everywhere_takes_the_groups_and_a_colour_goes_over_all) {
    dmx::live_ride(kAll, edit({ { "effect", kFxRed } }));
    dmx::live_ride(kCentre, edit({ { "effect", kFxBlue } }));
    dmx::live_ride(kThird, edit({ { "palette", kPalGreen } }));
    frame();
    EXPECT_TRUE(px(0, 0) == kBlue && px(0, kBar) == kRed && px(2) == kGreen);
    dmx::live_ride(kEverything, edit({ { "effect", kFxChase } }));  // of its own alone
    EXPECT_EQ(plays(kRowCentre), dmx::kLiveLook);
    dmx::live_ride(kAll, colours({ kRed }));
    frame();
    EXPECT_EQ(plays(kRowThird), kNone);  // it was there for its colour
    EXPECT_TRUE(px(0, 0) == kRed);       // blue's, in the new one
    dmx::live_ride(kAll, edit({ { "effect", kFxBlue } }));
    frame();
    EXPECT_EQ(plays(kRowCentre), kNone);
    EXPECT_TRUE(px(0, 0) == kRed && px(2, kLast) == kRed);
}

TEST(a_speed_everywhere_goes_to_everything_and_to_the_scenes_of_the_groups) {
    dmx::scene_start(kSceneTop);
    dmx::live_ride(kCentre, edit({ { "effect", kFxChase }, { "speed", 40 } }));
    dmx::live_ride(kAll, edit({ { "speed", 200 } }));
    EXPECT_EQ(ridden(kRowTop).speed, 200);
    EXPECT_EQ(ridden(kRowCentre).speed, 200);
    EXPECT_EQ(ridden().speed, 200);
    EXPECT_EQ(plays(), kNone);  // which says nothing to show
}

// ── Scenes and layers ───────────────────────────────────────────────────────

TEST(a_scene_plays_its_parts_on_its_layers) {
    dmx::scene_start(kSceneLayers);
    frame();
    EXPECT_TRUE(px(0, 0) == (Rgb{ 200, 0, 150 }) && px(1, 0) == (Rgb{ 200, 0, 150 }));
    EXPECT_TRUE(px(0, kBar) == kRed && px(2, 0) == kGreen && px(2, kLast) == kGreen);
    EXPECT_EQ(dmx::layer(1).blend, config::kBlendAdd);
    EXPECT_EQ(plays(kRowCentre, 1), kSceneLayers);
    // One for everything is the whole show: nothing of the last stays.
    dmx::scene_start(kSceneBlue);
    frame();
    EXPECT_TRUE(px(0, 0) == kBlue && px(2) == kBlue);
    EXPECT_EQ(plays(kRowCentre, 1), kNone);
    EXPECT_EQ(plays(kRowThird), kNone);
    // One for a group goes over what plays.
    dmx::scene_start(kSceneTop);
    frame();
    EXPECT_TRUE(px(0, 0) == kRed && px(1, kLast) == kRed && px(2) == kBlue);
    EXPECT_EQ(dmx::active_scene(), kSceneBlue);
    EXPECT_TRUE(dmx::scene_plays(kSceneTop) && dmx::scene_plays(kSceneBlue));
    EXPECT_FALSE(dmx::scene_plays(kSceneLayers));
}

TEST(a_scene_called_on_a_group_plays_there_what_it_has) {
    dmx::scene_start_at(kSceneLayers, kThird);
    frame();
    EXPECT_TRUE(px(2) == kGreen && px(0) == kDark);  // the same as everything, with none: a wash
    dmx::scene_start_at(kSceneBlue, kThird);
    frame();
    EXPECT_TRUE(px(2) == kBlue);
    dmx::scene_start_at(kSceneTop, kThird);  // its first part, for want of better
    frame();
    EXPECT_TRUE(px(2) == kRed && px(0) == kDark);
}

TEST(one_scene_is_stopped_where_it_plays) {
    dmx::scene_start(kSceneBlue);
    dmx::scene_start_at(kSceneRed, kTop);
    dmx::scene_start_at(kSceneBlue, kCentre);
    dmx::scene_stop_scene(kSceneBlue, Targets{ kTop.rows | kCentre.rows });
    frame();
    EXPECT_EQ(plays(kRowCentre), kNone);
    EXPECT_EQ(plays(kRowTop), kSceneRed);
    EXPECT_TRUE(px(0) == kRed && px(2) == kBlue);
    dmx::scene_stop_scene(kSceneBlue);
    EXPECT_EQ(plays(), kNone);
    EXPECT_EQ(plays(kRowTop), kSceneRed);
}

TEST(layers_lie_over_each_other_as_they_blend) {
    dmx::scene_start(kSceneRed);
    dmx::live_ride(at(1, kThird), edit({ { "effect", kFxBlue } }));
    frame();
    EXPECT_TRUE(px(2) == kBlue && px(0) == kRed);
    dmx::layer_level_set(1, 51);  // a fifth of it
    frame();
    EXPECT_TRUE(px(2) == (Rgb{ 160, 0, 30 }));
    dmx::layer_blend_set(1, config::kBlendAdd);
    frame();
    EXPECT_TRUE(px(2) == (Rgb{ 200, 0, 30 }));
    dmx::live_ride(at(1, kThird), colours({ kRed }));
    dmx::layer_level_set(1, 255);
    frame();
    EXPECT_TRUE(px(2) == (Rgb{ 255, 0, 0 }));  // and no further
    dmx::layer_blend_set(1, config::kBlendMax);
    frame();
    EXPECT_TRUE(px(2) == kRed);
    dmx::live_ride(at(1, kThird), colours({ Rgb{ 51, 20, 0 } }));
    dmx::layer_blend_set(1, config::kBlendMask);
    frame();
    EXPECT_TRUE(px(2) == (Rgb{ 40, 0, 0 }) && px(0) == kRed);
    dmx::layer_level_set(1, 0);
    frame();
    EXPECT_TRUE(px(2) == kRed);
    dmx::layer_blend_set(1, 9);  // none of them
    dmx::layer_level_set(9, 0);
    EXPECT_EQ(dmx::layer(1).blend, config::kBlendMask);
    EXPECT_EQ(dmx::layer(9).dim, 0);
    dmx::scene_stop_at(at(1));
    EXPECT_EQ(plays(kRowThird, 1), kNone);
    EXPECT_EQ(plays(), kSceneRed);
}

// ── Crossfades ──────────────────────────────────────────────────────────────

TEST(another_look_crossfades_and_a_dragged_colour_follows_the_hand) {
    dmx::fade_set(1000);
    dmx::scene_start_at(kSceneRed, kAll, 0);
    frame();
    EXPECT_TRUE(px(0) == kRed);
    dmx::live_ride(kAll, edit({ { "palette", kPalGreen } }));
    frame();
    EXPECT_TRUE(px(0) == kRed);  // the fade starts from what it shows
    later(500);
    EXPECT_TRUE(px(0) == (Rgb{ 100, 90, 0 }));
    // A drag moves the colour it fades to; the fade carries on.
    dmx::live_ride(kAll, colours({ Rgb{ 0, 0, 200 } }), 0);
    frame();
    EXPECT_TRUE(px(0) == (Rgb{ 100, 0, 100 }));
    later(600);
    EXPECT_TRUE(px(0) == (Rgb{ 0, 0, 200 }));
    // The shape is always at once.
    dmx::live_ride(kAll, edit({ { "generator", config::kSceneFxSolid }, { "speed", 90 } }));
    dmx::scene_start_at(kSceneChase, kAll, 0);
    frame();
    dmx::live_ride(kAll, edit({ { "param", 20 } }));
    frame();
    size_t lit = 0;
    for (size_t i = 0; i < kPixels; ++i)
        lit += !(px(0, i) == kDark);
    EXPECT_TRUE(lit > 10);
}

TEST(a_change_in_mid_fade_starts_from_the_picture) {
    dmx::fade_set(1000);
    dmx::scene_start_at(kSceneRed, kAll, 0);
    frame();
    dmx::live_ride(kAll, edit({ { "palette", kPalGreen } }));
    frame();
    later(500);
    EXPECT_TRUE(px(0) == (Rgb{ 100, 90, 0 }));
    dmx::live_ride(kAll, colours({ Rgb{ 0, 0, 200 } }));  // half way: another tap
    frame();
    EXPECT_TRUE(px(0) == (Rgb{ 100, 90, 0 }));  // not full green
    later(500);
    EXPECT_TRUE(px(0) == (Rgb{ 50, 45, 100 }));
    later(600);
    EXPECT_TRUE(px(0) == (Rgb{ 0, 0, 200 }));

    // The same on a group.
    dmx::scene_stop_at(kAll, 0);
    dmx::live_clear(kAll);
    dmx::scene_start_at(kSceneTop, kAll, 0);
    later(1100);
    EXPECT_TRUE(px(0) == kRed);
    dmx::live_ride(kTop, edit({ { "palette", kPalGreen } }));
    frame();
    EXPECT_TRUE(px(0) == kRed);
    later(500);
    EXPECT_TRUE(px(0) == (Rgb{ 100, 90, 0 }));
    dmx::live_ride(kTop, colours({ Rgb{ 0, 0, 200 } }));
    frame();
    EXPECT_TRUE(px(1, kLast) == (Rgb{ 100, 90, 0 }));
    later(500);
    EXPECT_TRUE(px(1, kLast) == (Rgb{ 50, 45, 100 }));
}

// A change on a group leaves the fade of the others alone.
TEST(each_fixture_has_its_own_crossfade) {
    dmx::fade_set(1000);
    dmx::scene_start_at(kSceneRed, kAll, 0);
    frame();
    dmx::scene_start(kSceneBlue);
    frame();
    later(500);
    EXPECT_TRUE(px(0) == (Rgb{ 100, 0, 75 }) && px(2) == (Rgb{ 100, 0, 75 }));
    dmx::live_ride(kThird, edit({ { "effect", kFxRed } }));
    frame();
    EXPECT_TRUE(px(2) == (Rgb{ 100, 0, 75 }));
    later(500);
    EXPECT_TRUE(px(0) == kBlue);
    EXPECT_TRUE(px(2) == (Rgb{ 150, 0, 38 }));
    later(500);
    EXPECT_TRUE(px(2) == kRed);
    dmx::scene_start_at(kSceneChase, kAll, 0);  // a cut ends what runs
    frame();
    EXPECT_EQ(head(2) < 0 ? 0 : 1, head(0) < 0 && head(1) < 0 ? 1 : 0);
}

// The picture it leaves goes on moving.
TEST(a_fade_leaves_a_picture_that_moves) {
    shim::set_time_us(3'600'000'000);
    dmx::fade_set(1000);
    dmx::live_ride(kThird, edit({ { "effect", kFxChase } }), 0);
    frame();
    dmx::live_ride(kThird, edit({ { "effect", kFxBlue } }));
    frame();
    EXPECT_EQ(px(2, 0).r, 200);
    later(300);
    EXPECT_EQ(px(2, 0).r, 0);
    EXPECT_TRUE(px(2, 30).r > 100 && px(2, 0).b > 20);
}

TEST(a_fade_under_a_master_dims_once) {
    dmx::fade_set(1000);
    dmx::scene_start_at(kSceneTop, kAll, 0);
    dmx::grand_set(dmx::kMasterFull / 2);
    frame();
    EXPECT_TRUE(px(0) == (Rgb{ 100, 0, 0 }));
    dmx::scene_start_at(kSceneBlue, kTop);  // the fixtures fade from their picture
    frame();
    EXPECT_TRUE(px(0) == (Rgb{ 100, 0, 0 }));
    dmx::blackout_set(true);
    later(500);
    EXPECT_TRUE(px(0) == kDark);
    dmx::scene_start_at(kSceneRed, kTop);  // from the dark: where the fade was, not from black
    later(16);
    dmx::blackout_set(false);
    frame();
    EXPECT_TRUE(px(0) == (Rgb{ 50, 0, 37 }));
}

// ── Triggers ────────────────────────────────────────────────────────────────

TEST(a_trigger_cuts_in_and_leaves_no_trace) {
    dmx::fade_set(1000);
    dmx::scene_start_at(kSceneRed, kAll, 0);
    dmx::live_ride(kAll, edit({ { "speed", 90 } }));
    frame();
    dmx::trigger_press(kTrigBlue);
    frame();
    EXPECT_TRUE(px(0) == kBlue && px(2) == kBlue);  // at once, whatever the fade time
    EXPECT_EQ(plays(), kSceneRed);                  // it is not what plays
    EXPECT_EQ(dmx::triggers_on(), 1u << kTrigBlue);
    dmx::trigger_press(kTrigCentre);  // over the first
    frame();
    constexpr Rgb kWhite{ 255, 255, 255 };
    EXPECT_TRUE(px(0, 0) == kWhite && px(1, kBar - 1) == kWhite && px(0, kBar) == kBlue);
    dmx::trigger_release(kTrigBlue);
    frame();
    EXPECT_TRUE(px(0, 0) == kWhite && px(0, kBar) == kRed);
    dmx::trigger_release(kTrigCentre);
    dmx::trigger_release(kTrigCentre);  // once is enough
    frame();
    EXPECT_TRUE(px(0) == kRed);
    EXPECT_EQ(dmx::triggers_on(), 0u);
    EXPECT_EQ(ridden().speed, 90);

    // A crossfade under way carries on where it would be.
    dmx::live_ride(kAll, edit({ { "palette", kPalGreen } }));
    frame();
    dmx::trigger_press(kTrigBlue);
    later(500);
    EXPECT_TRUE(px(0) == kBlue);
    dmx::trigger_release(kTrigBlue);
    frame();
    EXPECT_TRUE(px(0) == (Rgb{ 100, 90, 0 }));
}

TEST(a_scene_thrown_gives_back_what_played) {
    dmx::scene_start(kSceneTop);
    dmx::trigger_press(kTrigScene);
    frame();
    EXPECT_TRUE(px(0) == kBlue && px(2) == kBlue);
    EXPECT_EQ(plays(), kNone);
    dmx::trigger_release(kTrigScene);
    frame();
    EXPECT_TRUE(px(0) == kRed && px(2) == kDark);
    config::Trigger t = config::get_trigger(kTrigScene);
    t.groups          = 1u << 2;  // on group Third, over the time it says
    t.fade_in = t.fade_out = 1000;
    config::set_trigger(kTrigScene, t);
    dmx::trigger_press(kTrigScene);
    frame();
    later(500);
    EXPECT_TRUE(px(0) == kRed && px(2) == (Rgb{ 0, 0, 75 }));
    later(500);
    EXPECT_TRUE(px(2) == kBlue);
    dmx::trigger_release(kTrigScene);
    frame();
    later(500);
    EXPECT_TRUE(px(2) == (Rgb{ 0, 0, 75 }));
}

TEST(a_toggle_stays_until_it_is_pressed_again) {
    config::Trigger t = config::get_trigger(kTrigBlue);
    t.mode            = config::kTriggerToggle;
    t.fade_out        = 400;
    config::set_trigger(kTrigBlue, t);
    dmx::trigger_press(kTrigBlue);
    dmx::trigger_release(kTrigBlue);  // the button is up
    later(3 * dmx::kHoldMs);
    EXPECT_TRUE(px(0) == kBlue);
    dmx::trigger_press(kTrigBlue);
    EXPECT_EQ(dmx::triggers_on(), 0u);
    later(200);
    EXPECT_TRUE(px(0) == (Rgb{ 0, 0, 75 }));
    later(200);
    EXPECT_TRUE(px(0) == kDark);
    dmx::trigger_press(kTrigBlue);
    dmx::trigger_release(kTrigBlue, true);  // off, whatever it is
    EXPECT_EQ(dmx::triggers_on(), 0u);
}

TEST(a_trigger_that_plays_once_ends_by_itself) {
    config::Trigger t = trigger("Sweep", kFxChase);
    t.mode            = config::kTriggerOnce;
    t.fixture_mode    = config::kFixtureModeChain;
    t.blend           = config::kBlendAdd;
    t.length          = 300;
    t.fade_out        = 100;
    config::set_trigger(kTrigBlue, t);
    dmx::scene_start(kSceneBlue);
    shim::advance_ms(137);  // wherever the show clock is
    dmx::trigger_press(kTrigBlue);
    frame();
    EXPECT_TRUE(px(0, 0) == (Rgb{ 200, 0, 150 }) && px(0, 30) == kBlue);  // from its start
    later(100);
    EXPECT_TRUE(px(0, 30) == (Rgb{ 200, 0, 150 }) && px(0, 0) == kBlue);
    const uint32_t rev = dmx::show_revision();
    later(250);
    EXPECT_EQ(dmx::triggers_on(), 0u);
    EXPECT_TRUE(dmx::show_revision() != rev);
    EXPECT_TRUE(px(1, 45) == (Rgb{ 100, 0, 150 }));  // half gone, still on its way
    later(100);
    for (size_t o = 0; o < kOutputs; ++o)
        for (size_t i = 0; i < kPixels; ++i)
            EXPECT_TRUE(px(o, i) == kBlue);
}

TEST(a_trigger_strobes_the_look_or_over_it) {
    config::Trigger t = config::get_trigger(kTrigCentre);
    t.strobe_hz10     = 100;
    config::set_trigger(kTrigCentre, t);
    config::Trigger mask = trigger("Mask", config::kSteadyEffect, (1u << 1) | (1u << 2));
    mask.blend           = config::kBlendMask;
    mask.strobe_hz10     = 50;
    config::set_trigger(kTrigBlue, mask);
    dmx::scene_start(kSceneRed);
    dmx::trigger_press(kTrigCentre);
    int white = 0, dark = 0;
    for (int i = 0; i < 100; ++i) {  // one second
        frame();
        white += px(0) == (Rgb{ 255, 255, 255 });
        dark  += px(0) == kDark;
        EXPECT_TRUE(px(0, kBar) == kRed);
        shim::advance_ms(10);
    }
    EXPECT_EQ(white, 30);  // 30 ms out of 100, from the moment it is pressed
    EXPECT_EQ(dark, 70);
    dmx::trigger_release(kTrigCentre);
    dmx::trigger_press(kTrigBlue);
    int red = 0;
    for (int i = 0; i < 100; ++i) {
        frame();
        red += px(2) == kRed;
        EXPECT_TRUE(px(2) == kRed || px(2) == kDark);
        EXPECT_TRUE(px(0, kBar) == kRed);
        shim::advance_ms(10);
    }
    EXPECT_EQ(red, 15);
}

TEST(only_so_many_triggers_and_the_last_ones_win) {
    while (config::add_trigger(trigger("More", kFxRed)) >= 0) {}
    EXPECT_EQ(config::num_triggers(), config::kMaxTriggers);
    for (uint8_t i = 0; i < 9; ++i)
        dmx::trigger_press(i == 0 ? uint8_t{ kTrigBlue } : static_cast<uint8_t>(i + 5));
    EXPECT_EQ(dmx::triggers_on(), 0xFFu << 6);  // the first one made room
    dmx::trigger_press(7);                      // the same one again is not two
    EXPECT_EQ(dmx::triggers_on(), 0xFFu << 6);
    dmx::trigger_press(200);
    dmx::trigger_release(200);  // nobody's
    EXPECT_EQ(dmx::triggers_on(), 0xFFu << 6);
    config::delete_trigger(7);
    dmx::trigger_list_edited(config::SceneEdit::Delete, 7);
    EXPECT_EQ(dmx::triggers_on(), 0x7Fu << 6);
    config::move_trigger(6, 0);
    dmx::trigger_list_edited(config::SceneEdit::Move, 6, 0);
    EXPECT_EQ(dmx::triggers_on(), (0x3Fu << 7) | 1u);
}

// The page that held it is gone: nobody says so again.
TEST(a_trigger_nobody_holds_any_more_ends) {
    dmx::scene_start(kSceneRed);
    dmx::trigger_press(kTrigBlue);
    later(dmx::kHoldMs - 100);
    EXPECT_TRUE(px(0) == kBlue);
    dmx::trigger_keep(kTrigBlue);  // still down
    dmx::trigger_keep(kTrigCentre);
    later(dmx::kHoldMs - 100);
    EXPECT_TRUE(px(0) == kBlue);
    const uint32_t rev = dmx::show_revision();
    later(200);
    EXPECT_TRUE(px(0) == kRed);
    EXPECT_TRUE(dmx::show_revision() != rev);
    dmx::trigger_press(kTrigBlue, true);  // the box's own button
    later(3 * dmx::kHoldMs);
    EXPECT_TRUE(px(0) == kBlue);
}

// ── Levels, tempo ───────────────────────────────────────────────────────────

TEST(levels_multiply_from_the_grand_master_to_the_groups) {
    dmx::scene_start(kSceneRed);
    dmx::grand_set(dmx::kMasterFull / 2);
    dmx::group_master_set(1u << 0, dmx::kMasterFull / 2);
    dmx::group_master_set(1u << 1, dmx::kMasterFull / 2);
    frame();
    EXPECT_TRUE(px(2, kBar) == (Rgb{ 100, 0, 0 }));
    EXPECT_TRUE(px(0, kBar) == (Rgb{ 50, 0, 0 }));
    EXPECT_TRUE(px(0, 0) == (Rgb{ 25, 0, 0 }));
    EXPECT_EQ(dmx::grand_effective(), dmx::kMasterFull / 2);
    EXPECT_EQ(dmx::group_master_local(1), dmx::kMasterFull / 2);
    EXPECT_EQ(dmx::group_master_local(config::kMaxGroups), dmx::kMasterFull);
    dmx::group_blackout_set(1u << 1, true);
    EXPECT_EQ(dmx::group_blackout_local(), 1u << 1);
    frame();
    EXPECT_TRUE(px(0, 0) == kDark && px(0, kBar) == (Rgb{ 50, 0, 0 }));
    dmx::group_blackout_set(1u << 1, false);
    dmx::group_strobe_set(1u << 1, 255);
    EXPECT_EQ(dmx::group_strobe_local(1), 250);
    EXPECT_EQ(dmx::group_strobe_local(config::kMaxGroups), 0);
}

TEST(the_tempo_bends_every_effect_and_a_beat_lines_them_up) {
    shim::set_time_us(3'600'000'000);                          // a whole number of laps
    dmx::live_ride(kThird, edit({ { "effect", kFxChase } }));  // 0.1 LED a ms
    frame();
    EXPECT_EQ(head(2), 0);
    later(50);
    EXPECT_EQ(head(2), 5);
    dmx::tempo_set(2 * dmx::kTempoAsStored);
    frame();
    EXPECT_EQ(head(2), 5);
    later(50);
    EXPECT_EQ(head(2), 15);
    dmx::freeze_set(true);
    EXPECT_TRUE(dmx::frozen());
    later(5000);
    EXPECT_EQ(head(2), 15);
    dmx::freeze_set(false);
    dmx::tempo_set(0);
    later(5000);
    EXPECT_EQ(head(2), 15);
    dmx::tempo_set(9999);
    EXPECT_EQ(dmx::tempo(), dmx::kTempoMax);
    // The show clock is at 150 ms of a beat of 500: a tap brings it back to 0.
    dmx::tempo_set(dmx::kTempoAsStored);
    dmx::tempo_beat();
    frame();
    EXPECT_EQ(head(2), 0);
    later(70);
    EXPECT_EQ(head(2), 7);
}

TEST(a_place_that_takes_up_a_motion_falls_in_step_with_the_others) {
    shim::set_time_us(7'200'000'000);
    dmx::live_ride(kThird, edit({ { "effect", kFxChase } }));
    frame();
    dmx::live_ride(kThird, edit({ { "speed", 217 } }));  // about five times as fast
    frame();
    const int start = head(2);
    later(50);
    EXPECT_EQ((head(2) - start + static_cast<int>(kPixels)) % static_cast<int>(kPixels), 25);
    dmx::live_ride(kThird, edit({ { "speed", 0 } }));
    frame();
    dmx::live_ride(kTop, edit({ { "effect", kFxChase }, { "speed", 0 } }));  // as long twice
    later(30);
    const int top = head(0) >= 0 ? head(0) : head(1) + static_cast<int>(kPixels);
    EXPECT_EQ((top + 1) / 2, head(2));  // two LEDs long
}

// ── Along with another box ──────────────────────────────────────────────────

TEST(a_box_that_goes_along_keeps_the_clocks_it_is_given) {
    dmx::live_ride(kThird, edit({ { "effect", kFxChase } }));  // 0.1 LED a ms, a lap in 600
    frame();
    // Far from its own: it jumps there, and the motions with it.
    dmx::clocks_keep({ 72'070, 500 });
    frame();
    EXPECT_EQ(head(2), 7);
    later(50);
    EXPECT_EQ(head(2), 12);
    EXPECT_EQ(dmx::clocks().show, 72'120u);
    EXPECT_EQ(dmx::clocks().flash, 550u);
    // A little ahead: caught up with. A little behind: waited for.
    dmx::clocks_keep({ 72'150, 550 });
    frame();
    EXPECT_EQ(head(2), 15);
    dmx::clocks_keep({ 72'110, 550 });
    later(20);
    EXPECT_EQ(head(2), 15);
    later(20);
    EXPECT_EQ(head(2), 15);
    later(20);
    EXPECT_EQ(head(2), 17);
    // Neither puts a motion back in step whose speed was ridden.
    dmx::live_ride(kThird, edit({ { "speed", 217 } }));  // about five times as fast
    frame();
    later(100);
    const int before = head(2);
    dmx::clocks_keep({ dmx::clocks().show + 10, 550 });
    frame();
    EXPECT_EQ((head(2) - before + static_cast<int>(kPixels)) % static_cast<int>(kPixels), 5);
    // Held, time that is waited for would never come: it goes back, and that
    // motion with it.
    dmx::freeze_set(true);
    dmx::clocks_keep({ dmx::clocks().show - 20, 550 });
    frame();
    EXPECT_EQ((before - head(2) + static_cast<int>(kPixels)) % static_cast<int>(kPixels), 5);
    later(5000);
    EXPECT_EQ((before - head(2) + static_cast<int>(kPixels)) % static_cast<int>(kPixels), 5);
    dmx::freeze_set(false);
}

TEST(the_tempo_and_the_beat_are_on_the_clock_at_once) {
    dmx::clocks_keep({ 100'180, 0 });
    dmx::tempo_beat();
    EXPECT_EQ(dmx::clocks().show, 100'000u);
    dmx::tempo_set(2 * dmx::kTempoAsStored);
    shim::advance_ms(130);
    EXPECT_EQ(dmx::clocks().show, 100'260u);
    dmx::tempo_beat();
    EXPECT_EQ(dmx::clocks().show, 100'500u);
    dmx::freeze_set(true);
    shim::advance_ms(5000);
    EXPECT_EQ(dmx::clocks().show, 100'500u);
    EXPECT_EQ(dmx::clocks().flash, 5'130u);
}

TEST(the_strobes_of_two_boxes_flash_together) {
    dmx::scene_start(kSceneRed);
    dmx::strobe_set(50);  // 30 ms of light every 200
    dmx::clocks_keep({ dmx::clocks().show, 1'000'010 });
    frame();
    EXPECT_TRUE(px(0) == kRed);
    later(100);
    EXPECT_TRUE(px(0) == kDark);
    dmx::clocks_keep({ dmx::clocks().show, 2'000'000 });
    frame();
    EXPECT_TRUE(px(0) == kRed);
}

// ── Stored as a scene ───────────────────────────────────────────────────────

// Stores what plays, stops it, and plays the scene: the same picture?
void expect_same_when_played(const char* name) {
    static Rgb was[kOutputs][kPixels];
    dmx::freeze_set(true);  // both at the same instant
    frame();
    for (size_t o = 0; o < kOutputs; ++o)
        for (size_t i = 0; i < kPixels; ++i)
            was[o][i] = px(o, i);
    const char* why = "";
    const int n     = dmx::live_store(name, &why);
    EXPECT_TRUE(why == nullptr);
    EXPECT_EQ(n, static_cast<int>(config::num_scenes()) - 1);
    EXPECT_STREQ(config::get_scene(static_cast<size_t>(n)).name, name);
    dmx::scene_stop();
    dmx::scene_start(static_cast<uint8_t>(n));
    frame();
    size_t other = 0;
    for (size_t o = 0; o < kOutputs; ++o)
        for (size_t i = 0; i < kPixels; ++i)
            other += !(px(o, i) == was[o][i]);
    EXPECT_EQ(other, 0u);
}

// Without a plan the outputs hang in rows, 6 LED pitches apart. A gradient down
// them goes from red to blue and back.
TEST(a_rig_shows_its_part_of_a_larger_stage) {
    config::Effect e = effect(config::kSceneFxGradient, Rgb{ 250, 0, 0 });
    e.num_colors     = 2;
    e.colors[1][2]   = 250;
    config::set_effect(kFxChase, e);
    config::Scene sc    = config::get_scene(kSceneChase);
    sc.parts[0].across  = config::make_across(config::kAcrossSweep, 90);
    sc.parts[0].palette = config::kNoPalette;
    config::set_scene(kSceneChase, sc);
    const auto red  = [](size_t ch) { return px(ch, 30).r; };
    const auto blue = [](size_t ch) { return px(ch, 30).b; };

    dmx::scene_start(kSceneChase);
    frame();
    EXPECT_EQ(dmx::outline().count, 0);
    EXPECT_EQ(red(0), 250);
    EXPECT_TRUE(blue(1) > 200 && red(2) > 200);

    // As much again above them, for another box: these are the second half.
    dmx::Outline o;
    o.count = 4;
    for (size_t k = 0; k < 4; ++k) {
        o.corner[k][0] = k % 2 ? 60 * 4 : 0;
        o.corner[k][1] = k < 2 ? -12 * 4 : 12 * 4;
    }
    dmx::outline_set(o);
    frame();
    EXPECT_EQ(dmx::outline().count, 4);
    EXPECT_TRUE(blue(0) > 200 && red(0) < 50);
    EXPECT_TRUE(blue(1) > 100 && red(1) > 100);
    EXPECT_TRUE(red(2) > 200 && blue(2) < 50);
    const Rgb middle = px(1, 30);
    // While something else is thrown, and through a ride, it stays.
    dmx::trigger_press(kTrigScene);
    frame();
    dmx::trigger_release(kTrigScene);
    dmx::live_ride(kAll, edit({ { "speed", 0 } }));
    frame();
    EXPECT_TRUE(px(1, 30) == middle);
    // A scene is on this rig alone unless it is started on the larger one.
    dmx::scene_start(kSceneChase);
    frame();
    EXPECT_EQ(dmx::outline().count, 0);
    EXPECT_EQ(red(0), 250);
    dmx::scene_start_at(kSceneChase, kAll, 0, o);
    frame();
    EXPECT_TRUE(px(1, 30) == middle);
    // On a group, one leaves what everything shows as it is.
    dmx::scene_start_at(kSceneRed, kTop);
    frame();
    EXPECT_EQ(dmx::outline().count, 4);
    dmx::scene_stop_at(kTop);
    dmx::outline_set(dmx::Outline{});
    frame();
    EXPECT_EQ(red(0), 250);
}

TEST(what_plays_is_stored_as_a_scene) {
    dmx::scene_start(kSceneBlue);
    dmx::live_ride(kTop, edit({ { "palette", kPalGreen } }));
    dmx::live_ride(kCentre, edit({ { "effect", kFxRed } }));
    dmx::live_ride(at(2, kThird), edit({ { "effect", kFxRed } }));
    dmx::layer_blend_set(2, config::kBlendAdd);
    dmx::layer_level_set(2, 100);
    expect_same_when_played("Both");
    // Only what is in the banks was asked for: nothing joined them.
    const auto& sc = config::get_scene(kSceneCount);
    EXPECT_EQ(sc.num_parts, 4);
    EXPECT_EQ(sc.parts[0].row, config::kRowEverything);
    EXPECT_EQ(sc.parts[0].effect, kFxBlue);
    EXPECT_EQ(sc.parts[1].row, kRowTop);
    EXPECT_EQ(sc.parts[1].effect, config::kSameEffect);
    EXPECT_EQ(config::part_palette(sc.parts[1]), kPalGreen);
    EXPECT_EQ(sc.parts[2].row, kRowCentre);
    EXPECT_EQ(sc.parts[2].effect, kFxRed);
    EXPECT_EQ(config::part_layer(sc.parts[3]), 2);
    EXPECT_EQ(sc.layers[2].blend, config::kBlendAdd);
    EXPECT_EQ(sc.layers[2].dim, 155);
    EXPECT_EQ(config::num_effects(), static_cast<size_t>(kFxCount));
    EXPECT_EQ(config::num_palettes(), 2u);
}

TEST(a_tuned_look_brings_its_effect_and_its_colours_along) {
    dmx::scene_start(kSceneChase);
    dmx::live_ride(kAll, edit({ { "param", 9 }, { "speed", 160 }, { "reverse", 1 } }));
    dmx::live_ride(kTop, colours({ kBlue, kGreen }));
    expect_same_when_played("Mine");
    EXPECT_EQ(config::num_effects(), kFxCount + 1u);
    EXPECT_EQ(config::num_palettes(), 3u);
    const auto& fx = config::get_effect(kFxCount);
    EXPECT_STREQ(fx.name, "Mine");
    EXPECT_EQ(fx.param, 9);
    EXPECT_TRUE(fx.speed > 50);
    EXPECT_EQ(config::effect_num_colors(fx), 1);
    EXPECT_EQ(config::palette_num_colors(config::get_palette(2)), 2);
    const auto& sc = config::get_scene(kSceneCount);
    EXPECT_EQ(sc.num_parts, 2);
    EXPECT_TRUE(config::scene_reverse_of(sc.parts[0].fixture_mode));
    EXPECT_EQ(config::part_palette(sc.parts[0]), kNone);
    EXPECT_EQ(sc.parts[1].effect, config::kSameEffect);
    EXPECT_EQ(config::part_palette(sc.parts[1]), 2);
    // Stored once more, it finds them there.
    expect_same_when_played("Again");
    EXPECT_EQ(config::num_effects(), kFxCount + 1u);
    EXPECT_EQ(config::num_palettes(), 3u);
}

// Two looks tuned apart are two effects, and two palettes: the second has its
// number, after a name cut between two characters.
TEST(looks_stored_together_are_told_apart_by_a_number) {
    dmx::live_ride(kTop, edit({ { "effect", kFxChase } }));
    dmx::live_ride(kThird, edit({ { "effect", kFxChase } }));
    dmx::live_ride(kTop, edit({ { "param", 9 } }));
    dmx::live_ride(kThird, edit({ { "param", 5 } }));
    dmx::live_ride(kTop, colours({ kBlue }));
    dmx::live_ride(kThird, colours({ kGreen, kRed }));
    expect_same_when_played("Nuits d'été");  // 13 bytes, 12 before a number
    EXPECT_EQ(config::num_effects(), kFxCount + 2u);
    EXPECT_STREQ(config::get_effect(kFxCount).name, "Nuits d'été");
    EXPECT_STREQ(config::get_effect(kFxCount + 1).name, "Nuits d'ét 2");
    EXPECT_EQ(config::num_palettes(), 4u);
    EXPECT_STREQ(config::get_palette(2).name, "Nuits d'été");
    EXPECT_STREQ(config::get_palette(3).name, "Nuits d'ét 2");
}

TEST(a_look_that_crosses_the_stage_is_stored_with_its_way) {
    dmx::scene_start(kSceneChase);
    dmx::live_ride(kAll, edit({ { "across", config::kAcrossSweep }, { "turn", 300 } }));
    dmx::live_ride(kThird, edit({ { "effect", kFxChase },
                                  { "across", config::kAcrossRadar },
                                  { "x", 40 },
                                  { "phaser_only", 1 },
                                  { "wave", config::kPhaserPwm },
                                  { "spread", 16 } }));
    expect_same_when_played("Across");
    const auto& sc = config::get_scene(kSceneCount);
    EXPECT_EQ(sc.num_parts, 2);
    EXPECT_EQ(config::across_shape(sc.parts[0].across), config::kAcrossSweep);
    EXPECT_EQ(config::across_turn(sc.parts[0].across), 300);
    EXPECT_EQ(config::across_shape(sc.parts[1].across), config::kAcrossRadar);
    EXPECT_EQ(config::across_x(sc.parts[1].across), 40);
    EXPECT_TRUE(config::across_phaser_only(sc.parts[1].across));
}

TEST(a_phaser_let_go_of_leaves_nothing_to_store) {
    dmx::scene_start(kSceneChase);
    dmx::live_ride(kAll,
                   edit({ { "wave", config::kPhaserSin }, { "rate", 20 }, { "spread", 16 } }));
    dmx::live_ride(kAll, edit({ { "wave", -1 } }));
    expect_same_when_played("As it was");
    EXPECT_EQ(config::num_effects(), static_cast<size_t>(kFxCount));
    EXPECT_EQ(config::get_scene(kSceneCount).parts[0].effect, kFxChase);
}

TEST(colours_alone_are_stored_without_an_effect) {
    dmx::live_ride(kAll, edit({ { "palette", kPalGreen } }));
    expect_same_when_played("Wash");
    EXPECT_EQ(config::get_scene(kSceneCount).parts[0].effect, config::kSteadyEffect);
    EXPECT_EQ(config::num_effects(), static_cast<size_t>(kFxCount));
    // A bank edit leaves it alone.
    config::delete_effect(kFxChase);
    EXPECT_EQ(config::get_scene(kSceneCount).parts[0].effect, config::kSteadyEffect);
    // Two colours blended, and pulsing: there is something to remember now.
    dmx::live_ride(kAll, colours({ kBlue, kRed }));
    dmx::live_ride(kAll, edit({ { "wave", config::kPhaserSin }, { "rate", 0 }, { "spread", 40 } }));
    expect_same_when_played("Pulse");
    const auto& fx = config::get_effect(config::num_effects() - 1);
    EXPECT_EQ(fx.generator, config::kSceneFxGradient);
    EXPECT_EQ(fx.ph_wave, config::kPhaserSin);
}

TEST(groups_are_stored_in_the_order_they_cover_each_other) {
    dmx::scene_start(kSceneTop);
    dmx::live_ride(kCentre, edit({ { "effect", kFxBlue } }));  // over two bars of Top
    expect_same_when_played("Centre on top");
    EXPECT_EQ(config::get_scene(kSceneCount).parts[1].row, kRowCentre);
    dmx::scene_stop();
    dmx::live_ride(kCentre, edit({ { "effect", kFxBlue } }));
    dmx::live_ride(kTop, edit({ { "effect", kFxRed } }));  // and the other way round
    expect_same_when_played("Top");
    EXPECT_EQ(config::get_scene(kSceneCount + 1).parts[1].row, kRowTop);
}

TEST(nothing_is_stored_when_there_is_no_room_or_nothing_plays) {
    const char* why = nullptr;
    EXPECT_EQ(dmx::live_store("Dark", &why), -1);
    EXPECT_STREQ(why, "nothing plays");
    dmx::scene_start(kSceneChase);
    dmx::live_ride(kAll, edit({ { "param", 9 } }));
    while (config::add_effect(effect(config::kSceneFxFire, kRed)) >= 0) {}
    EXPECT_EQ(dmx::live_store("Full", &why), -1);
    EXPECT_STREQ(why, "effect bank full");
    dmx::live_clear(kAll);
    dmx::live_ride(kAll, colours({ kBlue }));
    while (config::add_palette(config::Palette{}) >= 0) {}
    EXPECT_EQ(dmx::live_store("Full", &why), -1);
    EXPECT_STREQ(why, "palette bank full");
    dmx::live_clear(kAll);
    while (config::add_scene(config::make_scene("More", 0)) >= 0) {}
    EXPECT_EQ(dmx::live_store("Full", &why), -1);
    EXPECT_STREQ(why, "scene list full");
    EXPECT_EQ(config::num_scenes(), config::kMaxScenes);
}

TEST(a_scene_holds_twelve_looks_and_no_more) {
    static config::GroupsConfig bars;  // a group for each of thirteen bars
    bars       = config::GroupsConfig{};
    bars.count = 13;
    for (uint8_t g = 0; g < bars.count; ++g) {
        bars.groups[g].count      = 1;
        bars.groups[g].members[0] = { static_cast<uint8_t>(g / 5), static_cast<uint8_t>(g % 5) };
    }
    config::set_groups(bars);
    dmx::live_ride(dmx::on_groups(0xFFF), edit({ { "effect", kFxBlue } }));
    expect_same_when_played("Twelve");
    EXPECT_EQ(config::get_scene(kSceneCount).num_parts, 12);
    dmx::live_ride(dmx::on_groups(1u << 12), edit({ { "effect", kFxBlue } }));
    const char* why = "";
    EXPECT_EQ(dmx::live_store("Thirteen", &why), -1);
    EXPECT_STREQ(why, "more than 12 looks at once: a scene holds 12 parts");
    EXPECT_EQ(config::num_scenes(), kSceneCount + 1u);
}

TEST(live_looks_follow_their_effect_and_their_palette_through_list_edits) {
    dmx::live_ride(kAll, edit({ { "effect", kFxBlue } }));
    dmx::live_ride(kThird, edit({ { "palette", kPalGreen } }));
    dmx::live_ride(kCentre, edit({ { "effect", kFxChase } }));
    config::move_effect(kFxBlue, 0);
    dmx::effect_list_edited(config::SceneEdit::Move, kFxBlue, 0);
    EXPECT_EQ(ridden().bank, 0);
    frame();
    EXPECT_TRUE(px(0, kBar) == kBlue);
    config::delete_effect(0);
    dmx::effect_list_edited(config::SceneEdit::Delete, 0);
    frame();
    EXPECT_EQ(plays(), kNone);  // the effect it was is gone
    EXPECT_TRUE(px(0, kBar) == kDark);
    EXPECT_EQ(plays(kRowCentre), dmx::kLiveLook);
    EXPECT_TRUE(px(2) == kGreen);  // a colour with nothing under it is a wash
    config::delete_palette(kPalGreen);
    dmx::palette_list_edited(config::SceneEdit::Delete, kPalGreen);
    EXPECT_EQ(plays(kRowThird), kNone);
    dmx::live_ride(kAll, edit({ { "effect", config::kBlackEffect } }));  // in no list
    dmx::effect_list_edited(config::SceneEdit::Delete, 0);
    EXPECT_EQ(ridden().bank, config::kBlackEffect);
    dmx::scene_start(kSceneTop);
    config::delete_scene(kSceneRed);
    dmx::scene_list_edited(config::SceneEdit::Delete, kSceneRed);
    EXPECT_EQ(plays(kRowTop), kSceneTop - 1);
    config::delete_scene(kSceneTop - 1);
    dmx::scene_list_edited(config::SceneEdit::Delete, kSceneTop - 1);
    EXPECT_EQ(plays(kRowTop), kNone);
}

TEST(every_change_of_the_show_is_counted) {
    uint32_t rev      = dmx::show_revision();
    const auto counts = [&](void (*change)()) {
        change();
        const uint32_t now = dmx::show_revision();
        EXPECT_TRUE(now != rev);
        rev = now;
    };
    counts([] { dmx::scene_start(kSceneRed); });
    counts([] { dmx::live_ride(kAll, edit({ { "palette", 0 } })); });
    counts([] { dmx::live_clear(kAll); });
    counts([] { dmx::trigger_press(0); });
    counts([] { dmx::trigger_release(0); });
    counts([] { dmx::grand_set(1000); });
    counts([] { dmx::layer_level_set(1, 100); });
    counts([] { dmx::group_master_set(1, 1000); });
    counts([] { dmx::layer_blend_set(1, config::kBlendAdd); });
    counts([] { dmx::blackout_toggle(); });
    counts([] { dmx::group_blackout_set(1, true); });
    counts([] { dmx::strobe_set(10); });
    counts([] { dmx::group_strobe_set(1, 10); });
    counts([] { dmx::tempo_set(900); });
    counts([] { dmx::freeze_set(true); });
    counts([] { dmx::fade_set(100); });
    counts([] { dmx::outline_set(dmx::Outline{}); });
    counts([] { dmx::scene_stop(); });
    frame();
    EXPECT_EQ(dmx::show_revision(), rev);
}

TEST(the_fade_time_of_the_hand_stands_over_the_configured_one) {
    auto g          = config::get_global();
    g.scene_fade_ms = 700;
    config::set_global(g);
    EXPECT_EQ(dmx::scene_fade_ms(), 700u);
    dmx::fade_set(1'000'000);
    EXPECT_EQ(dmx::scene_fade_ms(), config::kMaxSceneFadeMs);
    dmx::fade_set(0);
    EXPECT_EQ(dmx::scene_fade_ms(), 0u);
    dmx::fade_set(-1);
    EXPECT_EQ(dmx::scene_fade_ms(), 700u);
    dmx::fade_set(100);
    g.scene_fade_ms = 900;  // somebody sets it for good
    config::set_global(g);
    EXPECT_EQ(dmx::scene_fade_ms(), 900u);
}

// ── One colour at a time ────────────────────────────────────────────────────

TEST(one_colour_of_a_look_changes_and_the_others_stay) {
    config::Effect stripes = effect(config::kSceneFxStripes, kRed);
    stripes.param          = 12;  // LEDs a stripe
    stripes.num_colors     = 2;
    stripes.colors[1][2]   = 150;
    config::set_effect(kFxRed, stripes);
    config::set_scene(kSceneRed, config::make_scene("Red", kFxRed, 0, config::kFixtureModeChain));
    dmx::scene_start_at(kSceneRed, kThird);
    frame();
    EXPECT_TRUE(px(2) == kRed && px(2, kBar) == kBlue);
    dmx::live_ride(kThird, colour(1, 0, 180, 0), 0);
    frame();
    EXPECT_TRUE(px(2) == kRed && px(2, kBar) == kGreen);
    dmx::live_ride(kThird, colour(0, 0, dmx::kKeepComponent, 150), 0);  // its green is not said
    dmx::live_ride(kThird, colour(1, dmx::kKeepComponent, 90, dmx::kKeepComponent), 0);
    frame();
    EXPECT_TRUE(px(2) == kBlue && px(2, kBar) == (Rgb{ 0, 90, 0 }));
    dmx::live_ride(kThird, colour(1, -1, -1, -1), 0);  // given back
    frame();
    EXPECT_TRUE(px(2) == kBlue && px(2, kBar) == kBlue);
    // Over a palette put on by hand: that one of it, and one more past its end.
    dmx::live_ride(kThird, colours({ kRed }));
    dmx::live_ride(kThird, colour(1, 0, 180, 0), 0);
    EXPECT_EQ(ridden(kRowThird).num_colors, 2);
    frame();
    EXPECT_TRUE(px(2) == kRed && px(2, kBar) == kGreen);
}

TEST(a_colour_past_the_last_of_an_effect_adds_one_to_it) {
    config::Effect stripes = effect(config::kSceneFxStripes, kRed);
    stripes.param          = 12;
    stripes.num_colors     = 2;
    stripes.colors[1][2]   = 150;
    config::set_effect(kFxRed, stripes);
    config::set_scene(kSceneRed, config::make_scene("Red", kFxRed, 0, config::kFixtureModeChain));
    dmx::scene_start_at(kSceneRed, kThird);
    frame();
    EXPECT_TRUE(px(2, 2 * kBar) == kRed);  // two stripes, again
    dmx::live_ride(kThird, colour(2, 0, 180, 0), 0);
    frame();
    EXPECT_TRUE(px(2) == kRed && px(2, kBar) == kBlue && px(2, 2 * kBar) == kGreen);
    EXPECT_TRUE(px(2, 3 * kBar) == kRed);
}

TEST(colours_changed_one_by_one_are_stored_as_they_show) {
    dmx::scene_start(kSceneTop);
    dmx::live_ride(kAll, colour(0, 0, 0, 150), 0);
    const char* why = nullptr;
    const int at    = dmx::live_store("Kept", &why);
    EXPECT_EQ(at, kSceneCount);
    dmx::live_clear(kAll);
    dmx::scene_start(static_cast<uint8_t>(at));
    frame();
    EXPECT_TRUE(px(0) == kBlue && px(1) == kBlue && px(2) == kDark);
}

TEST(colours_from_osc_wait_for_a_look) {
    dmx::live_ride(kAll, colour(0, 0, 180, 0), 0, dmx::By::Osc);
    frame();
    EXPECT_TRUE(px(0) == kDark);  // nothing plays: a stream of colours lights nothing
    EXPECT_EQ(plays(), kNone);
    dmx::live_ride(kThird, colour(0, 0, 0, 150), 0, dmx::By::Osc);
    frame();
    EXPECT_TRUE(px(0) == kDark && px(2) == kDark);
    osc_scene(kSceneRed);
    frame();
    EXPECT_TRUE(px(0) == kGreen);  // the scene starts in them
    EXPECT_TRUE(px(2) == kBlue);   // and the group's are there over it
    EXPECT_EQ(plays(kRowThird), kNone);
    dmx::live_clear(kAll);
    dmx::scene_stop();
    dmx::live_ride(kAll, edit({ { "effect", kFxBlue } }), 0, dmx::By::Osc);  // an effect is a look
    frame();
    EXPECT_TRUE(px(0) == kBlue && px(2) == kBlue);
}

// ── Priorities ──────────────────────────────────────────────────────────────

TEST(every_order_is_a_strict_ranking_of_the_three) {
    using config::Source;
    constexpr Source kAllThree[] = { Source::Desk, Source::Live, Source::Pixels };
    for (uint8_t order = 0; order < config::kPriorityCount; ++order) {
        EXPECT_EQ(config::priority_from_id(config::kPriorityIds[order]), order);
        int wins = 0;
        for (const Source a : kAllThree)
            for (const Source b : kAllThree) {
                EXPECT_FALSE(config::outranks(order, a, b) && config::outranks(order, b, a));
                wins += config::outranks(order, a, b);
            }
        EXPECT_EQ(wins, 3);
        // The name says it: the first of it wins over the last.
        const char* id   = config::kPriorityIds[order];
        const auto named = [](const char* s) {
            return *s == 'd' ? Source::Desk : *s == 'o' ? Source::Live : Source::Pixels;
        };
        EXPECT_TRUE(config::outranks(order, named(id), named(std::strrchr(id, ',') + 1)));
    }
    EXPECT_EQ(config::priority_from_id("dmx"), -1);
    config::GlobalConfig g{};
    EXPECT_EQ(config::priority_order(g), 0);
    g.priority = 200;  // from a later firmware
    EXPECT_EQ(config::priority_order(g), 0);
}

TEST(the_order_decides_whose_colour_shows) {
    desk_on();
    desk({ kSceneRed, kGreen });
    EXPECT_TRUE(px(0) == kGreen);
    dmx::live_ride(kAll, colour(0, 0, 0, 150), 0, dmx::By::Osc);
    desk({ kSceneRed, kGreen });
    EXPECT_TRUE(px(0) == kGreen);  // the desk first
    desk({ kSceneRed });
    EXPECT_TRUE(px(0) == kBlue);  // it says nothing there: the live colour
    prefer("osc,dmx,pixels");
    desk({ kSceneRed, kGreen });
    EXPECT_TRUE(px(0) == kBlue);
    dmx::live_clear(kAll);
    desk({ kSceneRed, kGreen });
    EXPECT_TRUE(px(0) == kGreen);
    // On a group the same.
    desk({ kSceneRed, kDark, -1, kSceneTop });
    dmx::live_ride(kTop, edit({ { "palette", kPalGreen } }), 0);
    desk({ kSceneRed, kDark, kPalDesert, kSceneTop });
    EXPECT_TRUE(px(0) == kGreen);
    EXPECT_EQ(plays(kRowTop), kSceneTop);
}

TEST(the_desk_picks_looks_for_the_groups_levels_and_triggers) {
    dmx::scene_start(kSceneBlue);
    dmx::live_ride(at(1, kThird), edit({ { "effect", kFxRed } }));
    desk_on();
    desk({});
    EXPECT_TRUE(px(0) == kBlue && px(2) == kRed);
    desk({ -1, kDark, kPalGreen, -1, 255, 51, 127 });
    EXPECT_EQ(dmx::triggers_on(), 1u << kTrigBlue);
    EXPECT_TRUE(px(0, kBar) == kBlue && px(2) == kBlue);  // over all
    desk({ -1, kDark, kPalGreen, -1, 0, 51, 127 });
    EXPECT_EQ(dmx::triggers_on(), 0u);
    EXPECT_TRUE(px(0, kBar) == kGreen);
    EXPECT_TRUE(px(0, 0) == (Rgb{ 0, 90, 0 }));
    EXPECT_TRUE(px(2) == (Rgb{ 40, 0, 120 }));  // a fifth of layer 2
    EXPECT_EQ(plays(kRowTop), kNone);           // it starts nothing
    // The cable comes out: nothing of its stays down or dark, the looks do.
    desk({ -1, kDark, kPalGreen, -1, 255, 0, 0 });
    EXPECT_EQ(dmx::triggers_on(), 1u << kTrigBlue);
    shim::advance_ms(3100);
    frame();
    EXPECT_EQ(dmx::triggers_on(), 0u);
    EXPECT_TRUE(px(0, 0) == kGreen && px(2) == kRed);
    auto c    = config::get_control();
    c.enabled = 0;
    config::set_control(c);
    frame();
    EXPECT_TRUE(px(0, 0) == kBlue);
}

TEST(pixels_first_cover_a_look_while_they_arrive) {
    prefer("pixels,dmx,osc", 1000);
    dmx::scene_start_at(kSceneBlue, kAll, 0);
    frame();
    EXPECT_TRUE(px(0) == kBlue && px(1) == kBlue);
    EXPECT_EQ(dmx::hiding_outputs(), 0x07);
    pixels(0);
    later(500);
    EXPECT_TRUE(px(0).g > 30 && px(0).g < 60 && px(0).b > 60 && px(0).b < 90);  // halfway
    later(500);
    pixels(0);
    EXPECT_TRUE(px(0) == kNet);   // the network's
    EXPECT_TRUE(px(1) == kBlue);  // none for this one
    EXPECT_EQ(dmx::covered_outputs(), 0x01);
    EXPECT_EQ(dmx::hiding_outputs(), 0x06);
    EXPECT_EQ(plays(), kSceneBlue);  // it waits there
    EXPECT_EQ(dmx::active_scene(), kSceneBlue);
    // A scene that starts under the pixels does not show either.
    dmx::scene_start_at(kSceneRed, kTop, 0);
    pixels(0);
    EXPECT_TRUE(px(0) == kNet);
    EXPECT_EQ(plays(kRowTop), kSceneRed);
    dmx::scene_stop_at(kTop, 0);
    // The pixels stop: the look is back, over the same fade.
    later(3000);
    later(500);
    EXPECT_TRUE(px(0).g > 30 && px(0).g < 60 && px(0).b > 60 && px(0).b < 90);
    later(500);
    EXPECT_TRUE(px(0) == kBlue);
    EXPECT_EQ(dmx::covered_outputs(), 0);
}

TEST(pixels_between_the_desk_and_osc_cover_osc_alone) {
    prefer("dmx,pixels,osc");
    desk_on();
    osc_scene(kSceneBlue);
    pixels(0);
    EXPECT_TRUE(px(0) == kNet);
    desk({ -1, kDark, -1, kSceneTop });  // outputs 1 and 2
    pixels(0);
    EXPECT_TRUE(px(0) == kRed);
    pixels(2);
    EXPECT_TRUE(px(2) == kNet);  // still OSC's
    EXPECT_EQ(dmx::covered_outputs() & 0x04, 0x04);
}

TEST(pixels_first_cover_the_bars_of_a_group_too) {
    prefer("pixels,osc,dmx");
    dmx::scene_start(kSceneTop);
    frame();
    EXPECT_TRUE(px(0) == kRed && px(1) == kRed);
    pixels(1);
    EXPECT_TRUE(px(0) == kRed && px(1) == kNet);
    EXPECT_EQ(dmx::covered_outputs(), 0x02);
    EXPECT_EQ(dmx::hiding_outputs(), 0x01);
    EXPECT_EQ(dmx::active_scene(), kSceneTop);
    pixels(0);
    EXPECT_EQ(dmx::active_scene(), kNone);  // nothing of it shows
    prefer("dmx,osc,pixels");               // another order acts at once
    pixels(1);
    EXPECT_TRUE(px(0) == kRed && px(1) == kRed);
}

TEST(the_failsafe_ends_the_wait_for_the_pixels) {
    prefer("pixels,dmx,osc");
    auto g               = config::get_global();
    g.failsafe_mode      = config::kFailsafeBlackout;
    g.failsafe_timeout_s = 1;
    config::set_global(g);
    dmx::scene_start(kSceneBlue);
    pixels(0);
    EXPECT_TRUE(px(0) == kNet);
    later(1100);
    EXPECT_TRUE(px(0) == kBlue);  // not a second of dark in between
}

TEST(osc_leaves_the_places_of_a_desk_above_it) {
    desk_on();
    desk({ -1, kDark, -1, kSceneTop });
    osc_scene(kSceneBlue);
    osc_scene(kSceneBlue, kTop);
    desk({ -1, kDark, -1, kSceneTop });
    EXPECT_TRUE(px(0) == kRed && px(1) == kRed && px(2) == kBlue);  // the rest was free
    dmx::live_ride(kTop, edit({ { "effect", kFxBlue } }), 0, dmx::By::Osc);
    dmx::scene_stop_at(kAll, 0, dmx::By::Osc);
    desk({ -1, kDark, -1, kSceneTop });
    EXPECT_TRUE(px(0) == kRed && px(2) == kDark);
    EXPECT_EQ(plays(), kNone);
    dmx::scene_stop_scene(kSceneTop, kAll, 0, dmx::By::Osc);
    EXPECT_EQ(plays(kRowTop), kSceneTop);
    // The hand at the box takes any place.
    dmx::live_ride(kTop, edit({ { "effect", kFxBlue } }), 0);
    frame();
    EXPECT_TRUE(px(0) == kBlue);
    dmx::scene_start(kSceneBlue);
    desk({ -1, kDark, -1, kSceneTop });
    EXPECT_EQ(plays(kRowTop), kNone);
    // And so does OSC once the desk is gone.
    desk({});
    desk({ -1, kDark, -1, kSceneTop });
    shim::advance_ms(3100);
    frame();
    EXPECT_FALSE(dmx::control_live());
    osc_scene(kSceneBlue, kTop);
    frame();
    EXPECT_TRUE(px(0) == kBlue);
}

TEST(a_desk_below_osc_waits_and_comes_back) {
    prefer("osc,dmx,pixels");
    desk_on();
    osc_scene(kSceneTop);
    desk({ kSceneBlue });
    EXPECT_TRUE(px(0) == kRed && px(1) == kRed && px(2) == kBlue);
    desk({ kSceneChase });
    EXPECT_EQ(plays(kRowTop), kSceneTop);
    EXPECT_EQ(plays(), kSceneChase);
    desk({ kSceneBlue, kDark, -1, kSceneRed });  // nor does a scene of the desk's there
    EXPECT_EQ(plays(kRowTop), kSceneTop);
    dmx::scene_stop_at(kAll, 0, dmx::By::Osc);  // OSC lets go of its own
    desk({ kSceneBlue, kDark, -1, kSceneRed });
    desk({ kSceneBlue, kDark, -1, kSceneRed });
    EXPECT_TRUE(px(0) == kRed && px(1) == kRed && px(2) == kBlue);
    // What the desk plays is OSC's to take, not to be given back for nothing:
    // a scene of the desk's stopped by hand stays stopped.
    dmx::scene_stop();
    desk({ kSceneBlue, kDark, -1, kSceneRed });
    desk({ kSceneBlue, kDark, -1, kSceneRed });
    EXPECT_TRUE(px(0) == kDark);
    osc_scene(kSceneRed);
    desk({});
    EXPECT_TRUE(px(0) == kRed);
}

TEST(a_new_order_reads_the_desk_afresh) {
    prefer("osc,dmx,pixels");
    desk_on();
    osc_scene(kSceneRed);
    desk({ kSceneBlue });
    EXPECT_TRUE(px(0) == kRed);
    prefer("dmx,osc,pixels");
    desk({ kSceneBlue });
    EXPECT_TRUE(px(0) == kBlue);
}

int main(int argc, char** argv) {
    return harness::run_all(argc, argv, setup);
}
