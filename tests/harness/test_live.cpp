// The live controls over the real dmx_manager.cpp: looks ridden on outputs and
// groups, what they keep and drop, their crossfades, the holds, the tempo.
// Outputs 1-3 are drawn, five bars of 12 LEDs each; group "Top" chains outputs
// 1 and 2, "Centre" is the first bar of both.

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
const Targets kTop{ 0, 1u << 0 };
const Targets kCentre{ 0, 1u << 1 };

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
enum { kSceneRed, kSceneBlue, kSceneChase, kSceneTop, kSceneCount };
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

int plays_on(int group) {
    dmx::PlayInfo p[16];
    const size_t n = dmx::active_plays(p, 16);
    for (size_t i = 0; i < n; ++i)
        if (p[i].group == group) return p[i].scene;
    return kNone;
}
dmx::EffectOverride ridden(size_t output) {
    static dmx::LiveView v;
    dmx::live_view(v);
    return v.outputs[output];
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
    groups.count = 2;
    std::strcpy(groups.groups[0].name, "Top");
    groups.groups[0].count = 10;
    for (uint8_t k = 0; k < 10; ++k)
        groups.groups[0].members[k] = { static_cast<uint8_t>(k / 5), static_cast<uint8_t>(k % 5) };
    std::strcpy(groups.groups[1].name, "Centre");
    groups.groups[1].count      = 2;
    groups.groups[1].members[0] = { 0, 0 };
    groups.groups[1].members[1] = { 1, 0 };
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
        config::make_scene("Red", 0x03, kFxRed), config::make_scene("Blue", 0x07, kFxBlue),
        config::make_scene("Chase", 0x07, kFxChase, config::kFixtureModeStrip),
        config::make_scene("Top", 0, kFxRed, config::kFixtureModeEach, 0)
    };
    config::replace_scenes(scenes, kSceneCount);

    config::set_control(config::default_control());
    dmx::mark_global_dirty();
    dmx::handle_pending_remaps();
    for (uint16_t id = 0; id < 20; ++id)
        dmx::hold_release(id);
    dmx::fade_set(-1);
    dmx::scene_stop();
    dmx::grand_set(dmx::kMasterFull);
    dmx::master_set(dmx::kAllOutputs, dmx::kMasterFull);
    dmx::group_master_set(~0u, dmx::kMasterFull);
    dmx::blackout_set(dmx::kAllOutputs, false);
    dmx::group_blackout_set(~0u, false);
    dmx::strobe_set(dmx::kAllOutputs, 0);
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
           control_slot(CtlFn::Blue), control_slot(CtlFn::Palette, 0, 0, config::kCtlFlagGroup),
           control_slot(CtlFn::Scene, 0, 0, config::kCtlFlagGroup) })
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
};
void desk(const Desk& d) {
    const uint8_t u[6] = { static_cast<uint8_t>((d.scene + 1) * 8),
                           static_cast<uint8_t>(d.colour.r),
                           static_cast<uint8_t>(d.colour.g),
                           static_cast<uint8_t>(d.colour.b),
                           static_cast<uint8_t>((d.top_palette + 1) * 8),
                           static_cast<uint8_t>((d.top_scene + 1) * 8) };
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

TEST(a_palette_recolours_what_plays_and_nothing_else) {
    dmx::scene_start(kSceneRed);  // outputs 1 and 2
    frame();
    EXPECT_TRUE(px(0) == kRed);
    dmx::live_ride(kAll, edit({ { "palette", kPalGreen } }));
    frame();
    EXPECT_TRUE(px(0) == kGreen);
    EXPECT_TRUE(px(1) == kGreen);
    EXPECT_TRUE(px(2) == kDark);  // output 3 plays nothing: it stays so
    EXPECT_EQ(dmx::scene_on_output(0), kSceneRed);
    EXPECT_EQ(dmx::scene_on_output(2), kNone);
    dmx::live_clear(kAll);
    frame();
    EXPECT_TRUE(px(0) == kRed);
}

TEST(a_look_lights_a_rig_that_plays_nothing) {
    dmx::live_ride(kAll, edit({ { "effect", kFxBlue } }));
    frame();
    for (size_t ch = 0; ch < kOutputs; ++ch) {
        EXPECT_TRUE(px(ch) == kBlue);
        EXPECT_EQ(dmx::scene_on_output(ch), dmx::kLiveLook);
    }
    EXPECT_EQ(dmx::active_scene(), kNone);                // no scene plays
    dmx::live_ride(kAll, edit({ { "effect", kNone } }));  // the pad, tapped again
    frame();
    EXPECT_TRUE(px(0) == kDark);
    EXPECT_EQ(dmx::scene_on_output(0), kNone);
}

TEST(a_colour_or_a_palette_alone_is_a_still_look) {
    dmx::live_ride(Targets{ 0x04, 0 }, colours({ kRed }));  // output 3 only
    frame();
    EXPECT_TRUE(px(0) == kDark);
    EXPECT_TRUE(px(2, 0) == kRed && px(2, kLast) == kRed);
    dmx::live_ride(Targets{ 0x04, 0 }, colours({ kRed, kBlue }));  // blended, bar by bar
    frame();
    EXPECT_TRUE(px(2, 0) == kRed && px(2, kBar / 2) == kBlue && px(2, kBar) == kRed);
    // A palette takes the place of the colours set by hand, a speed says nothing.
    dmx::live_ride(Targets{ 0x04, 0 }, edit({ { "palette", kPalGreen } }));
    EXPECT_EQ(ridden(2).num_colors, kNone);
    dmx::live_ride(Targets{ 0x01, 0 }, edit({ { "speed", 200 } }));
    frame();
    EXPECT_TRUE(px(2, 0) == kGreen && px(2, kLast) == kGreen);
    EXPECT_EQ(dmx::scene_on_output(0), kNone);
}

// Colours picked by hand are a palette: they replace the scene's, and an effect
// takes no more of them than it has a use for.
TEST(hand_picked_colours_stand_in_for_the_palette) {
    config::Effect stripes = effect(config::kSceneFxStripes, kRed);
    stripes.param          = 12;  // LEDs a stripe
    config::set_effect(kFxRed, stripes);
    config::Scene sc    = config::make_scene("Red", 0x03, kFxRed, config::kFixtureModeStrip);
    sc.parts[0].palette = kPalGreen + 1;
    config::set_scene(kSceneRed, sc);
    dmx::scene_start(kSceneRed);
    frame();
    EXPECT_TRUE(px(0) == kGreen && px(0, kBar) == kDark);  // one colour, and black
    stripes.num_colors   = 2;
    stripes.colors[1][2] = 150;
    config::set_effect(kFxRed, stripes);
    dmx::live_ride(kAll, colours({ kBlue, kRed, kGreen }));
    frame();
    EXPECT_TRUE(px(0) == kBlue && px(0, kBar) == kRed);  // two of the three
    dmx::live_ride(kAll, colours({ kBlue }));
    frame();
    EXPECT_TRUE(px(0) == kBlue && px(0, kBar) == kDark);
    EXPECT_EQ(ridden(0).palette, kNone);
    dmx::OverrideEdit off;
    off.colors = true;  // given back
    dmx::live_ride(kAll, off);
    frame();
    EXPECT_TRUE(px(0) == kGreen);
}

TEST(an_effect_comes_as_it_is_and_the_colours_stay) {
    dmx::scene_start(kSceneChase);
    dmx::live_ride(kAll, edit({ { "param", 8 }, { "wings", 2 }, { "palette", kPalGreen } }));
    EXPECT_EQ(ridden(0).param, 8);
    dmx::live_ride(kAll, edit({ { "effect", kFxBlue } }));
    EXPECT_EQ(ridden(0).param, kNone);
    EXPECT_EQ(ridden(0).wings, kNone);
    EXPECT_EQ(ridden(0).palette, kPalGreen);
    frame();
    EXPECT_TRUE(px(0) == kGreen);
    dmx::live_ride(kAll, edit({ { "effect", config::kSteadyEffect } }));  // the colours alone
    frame();
    EXPECT_TRUE(px(0) == kGreen);
}

TEST(a_scene_started_keeps_the_colours_and_the_speed) {
    dmx::scene_start(kSceneRed);
    dmx::live_ride(kAll, edit({ { "palette", kPalGreen },
                                { "speed", 200 },
                                { "effect", kFxChase },
                                { "param", 3 },
                                { "reverse", 1 } }));
    dmx::scene_start(kSceneBlue);
    frame();
    EXPECT_TRUE(px(0) == kGreen && px(2) == kGreen);  // Blue's effect, in the live palette
    EXPECT_EQ(ridden(0).speed, 200);
    EXPECT_FALSE(dmx::override_asks(ridden(0), dmx::kRideShape));
    EXPECT_EQ(ridden(0).bank, kNone);
    EXPECT_EQ(ridden(0).reverse, kNone);
    dmx::scene_stop();  // and nothing outlives a stop of the show
    dmx::scene_start(kSceneBlue);
    frame();
    EXPECT_TRUE(px(0) == kBlue);
    EXPECT_EQ(ridden(0).speed, kNone);
}

TEST(a_group_starts_from_what_it_shows) {
    shim::set_time_us(3'600'000'000);  // a whole number of laps
    dmx::scene_start(kSceneChase);
    frame();
    later(130);  // LED 13 of every output
    EXPECT_EQ(head(0), 13);
    dmx::live_ride(kCentre, edit({ { "palette", kPalGreen } }));
    frame();
    EXPECT_EQ(plays_on(1), dmx::kLiveLook);
    EXPECT_EQ(dmx::fixture_scene(0, 0), dmx::kLiveLook);
    EXPECT_EQ(dmx::fixture_scene(0, 1), kNone);
    // Its two bars run the chase on their own, in green; the rest keeps red.
    EXPECT_TRUE(px(0, 13) == kRed);
    bool green = false;
    for (size_t i = 0; i < kBar; ++i)
        green |= px(0, i) == kGreen || px(1, i) == kGreen;
    EXPECT_TRUE(green);
    // Its colour given back, the group is over: the bars show their output.
    dmx::live_ride(kCentre, edit({ { "palette", kNone } }));
    frame();
    EXPECT_EQ(plays_on(1), kNone);
    EXPECT_EQ(dmx::fixture_scene(0, 0), kNone);
}

TEST(colours_picked_for_a_group_replace_the_palette_it_starts_from) {
    dmx::scene_start(kSceneRed);
    dmx::live_ride(Targets{ 0x01, 0 }, edit({ { "palette", kPalGreen } }));
    frame();
    EXPECT_TRUE(px(0) == kGreen);
    dmx::live_ride(kCentre, colours({ kBlue }));
    frame();
    EXPECT_TRUE(px(0) == kBlue && px(0, kBar) == kGreen);
}

TEST(a_group_that_plays_is_recoloured_whole) {
    dmx::scene_start(kSceneTop);
    dmx::group_play(kSceneBlue, 1);  // Centre takes two bars of Top
    frame();
    EXPECT_TRUE(px(0, 0) == kBlue && px(0, kBar) == kRed);
    dmx::live_ride(kTop, edit({ { "speed", 90 } }));  // no look: nobody moves
    frame();
    EXPECT_TRUE(px(0, 0) == kBlue);
    dmx::live_ride(kTop, edit({ { "palette", kPalGreen } }));
    frame();
    EXPECT_EQ(plays_on(0), kSceneTop);  // still the scene, in green, on all its bars
    EXPECT_EQ(plays_on(1), kNone);
    EXPECT_TRUE(px(0, 0) == kGreen && px(0, kBar) == kGreen && px(1, 0) == kGreen);
    dmx::scene_start(kSceneTop);  // it is on already: nothing changes, colours included
    frame();
    EXPECT_TRUE(px(0, 0) == kGreen);
}

TEST(an_output_takes_its_fixtures_back_from_a_group) {
    dmx::scene_start(kSceneTop);
    dmx::live_ride(kTop, edit({ { "speed", 90 } }));
    dmx::live_ride(Targets{ 0x01, 0 }, edit({ { "palette", kPalGreen } }));
    frame();
    EXPECT_EQ(dmx::fixture_scene(0, 0), kNone);
    EXPECT_EQ(dmx::fixture_scene(1, 0), kSceneTop);
    EXPECT_EQ(dmx::scene_on_output(0), dmx::kLiveLook);
    EXPECT_EQ(ridden(0).speed, 90);  // it starts from the group's look
    EXPECT_TRUE(px(0, 0) == kGreen && px(1, 0) == kRed);
}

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

TEST(a_fade_under_a_master_dims_once) {
    dmx::fade_set(1000);
    dmx::scene_start_at(kSceneTop, kAll, 0);
    dmx::grand_set(dmx::kMasterFull / 2);
    frame();
    EXPECT_TRUE(px(0) == (Rgb{ 100, 0, 0 }));
    dmx::group_play(kSceneBlue, 0);  // the fixtures fade from their picture
    frame();
    EXPECT_TRUE(px(0) == (Rgb{ 100, 0, 0 }));
    dmx::blackout_set(dmx::kAllOutputs, true);
    later(500);
    EXPECT_TRUE(px(0) == kDark);
    dmx::group_play(kSceneRed, 0);  // from the dark: where the fade was, not from black
    later(16);
    dmx::blackout_set(dmx::kAllOutputs, false);
    frame();
    EXPECT_TRUE(px(0) == (Rgb{ 50, 0, 37 }));
}

TEST(a_hold_cuts_in_and_leaves_no_trace) {
    dmx::fade_set(1000);
    dmx::scene_start_at(kSceneRed, kAll, 0);
    dmx::live_ride(kAll, edit({ { "speed", 90 } }));
    frame();
    dmx::Hold h;
    h.id    = 7;
    h.scene = kSceneBlue;
    dmx::hold(h);
    frame();
    EXPECT_TRUE(px(0) == kBlue && px(2) == kBlue);  // at once, whatever the fade time
    EXPECT_EQ(dmx::scene_on_output(0), kSceneRed);  // it is not what plays
    dmx::Hold white;
    white.id   = 8;
    white.on   = Targets{ 0x02, 0 };
    white.edit = colours({ Rgb{ 255, 255, 255 } });
    dmx::hold(white);  // over the first
    frame();
    EXPECT_TRUE(px(0) == kBlue && px(1) == (Rgb{ 255, 255, 255 }));
    dmx::hold_release(7);
    frame();
    EXPECT_TRUE(px(0) == kRed && px(1) == (Rgb{ 255, 255, 255 }) && px(2) == kDark);
    dmx::hold_release(8);
    frame();
    EXPECT_TRUE(px(0) == kRed && px(1) == kRed);
    static dmx::LiveView v;
    dmx::live_view(v);
    EXPECT_EQ(v.holds, 0);
    EXPECT_EQ(v.outputs[1].speed, 90);
    EXPECT_EQ(v.outputs[1].color[0][0], kNone);

    // A crossfade under way carries on where it would be.
    dmx::live_ride(kAll, edit({ { "palette", kPalGreen } }));
    frame();
    dmx::hold(h);
    later(500);
    EXPECT_TRUE(px(0) == kBlue || px(0) == kGreen);  // the palette is on the held scene too
    dmx::hold_release(7);
    frame();
    EXPECT_TRUE(px(0) == (Rgb{ 100, 90, 0 }));
}

TEST(a_hold_on_a_group_lights_it_and_gives_it_back) {
    dmx::Hold h;
    h.id   = 1;
    h.on   = kCentre;
    h.edit = edit({ { "effect", config::kSteadyEffect } });
    dmx::hold(h);
    frame();
    EXPECT_TRUE(px(0, 0) == (Rgb{ 255, 255, 255 }) && px(1, kBar - 1) == (Rgb{ 255, 255, 255 }));
    EXPECT_TRUE(px(0, kBar) == kDark);
    EXPECT_EQ(plays_on(1), kNone);  // nothing plays there
    dmx::hold_release(1);
    frame();
    EXPECT_TRUE(px(0, 0) == kDark);
}

TEST(only_so_many_holds_and_the_last_ones_win) {
    dmx::scene_start(kSceneRed);
    dmx::Hold h;
    for (uint16_t id = 0; id < 9; ++id) {
        h.id    = id;
        h.scene = id == 0 ? kSceneBlue : -1;
        dmx::hold(h);
    }
    static dmx::LiveView v;
    dmx::live_view(v);
    EXPECT_EQ(v.holds, 8);
    frame();
    EXPECT_TRUE(px(0) == kRed);  // the first one made room
    h.id    = 5;                 // the same one again is replaced, not doubled
    h.scene = kSceneBlue;
    dmx::hold(h);
    dmx::live_view(v);
    EXPECT_EQ(v.holds, 8);
    frame();
    EXPECT_TRUE(px(0) == kBlue);
    dmx::hold_release(99);  // nobody's
    dmx::live_view(v);
    EXPECT_EQ(v.holds, 8);
}

// The page that held it is gone: nobody says so again.
TEST(a_hold_nobody_renews_ends) {
    dmx::scene_start(kSceneRed);
    dmx::Hold h;
    h.id   = 3;
    h.dark = true;
    dmx::hold(h);
    later(dmx::kHoldMs - 100);
    EXPECT_TRUE(px(0) == kDark);
    dmx::hold(h);  // still down
    later(dmx::kHoldMs - 100);
    EXPECT_TRUE(px(0) == kDark);
    const uint32_t rev = dmx::show_revision();
    later(200);
    EXPECT_TRUE(px(0) == kRed);
    EXPECT_EQ(dmx::blackout_effective(), 0);
    EXPECT_TRUE(dmx::show_revision() != rev);
}

TEST(a_blackout_and_a_strobe_can_be_held) {
    dmx::scene_start(kSceneBlue);
    dmx::Hold h;
    h.id   = 1;
    h.on   = Targets{ 0x04, 1u << 1 };
    h.dark = true;
    dmx::hold(h);
    frame();
    EXPECT_TRUE(px(2) == kDark && px(0, 0) == kDark);
    EXPECT_TRUE(px(0, kBar) == kBlue);
    EXPECT_EQ(dmx::blackout_effective(), 0x04);
    EXPECT_EQ(dmx::blackout_local(), 0);
    h.dark        = false;
    h.strobe_hz10 = 100;
    dmx::hold(h);  // the same pad: a strobe now
    EXPECT_EQ(dmx::strobe_effective(2), 100);
    EXPECT_EQ(dmx::strobe_effective(0), 0);
    int lit = 0, group_lit = 0;
    for (int i = 0; i < 100; ++i) {  // one second
        later(10);
        lit       += px(2) == kBlue;
        group_lit += px(0, 0) == kBlue;
        EXPECT_TRUE(px(0, kBar) == kBlue);
    }
    EXPECT_EQ(lit, 30);  // 30 ms out of 100
    EXPECT_EQ(group_lit, 30);
    dmx::hold_release(1);
    frame();
    EXPECT_TRUE(px(2) == kBlue && px(0, 0) == kBlue);
    EXPECT_EQ(dmx::strobe_effective(2), 0);
}

TEST(levels_multiply_from_the_grand_master_to_the_groups) {
    dmx::scene_start(kSceneRed);
    dmx::grand_set(dmx::kMasterFull / 2);
    dmx::master_set(0x01, dmx::kMasterFull / 2);
    dmx::group_master_set(1u << 1, dmx::kMasterFull / 2);
    frame();
    EXPECT_TRUE(px(1, kBar) == (Rgb{ 100, 0, 0 }));
    EXPECT_TRUE(px(0, kBar) == (Rgb{ 50, 0, 0 }));
    EXPECT_TRUE(px(0, 0) == (Rgb{ 25, 0, 0 }));
    EXPECT_EQ(dmx::master_local(0), dmx::kMasterFull / 2);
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
    shim::set_time_us(3'600'000'000);  // a whole number of laps
    dmx::scene_start(kSceneChase);     // 0.1 LED a ms
    frame();
    EXPECT_EQ(head(0), 0);
    later(50);
    EXPECT_EQ(head(0), 5);
    dmx::tempo_set(2 * dmx::kTempoAsStored);
    frame();
    EXPECT_EQ(head(0), 5);
    later(50);
    EXPECT_EQ(head(0), 15);
    dmx::freeze_set(true);
    EXPECT_TRUE(dmx::frozen());
    later(5000);
    EXPECT_EQ(head(0), 15);
    dmx::freeze_set(false);
    dmx::tempo_set(0);
    later(5000);
    EXPECT_EQ(head(0), 15);
    dmx::tempo_set(9999);
    EXPECT_EQ(dmx::tempo(), dmx::kTempoMax);
    // The show clock is at 150 ms of a beat of 500: a tap brings it back to 0.
    dmx::tempo_set(dmx::kTempoAsStored);
    dmx::tempo_beat();
    frame();
    EXPECT_EQ(head(0), 0);
    later(70);
    EXPECT_EQ(head(0), 7);
}

TEST(a_place_that_takes_up_a_motion_falls_in_step_with_the_others) {
    shim::set_time_us(7'200'000'000);
    dmx::scene_start_at(kSceneChase, Targets{ 0x01, 0 });
    frame();
    dmx::live_ride(Targets{ 0x01, 0 }, edit({ { "speed", 217 } }));  // about five times as fast
    frame();
    const int start = head(0);
    later(50);
    EXPECT_EQ((head(0) - start + static_cast<int>(kPixels)) % static_cast<int>(kPixels), 25);
    dmx::live_ride(Targets{ 0x01, 0 }, edit({ { "speed", 0 } }));
    frame();
    dmx::scene_start(kSceneChase);  // outputs 2 and 3 join
    later(30);
    EXPECT_EQ(head(1), head(0));
    EXPECT_EQ(head(2), head(0));
}

// ── Along with another box ──────────────────────────────────────────────────

TEST(a_box_that_goes_along_keeps_the_clocks_it_is_given) {
    dmx::scene_start(kSceneChase);  // 0.1 LED a ms, a lap in 600
    frame();
    // Far from its own: it jumps there, and the motions with it.
    dmx::clocks_keep({ 72'070, 500 });
    frame();
    EXPECT_EQ(head(0), 7);
    EXPECT_EQ(head(2), 7);
    later(50);
    EXPECT_EQ(head(0), 12);
    EXPECT_EQ(dmx::clocks().show, 72'120u);
    EXPECT_EQ(dmx::clocks().flash, 550u);
    // A little ahead: caught up with. A little behind: waited for.
    dmx::clocks_keep({ 72'150, 550 });
    frame();
    EXPECT_EQ(head(0), 15);
    dmx::clocks_keep({ 72'110, 550 });
    later(20);
    EXPECT_EQ(head(0), 15);
    later(20);
    EXPECT_EQ(head(0), 15);
    later(20);
    EXPECT_EQ(head(0), 17);
    // Neither puts a motion back in step whose speed was ridden.
    dmx::live_ride(kAll, edit({ { "speed", 217 } }));  // about five times as fast
    frame();
    later(100);
    const int before = head(0);
    dmx::clocks_keep({ dmx::clocks().show + 10, 550 });
    frame();
    EXPECT_EQ((head(0) - before + static_cast<int>(kPixels)) % static_cast<int>(kPixels), 5);
    // Held, time that is waited for would never come: it goes back, and that
    // motion with it.
    dmx::freeze_set(true);
    dmx::clocks_keep({ dmx::clocks().show - 20, 550 });
    frame();
    EXPECT_EQ((before - head(0) + static_cast<int>(kPixels)) % static_cast<int>(kPixels), 5);
    later(5000);
    EXPECT_EQ((before - head(0) + static_cast<int>(kPixels)) % static_cast<int>(kPixels), 5);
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
    dmx::strobe_set(dmx::kAllOutputs, 50);  // 30 ms of light every 200
    dmx::clocks_keep({ dmx::clocks().show, 1'000'010 });
    frame();
    EXPECT_TRUE(px(0) == kRed);
    later(100);
    EXPECT_TRUE(px(0) == kDark);
    dmx::clocks_keep({ dmx::clocks().show, 2'000'000 });
    frame();
    EXPECT_TRUE(px(0) == kRed);
}

TEST(one_scene_is_stopped_where_it_plays) {
    dmx::scene_start(kSceneBlue);  // outputs 1 to 3
    dmx::scene_start_at(kSceneRed, Targets{ 0x01, 0 });
    dmx::scene_stop_scene(kSceneBlue, Targets{ 0x03, 0 });
    frame();
    EXPECT_TRUE(px(0) == kRed && px(1) == kDark && px(2) == kBlue);
    dmx::group_play(kSceneBlue, 0);
    dmx::group_play(kSceneRed, 1);
    dmx::scene_stop_scene(kSceneBlue, Targets{ 0, 3 });
    EXPECT_EQ(plays_on(0), kNone);
    EXPECT_EQ(plays_on(1), kSceneRed);
    EXPECT_EQ(dmx::scene_on_output(2), kSceneBlue);
    dmx::scene_stop_scene(kSceneBlue);
    EXPECT_EQ(dmx::scene_on_output(2), kNone);
    EXPECT_EQ(dmx::scene_on_output(0), kSceneRed);
}

// ── Stored as a scene ───────────────────────────────────────────────────────

// Stores what plays, stops it, and plays the scene: the same picture?
void expect_same_when_played(const char* name, bool wider = false) {
    static Rgb was[kOutputs][kPixels];
    dmx::freeze_set(true);  // both at the same instant
    frame();
    for (size_t o = 0; o < kOutputs; ++o)
        for (size_t i = 0; i < kPixels; ++i)
            was[o][i] = px(o, i);
    const char* why = "";
    bool wide       = false;
    const int n     = dmx::live_store(name, &why, &wide);
    EXPECT_TRUE(why == nullptr);
    EXPECT_EQ(n, static_cast<int>(config::num_scenes()) - 1);
    EXPECT_STREQ(config::get_scene(static_cast<size_t>(n)).name, name);
    EXPECT_EQ(wide, wider);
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
    // While something else is held, and through a ride, it stays.
    dmx::Hold h;
    h.id    = 3;
    h.scene = kSceneRed;
    dmx::hold(h);
    dmx::hold_release(3);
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
    // On a group, one leaves what the outputs show as it is.
    dmx::group_play(kSceneRed, 0);
    frame();
    EXPECT_EQ(dmx::outline().count, 4);
    dmx::scene_stop_at(Targets{ 0, 1 });
    dmx::outline_set(dmx::Outline{});
    frame();
    EXPECT_EQ(red(0), 250);
}

TEST(what_plays_is_stored_as_a_scene) {
    dmx::scene_start(kSceneBlue);
    dmx::live_ride(Targets{ 0x01, 0 }, edit({ { "palette", kPalGreen } }));
    dmx::live_ride(kCentre, edit({ { "effect", kFxRed } }));
    expect_same_when_played("Both");
    // Only what is in the banks was asked for: nothing joined them.
    const auto& sc = config::get_scene(kSceneCount);
    EXPECT_EQ(sc.num_parts, 3);
    EXPECT_EQ(sc.parts[0].mask, 0x01);
    EXPECT_EQ(config::part_palette(sc.parts[0]), kPalGreen);
    EXPECT_EQ(sc.parts[1].mask, 0x06);
    EXPECT_EQ(sc.parts[1].effect, kFxBlue);
    EXPECT_EQ(config::part_group(sc.parts[2]), 1);
    EXPECT_EQ(config::num_effects(), static_cast<size_t>(kFxCount));
    EXPECT_EQ(config::num_palettes(), 2u);
}

TEST(a_tuned_look_brings_its_effect_and_its_colours_along) {
    dmx::scene_start(kSceneChase);
    dmx::live_ride(kAll, edit({ { "param", 9 }, { "speed", 160 }, { "reverse", 1 } }));
    dmx::live_ride(Targets{ 0x03, 0 }, colours({ kBlue, kGreen }));
    expect_same_when_played("Mine");
    EXPECT_EQ(config::num_effects(), kFxCount + 1u);  // the same chase in both parts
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
    EXPECT_EQ(config::part_palette(sc.parts[1]), kNone);
    // Stored once more, it finds them there.
    expect_same_when_played("Again");
    EXPECT_EQ(config::num_effects(), kFxCount + 1u);
    EXPECT_EQ(config::num_palettes(), 3u);
}

// Two looks tuned apart are two effects, and two palettes: the second has its
// number, after a name cut between two characters.
TEST(looks_stored_together_are_told_apart_by_a_number) {
    dmx::scene_start(kSceneChase);
    dmx::live_ride(Targets{ 0x01, 0 }, edit({ { "param", 9 } }));
    dmx::live_ride(Targets{ 0x02, 0 }, edit({ { "param", 5 } }));
    dmx::live_ride(Targets{ 0x01, 0 }, colours({ kBlue }));
    dmx::live_ride(Targets{ 0x02, 0 }, colours({ kGreen, kRed }));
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
    dmx::live_ride(Targets{ 0x04, 0 }, edit({ { "across", config::kAcrossRadar },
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
    EXPECT_EQ(config::part_group(config::get_scene(kSceneCount).parts[1]), 1);
    dmx::scene_stop();
    dmx::live_ride(kCentre, edit({ { "effect", kFxBlue } }));
    dmx::live_ride(kTop, edit({ { "effect", kFxRed } }));  // and the other way round
    expect_same_when_played("Top");
    EXPECT_EQ(config::get_scene(kSceneCount + 1).num_parts, 1);
    // Output 1 took its bars back: the scene cannot say so.
    dmx::scene_stop();
    dmx::scene_start(kSceneTop);
    dmx::live_ride(Targets{ 0x01, 0 }, edit({ { "effect", kFxBlue } }));
    const char* why = "";
    bool wider      = false;
    EXPECT_TRUE(dmx::live_store("Part of Top", &why, &wider) >= 0);
    EXPECT_TRUE(wider);
}

TEST(nothing_is_stored_when_there_is_no_room_or_nothing_plays) {
    const char* why = nullptr;
    bool wider      = false;
    EXPECT_EQ(dmx::live_store("Dark", &why, &wider), -1);
    EXPECT_STREQ(why, "nothing plays");
    dmx::scene_start(kSceneChase);
    dmx::live_ride(kAll, edit({ { "param", 9 } }));
    while (config::add_effect(effect(config::kSceneFxFire, kRed)) >= 0) {}
    EXPECT_EQ(dmx::live_store("Full", &why, &wider), -1);
    EXPECT_STREQ(why, "effect bank full");
    dmx::live_clear(kAll);
    dmx::live_ride(kAll, colours({ kBlue }));
    while (config::add_palette(config::Palette{}) >= 0) {}
    EXPECT_EQ(dmx::live_store("Full", &why, &wider), -1);
    EXPECT_STREQ(why, "palette bank full");
    dmx::live_clear(kAll);
    while (config::add_scene(config::make_scene("More", 0xFF, 0)) >= 0) {}
    EXPECT_EQ(dmx::live_store("Full", &why, &wider), -1);
    EXPECT_STREQ(why, "scene list full");
    EXPECT_EQ(config::num_scenes(), config::kMaxScenes);
}

TEST(a_scene_holds_eight_looks_and_no_more) {
    static config::GroupsConfig bars;  // a group for each of nine bars
    bars       = config::GroupsConfig{};
    bars.count = 9;
    for (uint8_t g = 0; g < bars.count; ++g) {
        bars.groups[g].count      = 1;
        bars.groups[g].members[0] = { static_cast<uint8_t>(g / 5), static_cast<uint8_t>(g % 5) };
    }
    config::set_groups(bars);
    dmx::live_ride(Targets{ 0, 0xFF }, edit({ { "effect", kFxBlue } }));
    expect_same_when_played("Eight");
    EXPECT_EQ(config::get_scene(kSceneCount).num_parts, 8);
    dmx::live_ride(Targets{ 0, 1u << 8 }, edit({ { "effect", kFxBlue } }));
    const char* why = "";
    bool wider      = false;
    EXPECT_EQ(dmx::live_store("Nine", &why, &wider), -1);
    EXPECT_STREQ(why, "more than 8 looks at once: a scene holds 8 parts");
    EXPECT_EQ(config::num_scenes(), kSceneCount + 1u);
}

TEST(live_looks_follow_their_effect_and_their_palette_through_list_edits) {
    dmx::live_ride(Targets{ 0x01, 0 }, edit({ { "effect", kFxBlue } }));
    dmx::live_ride(Targets{ 0x02, 0 }, edit({ { "palette", kPalGreen } }));
    dmx::live_ride(kCentre, edit({ { "effect", kFxChase } }));
    config::move_effect(kFxBlue, 0);
    dmx::effect_list_edited(config::SceneEdit::Move, kFxBlue, 0);
    EXPECT_EQ(ridden(0).bank, 0);
    frame();
    EXPECT_TRUE(px(0, kBar) == kBlue);
    config::delete_effect(0);
    dmx::effect_list_edited(config::SceneEdit::Delete, 0);
    frame();
    EXPECT_EQ(dmx::scene_on_output(0), kNone);  // the effect it was is gone
    EXPECT_TRUE(px(0, kBar) == kDark);
    EXPECT_EQ(plays_on(1), dmx::kLiveLook);
    config::delete_palette(kPalGreen);
    dmx::palette_list_edited(config::SceneEdit::Delete, kPalGreen);
    frame();
    EXPECT_EQ(dmx::scene_on_output(1), kNone);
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
    counts([] { dmx::hold(dmx::Hold{}); });
    counts([] { dmx::hold_release(0); });
    counts([] { dmx::grand_set(1000); });
    counts([] { dmx::master_set(1, 1000); });
    counts([] { dmx::group_master_set(1, 1000); });
    counts([] { dmx::blackout_toggle(); });
    counts([] { dmx::group_blackout_set(1, true); });
    counts([] { dmx::strobe_set(1, 10); });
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
    config::set_scene(kSceneRed,
                      config::make_scene("Red", 0x03, kFxRed, config::kFixtureModeStrip));
    dmx::scene_start(kSceneRed);
    frame();
    EXPECT_TRUE(px(0) == kRed && px(0, kBar) == kBlue);
    dmx::live_ride(kAll, colour(1, 0, 180, 0), 0);
    frame();
    EXPECT_TRUE(px(0) == kRed && px(0, kBar) == kGreen);
    dmx::live_ride(kAll, colour(0, 0, dmx::kKeepComponent, 150), 0);  // its green is not said
    dmx::live_ride(kAll, colour(1, dmx::kKeepComponent, 90, dmx::kKeepComponent), 0);
    frame();
    EXPECT_TRUE(px(0) == kBlue && px(0, kBar) == (Rgb{ 0, 90, 0 }));
    dmx::live_ride(kAll, colour(1, -1, -1, -1), 0);  // given back
    frame();
    EXPECT_TRUE(px(0) == kBlue && px(0, kBar) == kBlue);
    // Over a palette put on by hand: that one of it, and one more past its end.
    dmx::live_ride(kAll, colours({ kRed }));
    dmx::live_ride(kAll, colour(1, 0, 180, 0), 0);
    EXPECT_EQ(ridden(0).num_colors, 2);
    frame();
    EXPECT_TRUE(px(0) == kRed && px(0, kBar) == kGreen);
}

TEST(a_colour_past_the_last_of_an_effect_adds_one_to_it) {
    config::Effect stripes = effect(config::kSceneFxStripes, kRed);
    stripes.param          = 12;
    stripes.num_colors     = 2;
    stripes.colors[1][2]   = 150;
    config::set_effect(kFxRed, stripes);
    config::set_scene(kSceneRed,
                      config::make_scene("Red", 0x03, kFxRed, config::kFixtureModeStrip));
    dmx::scene_start(kSceneRed);
    frame();
    EXPECT_TRUE(px(0, 2 * kBar) == kRed);  // two stripes, again
    dmx::live_ride(kAll, colour(2, 0, 180, 0), 0);
    frame();
    EXPECT_TRUE(px(0) == kRed && px(0, kBar) == kBlue && px(0, 2 * kBar) == kGreen);
    EXPECT_TRUE(px(0, 3 * kBar) == kRed);
}

TEST(colours_changed_one_by_one_are_stored_as_they_show) {
    dmx::scene_start(kSceneRed);
    dmx::live_ride(kAll, colour(0, 0, 0, 150), 0);
    const char* why = nullptr;
    bool wider      = false;
    const int at    = dmx::live_store("Kept", &why, &wider);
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
    EXPECT_EQ(dmx::scene_on_output(0), kNone);
    dmx::live_ride(Targets{ 0x04, 0 }, colour(0, 0, 0, 150), 0, dmx::By::Osc);
    dmx::live_ride(kTop, edit({ { "palette", kPalGreen } }), 0, dmx::By::Osc);
    frame();
    EXPECT_TRUE(px(0) == kDark && px(2) == kDark);
    osc_scene(kSceneRed);
    frame();
    EXPECT_TRUE(px(0) == kGreen);  // the scene starts in them
    osc_scene(kSceneBlue, Targets{ 0x04, 0 });
    frame();
    EXPECT_TRUE(px(2) == kBlue);
    dmx::live_ride(kAll, edit({ { "effect", kFxBlue } }), 0, dmx::By::Osc);  // an effect is a look
    dmx::live_clear(kAll);
    dmx::scene_stop();
    dmx::live_ride(kAll, edit({ { "effect", kFxBlue } }), 0, dmx::By::Osc);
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
    EXPECT_EQ(plays_on(0), kSceneTop);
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
    EXPECT_EQ(dmx::scene_on_output(0), kSceneBlue);  // it waits there
    EXPECT_EQ(dmx::active_scene(), kSceneBlue);
    // A scene that starts under the pixels does not show either.
    dmx::scene_start_at(kSceneChase, Targets{ 0x01, 0 }, 0);
    pixels(0);
    EXPECT_TRUE(px(0) == kNet);
    EXPECT_EQ(dmx::scene_on_output(0), kSceneChase);
    dmx::scene_start_at(kSceneBlue, Targets{ 0x01, 0 }, 0);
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
    desk({ kSceneRed });  // outputs 1 and 2
    pixels(0);
    EXPECT_TRUE(px(0) == kRed);
    EXPECT_EQ(dmx::covered_outputs(), 0);
    pixels(2);
    EXPECT_TRUE(px(2) == kNet);  // still OSC's
    EXPECT_EQ(dmx::covered_outputs(), 0x04);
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

TEST(osc_leaves_the_scenes_of_a_desk_above_it) {
    desk_on();
    desk({ kSceneRed });  // outputs 1 and 2
    osc_scene(kSceneBlue);
    desk({ kSceneRed });
    EXPECT_TRUE(px(0) == kRed && px(1) == kRed && px(2) == kBlue);  // the third was free
    osc_scene(kSceneTop);
    dmx::scene_stop_at(kAll, 0, dmx::By::Osc);
    desk({ kSceneRed });
    EXPECT_TRUE(px(0) == kRed && px(2) == kDark);
    EXPECT_EQ(plays_on(0), kNone);
    dmx::scene_stop_scene(kSceneRed, kAll, 0, dmx::By::Osc);
    EXPECT_EQ(dmx::scene_on_output(0), kSceneRed);
    // The hand at the box takes any place, as before.
    dmx::scene_start(kSceneBlue);
    desk({ kSceneRed });
    EXPECT_TRUE(px(0) == kBlue);
    // And so does OSC once the desk is gone.
    desk({ -1 });
    desk({ kSceneRed });
    shim::advance_ms(3100);
    frame();
    EXPECT_FALSE(dmx::control_live());
    osc_scene(kSceneBlue);
    frame();
    EXPECT_TRUE(px(0) == kBlue);
}

TEST(osc_leaves_the_groups_of_a_desk_above_it) {
    desk_on();
    desk({ -1, kDark, -1, kSceneTop });
    EXPECT_EQ(plays_on(0), kSceneTop);
    osc_scene(kSceneBlue, kTop);
    osc_scene(kSceneBlue, kCentre);  // a bar of Top, on each output
    osc_scene(kSceneBlue, Targets{ 0x01, 0 });
    desk({ -1, kDark, -1, kSceneTop });
    EXPECT_TRUE(px(0) == kRed && px(0, kLast) == kRed);
    EXPECT_EQ(plays_on(0), kSceneTop);
    EXPECT_EQ(plays_on(1), kNone);
    dmx::live_ride(Targets{ 0x01, 0 }, edit({ { "effect", kFxBlue } }), 0, dmx::By::Osc);
    EXPECT_EQ(plays_on(0), kSceneTop);
    // The hand does take the output, bars and all.
    dmx::live_ride(Targets{ 0x01, 0 }, edit({ { "effect", kFxBlue } }), 0);
    frame();
    EXPECT_TRUE(px(0) == kBlue && px(1) == kRed);
}

TEST(a_desk_below_osc_waits_and_comes_back) {
    prefer("osc,dmx,pixels");
    desk_on();
    osc_scene(kSceneRed);  // outputs 1 and 2
    desk({ kSceneBlue });
    EXPECT_TRUE(px(0) == kRed && px(1) == kRed && px(2) == kBlue);
    desk({ kSceneChase });
    EXPECT_EQ(dmx::scene_on_output(0), kSceneRed);
    EXPECT_EQ(dmx::scene_on_output(2), kSceneChase);
    desk({ kSceneBlue });
    desk({ kSceneBlue, kDark, -1, kSceneTop });  // nor does a group of the desk's cover it
    EXPECT_TRUE(px(0) == kRed);
    desk({ kSceneBlue });
    dmx::scene_stop_at(kAll, 0, dmx::By::Osc);  // OSC lets go of its own
    desk({ kSceneBlue });
    desk({ kSceneBlue });
    EXPECT_TRUE(px(0) == kBlue && px(1) == kBlue && px(2) == kBlue);
    // What the desk plays is OSC's to take, not to be given back for nothing:
    // a scene of the desk's stopped by hand stays stopped.
    dmx::scene_stop();
    desk({ kSceneBlue });
    desk({ kSceneBlue });
    EXPECT_TRUE(px(0) == kDark);
    osc_scene(kSceneRed);
    desk({ -1 });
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
