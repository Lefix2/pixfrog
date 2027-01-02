// Host-side tests of the web UI's drawing engine: the calls the page makes to
// its WebAssembly, natively. What an effect looks like is dmx_logic.h's, tested
// there and compared with the whole firmware in tests/web. Here: the rig and
// what plays on it are drawn where the page said, and nothing it says gets out
// of the engine's buffers.

#include <climits>
#include <cstdio>
#include <cstring>
#include <vector>

// It has no header: the page is its only caller.
#include "../engine/engine.cpp"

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

using Leds = std::vector<int>;  // 0xRRGGBB each

static Leds read_leds(const uint8_t* p, size_t n) {
    Leds out;
    for (size_t i = 0; i < n; ++i, p += 3)
        out.push_back(p[0] << 16 | p[1] << 8 | p[2]);
    return out;
}
static Leds operator+(Leds a, const Leds& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}
static Leds dark(size_t n) {
    return Leds(n, 0);
}
static Leds backwards(const Leds& a) {
    return Leds(a.rbegin(), a.rend());
}
static Leds part(const Leds& a, size_t from, size_t n) {
    return Leds(a.begin() + static_cast<long>(from), a.begin() + static_cast<long>(from + n));
}

// A frame, taken apart: what each output shows, and how many LEDs it has.
struct Frame {
    Leds shows[kOutputs];
    int leds[kOutputs];
};
static Frame frame(double t_ms, int max_samples = kOutputPx) {
    const int len    = pf_frame(t_ms, max_samples);
    const uint8_t* p = pf_out();
    Frame f;
    EXPECT_EQ(p[0], 'L');
    EXPECT_EQ(p[1], kOutputs);
    size_t at = 2;
    for (int o = 0; o < kOutputs; ++o) {
        const size_t n  = p[at + 2] | p[at + 3] << 8;
        f.leds[o]       = p[at] | p[at + 1] << 8;
        f.shows[o]      = read_leds(p + at + 4, n);
        at             += 4 + n * 3;
    }
    EXPECT_EQ(at, len);
    EXPECT_TRUE(at <= sizeof(g_out));
    return f;
}

// An output with one fixture on all its LEDs, or none yet.
static void output(int ch, int leds = 0, int grouping = 1, int reversed = 0) {
    pf_output(ch, 1);
    if (leds) pf_fixture(ch, 0, leds, reversed, grouping);
}
static void bare_rig() {
    pf_stop();
    pf_plan();
    for (int o = 0; o < kOutputs; ++o)
        pf_output(o, 0);
    for (int g = 0; g < kGroups; ++g)
        pf_group(g);
}
static void solid(int rgb) {
    pf_effect(config::kSceneFxSolid, 0, 0);
    pf_effect_color(0, rgb);
}
// Every LED of a run is another colour: where each goes shows.
static void gradient() {
    pf_effect(config::kSceneFxGradient, 0, 0);
    pf_effect_color(0, 0xFF0000);
    pf_effect_color(1, 0x0000FF);
}
// The effect just described on a row of a layer, along its own fixtures.
static void play(int row, int mode, int reverse, int key, int layer = 0) {
    pf_play(layer, row, row, mode, reverse, key);
}
static Leds bare_run(int pixels, double t_ms = 0) {
    static int key = 1000;  // another look each time: on the wall clock
    return read_leds(pf_out(), static_cast<size_t>(pf_render(pixels, t_ms, ++key)));
}

static void test_the_rig_shows_what_plays_on_it() {
    bare_rig();
    output(0, 10);
    output(2, 4);
    pf_member(0, 0, 0);
    solid(0xFF8001);
    play(1, config::kFixtureModeEach, 0, 1);
    Frame f = frame(0);
    EXPECT_TRUE(f.shows[0] == Leds(10, 0xFF8001));
    EXPECT_TRUE(f.shows[2] == dark(4));
    EXPECT_EQ(f.leds[0], 10);
    EXPECT_EQ(f.leds[1], 0);
    EXPECT_TRUE(f.shows[1].empty());
    // Fewer samples than LEDs: still told how many there are.
    f = frame(0, 5);
    EXPECT_TRUE(f.shows[0] == Leds(5, 0xFF8001));
    EXPECT_EQ(f.leds[0], 10);
    pf_stop();
    EXPECT_TRUE(frame(0).shows[0] == dark(10));
    play(0, config::kFixtureModeEach, 0, 1);  // on everything
    EXPECT_TRUE(frame(0).shows[2] == Leds(4, 0xFF8001));
}

static void test_an_output_is_wired_as_the_page_said() {
    bare_rig();
    gradient();
    const Leds six   = bare_run(6);
    const auto shown = [&](int grouping, int reversed, bool dead) {
        output(0, dead ? 9 : 6, grouping, reversed);
        if (dead) pf_gap(0, 2, 3);
        pf_stop();
        play(0, config::kFixtureModeEach, 0, 1);
        return frame(0).shows[0];
    };
    EXPECT_TRUE(six[0] == 0xFF0000 && six[5] != six[4]);
    EXPECT_TRUE(shown(1, 0, false) == six);
    EXPECT_TRUE(shown(1, 1, false) == backwards(six));
    EXPECT_TRUE(shown(1, 0, true) == part(six, 0, 2) + dark(3) + part(six, 2, 4));
    // Two LEDs a pixel: drawn over three.
    const Leds three = bare_run(3);
    EXPECT_TRUE(shown(2, 0, false) ==
                (Leds{ three[0], three[0], three[1], three[1], three[2], three[2] }));
    EXPECT_TRUE(shown(0, 0, false) == six);  // no grouping is a grouping of one
}

static void test_a_look_plays_over_the_fixtures() {
    bare_rig();
    gradient();
    const Leds four = bare_run(4), eight = bare_run(8);
    output(0);
    pf_fixture(0, 6, 4, 1, 1);  // in any order; this one mounted the other way round
    pf_fixture(0, 1, 4, 0, 1);
    const auto shown = [](int mode, int reverse) {
        pf_stop();
        play(0, mode, reverse, 1);
        return frame(0).shows[0];
    };
    const Leds gap = dark(1);
    EXPECT_TRUE(shown(config::kFixtureModeEach, 0) == gap + four + gap + backwards(four));
    EXPECT_TRUE(shown(config::kFixtureModeEach, 1) == gap + backwards(four) + gap + four);
    EXPECT_TRUE(shown(config::kFixtureModeChain, 0) ==
                gap + part(eight, 0, 4) + gap + backwards(part(eight, 4, 4)));
    // From one to the next: a fixture is a pixel of two.
    const Leds two = bare_run(2);
    EXPECT_TRUE(shown(config::kFixtureModeStep, 0) ==
                gap + Leds(4, two[0]) + gap + Leds(4, two[1]));
}

static void test_a_look_runs_along_a_group() {
    bare_rig();
    gradient();
    const Leds four = bare_run(4), eight = bare_run(8);
    output(0);
    pf_fixture(0, 0, 4, 0, 1);
    pf_fixture(0, 4, 4, 0, 1);
    output(1);
    pf_fixture(1, 2, 4, 1, 1);
    pf_member(3, 1, 0);
    pf_member(3, 0, 1);
    pf_member(3, 0, 7);  // a fixture that is not there
    play(4, config::kFixtureModeChain, 0, 1);
    Frame f = frame(0);
    EXPECT_TRUE(f.shows[1] == dark(2) + backwards(part(eight, 0, 4)));
    EXPECT_TRUE(f.shows[0] == dark(4) + part(eight, 4, 4));
    // Over what everything plays, as it comes after it.
    pf_stop();
    solid(0x00FF00);
    play(0, config::kFixtureModeEach, 0, 2);
    gradient();
    play(4, config::kFixtureModeEach, 0, 1);
    f = frame(0);
    EXPECT_TRUE(f.shows[0] == Leds(4, 0x00FF00) + four);
    EXPECT_TRUE(f.shows[1] == dark(2) + backwards(four));
    // The picture of everything, in its own colours: along the run of everything.
    pf_stop();
    solid(0x00FF00);
    play(0, config::kFixtureModeChain, 0, 2);
    gradient();
    const Leds twelve = bare_run(12);
    pf_play(0, 4, 0, config::kFixtureModeChain, 0, 1);
    f = frame(0);
    EXPECT_TRUE(f.shows[0] == Leds(4, 0x00FF00) + part(twelve, 4, 4));
    EXPECT_TRUE(f.shows[1] == dark(2) + backwards(part(twelve, 8, 4)));
    // A group without anyone.
    pf_stop();
    pf_group(3);
    play(4, config::kFixtureModeChain, 0, 1);
    EXPECT_TRUE(frame(0).shows[0] == dark(8));
}

static void test_the_layers_lie_over_each_other() {
    bare_rig();
    output(0, 4);
    output(1, 4);
    pf_member(0, 1, 0);
    const auto shown = [](int blend, int level) {
        pf_stop();
        pf_layer(1, blend, level);
        solid(0x402000);
        play(0, config::kFixtureModeEach, 0, 1);
        solid(0x204000);
        play(0, config::kFixtureModeEach, 0, 1, 1);
        solid(0x000080);
        play(1, config::kFixtureModeEach, 0, 1, 1);
        const Frame f = frame(0);
        EXPECT_TRUE(f.shows[0] == Leds(4, f.shows[0][0]));
        EXPECT_TRUE(f.shows[1] == Leds(4, f.shows[1][0]));
        return Leds{ f.shows[0][0], f.shows[1][0] };
    };
    EXPECT_TRUE(shown(config::kBlendCover, 255) == (Leds{ 0x204000, 0x000080 }));
    // On its layer a group takes the place of everything, whatever the blend.
    EXPECT_TRUE(shown(config::kBlendAdd, 255) == (Leds{ 0x606000, 0x402080 }));
    EXPECT_TRUE(shown(config::kBlendMax, 255) == (Leds{ 0x404000, 0x402080 }));
    EXPECT_TRUE(shown(config::kBlendMask, 255) == (Leds{ 0x100800, 0x201000 }));
    EXPECT_TRUE(shown(config::kBlendCover, 0) == (Leds{ 0x402000, 0x402000 }));
    pf_stop();  // the layers are as they were
    solid(0x010203);
    play(0, config::kFixtureModeEach, 0, 1, 1);
    EXPECT_TRUE(frame(0).shows[0] == Leds(4, 0x010203));
}

static void test_a_change_of_speed_carries_on() {
    bare_rig();
    output(0, 50);
    output(1, 50);
    pf_member(0, 1, 0);
    const auto at = [](int speed, int key) {
        pf_effect(config::kSceneFxRainbow, speed, 100);
        pf_stop();
        play(0, config::kFixtureModeEach, 0, key);
        play(1, config::kFixtureModeEach, 0, key);
    };
    at(200, 1);
    const Leds before = frame(5000).shows[0];
    at(40, 1);
    Frame f = frame(5000);
    EXPECT_TRUE(f.shows[0] == before);
    EXPECT_TRUE(f.shows[1] == before);
    // Another look starts where the clock says.
    at(40, 2);
    f = frame(5000);
    EXPECT_TRUE(f.shows[0] != before);
    EXPECT_TRUE(f.shows[0] == bare_run(50, 5000));
    EXPECT_TRUE(f.shows[1] == f.shows[0]);
    // The bare run too.
    pf_effect(config::kSceneFxRainbow, 200, 100);
    pf_render(50, 5000, 7);
    pf_effect(config::kSceneFxRainbow, 40, 100);
    EXPECT_EQ(pf_render(50, 5000, 7), 50);
    EXPECT_TRUE(read_leds(pf_out(), 50) == before);
}

static void test_an_effect_is_described_field_by_field() {
    pf_effect(config::kSceneFxStripes, 11, 12);
    EXPECT_EQ(g_effect.generator, config::kSceneFxStripes);
    EXPECT_EQ(g_effect.speed, 11);
    EXPECT_EQ(g_effect.param, 12);
    EXPECT_EQ(g_effect.flags, 0);
    pf_effect_color(2, 0x112233);
    EXPECT_EQ(g_effect.num_colors, 3);
    EXPECT_EQ(g_effect.colors[2][0] << 16 | g_effect.colors[2][1] << 8 | g_effect.colors[2][2],
              0x112233);
    pf_effect_color(0, 0x010203);
    EXPECT_EQ(g_effect.num_colors, 3);
    pf_effect_phaser(config::kPhaserPwm, 21, 22, 23, 24, 25, 26, 1);
    EXPECT_EQ(g_effect.ph_wave, config::kPhaserPwm);
    EXPECT_EQ(g_effect.ph_rate, 21);
    EXPECT_EQ(g_effect.ph_spread, 22);
    EXPECT_EQ(g_effect.ph_width, 23);
    EXPECT_EQ(g_effect.ph_low, 24);
    EXPECT_EQ(g_effect.ph_attack, 25);
    EXPECT_EQ(g_effect.ph_decay, 26);
    pf_effect_matricks(1, 31, 32, 33);
    EXPECT_EQ(g_effect.block, 31);
    EXPECT_EQ(g_effect.groups, 32);
    EXPECT_EQ(g_effect.wings, 33);
    EXPECT_EQ(g_effect.flags, config::kEffectPhaserReverse | config::kEffectDimmerInvert);
    pf_effect(-1, 256, INT_MAX);  // past what a byte holds, and all anew
    EXPECT_EQ(g_effect.generator, 0);
    EXPECT_EQ(g_effect.speed, 255);
    EXPECT_EQ(g_effect.param, 255);
    EXPECT_EQ(g_effect.num_colors, 0);
    EXPECT_EQ(g_effect.flags, 0);

    const auto say = [](const char* id) { std::strcpy(pf_str(), id); };
    for (uint8_t w = 0; w < config::kPhaserWaveCount; ++w) {
        say(config::phaser_wave_id(w));
        EXPECT_EQ(pf_wave_from_id(), w);
    }
    for (uint8_t m = 0; m < config::kFixtureModeCount; ++m) {
        say(config::fixture_mode_id(m));
        EXPECT_EQ(pf_fixture_mode_from_id(), m);
    }
    for (uint8_t b = 0; b < config::kBlendCount; ++b) {
        say(config::blend_id(b));
        EXPECT_EQ(pf_blend_from_id(), b);
    }
    std::memset(pf_str(), 'x', sizeof(g_str));  // without an end
    EXPECT_EQ(pf_wave_from_id(), -1);
    std::memset(pf_str(), 'x', sizeof(g_str));
    EXPECT_EQ(pf_fixture_mode_from_id(), -1);
    EXPECT_EQ(pf_blend_from_id(), -1);
}

// Output 1 has a fixture on the plan, one that is not, and a dead LED between
// them; output 0 one fixture, on the plan.
static void test_the_leds_hang_where_the_plan_says() {
    bare_rig();
    output(0, 10);
    output(1);
    pf_gap(1, 4, 1);
    pf_fixture(1, 0, 4, 0, 1);
    pf_fixture(1, 5, 4, 0, 1);
    const auto put = [](int output, int fixture, std::vector<int16_t> points) {
        std::memcpy(pf_points(), points.data(), points.size() * sizeof(int16_t));
        return pf_plan_item(output, fixture, config::kStagePath, 0,
                            static_cast<int>(points.size() / 2));
    };
    EXPECT_EQ(put(0, 0, { 0, 0, 40, 0 }), 1);
    EXPECT_EQ(put(1, 1, { 0, 8, 0, 24 }), 1);
    EXPECT_EQ(put(1, 1, { 0, 0, 8, 8 }), 0);   // it has a place
    EXPECT_EQ(put(8, 0, { 0, 0, 8, 8 }), 0);   // no such output
    EXPECT_EQ(put(0, -1, { 0, 0, 8, 8 }), 0);  // nor fixture
    EXPECT_EQ(put(0, 32, { 0, 0, 8, 8 }), 0);
    EXPECT_EQ(put(0, 256, { 0, 0, 8, 8 }), 0);
    EXPECT_EQ(put(0, 0, { 0, 0 }), 0);  // a path of one point

    EXPECT_EQ(pf_lay_out(), 3);
    const auto unit = [](size_t k, size_t field) {
        int16_t v;
        std::memcpy(&v, pf_out() + (k * kUnitFields + field) * sizeof(v), sizeof(v));
        return v;
    };
    const int16_t said[3][7] = {
        // output, fixture, shape, arg, points, placed, LEDs
        { 0, 0, config::kStagePath, 0, 2, 1, 10 },
        { 1, 0, config::kStagePath, 0, 2, 0, 4 },
        { 1, 1, config::kStagePath, 0, 2, 1, 4 },
    };
    for (size_t k = 0; k < 3; ++k)
        for (size_t f = 0; f < 7; ++f)
            EXPECT_EQ(unit(k, f), said[k][f]);
    EXPECT_EQ(unit(0, 9), 40);
    EXPECT_EQ(unit(2, 8), 8);

    const auto where = [](size_t led, size_t field) {
        float v;
        std::memcpy(&v, pf_out() + (led * 3 + field) * sizeof(v), sizeof(v));
        return v;
    };
    EXPECT_EQ(pf_where(0), 10);
    for (size_t i = 0; i < 10; ++i) {
        EXPECT_TRUE(where(i, 0) == static_cast<float>(i) + 0.5f);
        EXPECT_TRUE(where(i, 1) == 0);
        EXPECT_TRUE(where(i, 2) == 0);
    }
    EXPECT_EQ(pf_where(1), 9);
    EXPECT_TRUE(where(3, 2) == 1);
    EXPECT_TRUE(where(4, 2) == -1);  // the dead one hangs nowhere
    EXPECT_TRUE(where(5, 0) == 0 && where(5, 1) == 2.5f && where(5, 2) == 2);
    EXPECT_EQ(pf_where(2), 0);  // off
    EXPECT_EQ(pf_where(-1), 0);
    EXPECT_EQ(pf_where(kOutputs), 0);
    pf_gap(1, 2, 60'000);  // dead to the end: as long
    EXPECT_EQ(pf_where(1), 9);
}

// Whatever the page says: what is no place, no LED or no number is left out,
// and a frame stays one.
// Two upright bars and a lying one, on two outputs.
static void test_a_look_crosses_the_stage() {
    bare_rig();
    output(0);
    pf_fixture(0, 0, 20, 0, 1);
    pf_fixture(0, 20, 20, 0, 1);
    output(1, 21);
    const auto bar = [](int output, int fixture, double x0, double y0, double x1, double y1) {
        const int16_t p[4] = { static_cast<int16_t>(x0 * 4), static_cast<int16_t>(y0 * 4),
                               static_cast<int16_t>(x1 * 4), static_cast<int16_t>(y1 * 4) };
        std::memcpy(pf_points(), p, sizeof(p));
        EXPECT_TRUE(pf_plan_item(output, fixture, config::kStagePath, 0, 2));
    };
    bar(0, 0, 0.5, 0, 0.5, 20);
    bar(0, 1, 20.5, 0, 20.5, 20);
    bar(1, 0, 0, 30, 21, 30);
    pf_member(2, 0, 1);

    gradient();
    const Leds line = bare_run(21);
    pf_across(config::kAcrossSweep, 0, 128, 128, 0);
    play(0, config::kFixtureModeEach, 0, 1);
    Frame f = frame(0);
    EXPECT_TRUE(f.shows[0] == Leds(20, f.shows[0][0]) + Leds(20, f.shows[0][20]));
    EXPECT_TRUE(f.shows[1] == line);
    EXPECT_EQ(f.shows[0][0], line[0]);
    EXPECT_EQ(f.shows[0][20], line[20]);
    // The way it was described stays with the look, and the next one starts
    // on the fixtures again.
    pf_stop();
    pf_member(4, 1, 0);
    play(0, config::kFixtureModeEach, 0, 1);
    gradient();
    play(5, config::kFixtureModeEach, 0, 1);
    f = frame(0);
    EXPECT_EQ(f.shows[0][0], f.shows[0][19]);
    EXPECT_TRUE(f.shows[1] == bare_run(21));

    // The box the point is a share of: the stage, or the group's own.
    const auto box = [](int row) {
        float b[4];
        pf_box(row);
        std::memcpy(b, pf_out(), sizeof(b));
        return std::vector<float>(b, b + 4);
    };
    EXPECT_TRUE(box(0) == (std::vector<float>{ 0.5f, 0.5f, 20.5f, 30 }));
    EXPECT_TRUE(box(-1) == box(0));
    EXPECT_TRUE(box(3) == (std::vector<float>{ 20.5f, 0.5f, 20.5f, 19.5f }));
    EXPECT_TRUE(box(4) == (std::vector<float>{ 0, 0, 0, 0 }));

    // On a group it runs within it, wherever its point is asked to be.
    pf_stop();
    gradient();
    pf_across(config::kAcrossCircles, 0, 128, 0, 0);
    play(3, config::kFixtureModeEach, 0, 3);
    f = frame(0);
    EXPECT_TRUE(part(f.shows[0], 0, 20) == dark(20));
    gradient();
    EXPECT_TRUE(part(f.shows[0], 20, 20) == bare_run(20));

    // The plan changes: so does what is seen, at the next frame. A row now, its
    // point in the middle.
    const Leds upright = part(f.shows[0], 20, 20);
    pf_plan();
    f              = frame(0);
    const Leds row = part(f.shows[0], 20, 20);
    EXPECT_TRUE(row != upright && row == backwards(row) && row[5] != row[9]);
    pf_stop();
    gradient();
    pf_across(config::kAcrossSweep, 90, 128, 128, 0);
    play(0, config::kFixtureModeEach, 0, 4);
    f = frame(0);
    EXPECT_TRUE(f.shows[0] == Leds(40, f.shows[0][0]));  // one row of a sweep down
}

static void test_nothing_gets_out_of_bounds() {
    bare_rig();
    static constexpr int kWild[] = { INT_MIN, -1, 0, 7, 8, 23, 24, 32, 64, 1025, 70'000, INT_MAX };
    for (const int a : kWild)
        for (const int b : kWild) {
            pf_output(a, b);
            pf_output(7, 1);
            pf_gap(a, b, a);
            pf_gap(7, a, b);
            pf_fixture(a, b, a, b, a);
            pf_fixture(7, a, b, a, b);
            pf_group(b);
            pf_member(a, b, a);
            pf_member(0, a, b);
            pf_plan_item(a, b, a, b, a);
            pf_effect(a, b, a);
            pf_effect_color(a, b);
            pf_effect_phaser(a, b, a, b, a, b, a, b);
            pf_effect_matricks(a, b, a, b);
            pf_across(a, b, a, b, a);
            pf_box(b);
            pf_layer(a, b, a);
            pf_play(a, b, a, b, a, b);
            pf_play(0, a, b, a, b, a);
            pf_where(a);
            EXPECT_TRUE(pf_render(a, b, a) <= kOutputPx);
        }
    EXPECT_TRUE(pf_lay_out() <= static_cast<int>(dmx::stage::kMaxUnits));
    for (const int a : kWild)
        frame(a, a);
    frame(1e300);
    frame(-1e300);

    // All it can hold: every output full, a group of all the fixtures, and a
    // look at every place — then one more of each.
    bare_rig();
    for (int o = 0; o < kOutputs; ++o) {
        output(o);
        for (int f = 0; f <= static_cast<int>(config::kMaxFixtures); ++f)
            pf_fixture(o, f * 32, 32, f & 1, 1);
    }
    for (int m = 0; m <= static_cast<int>(config::kMaxGroupMembers); ++m)
        pf_member(kGroups - 1, m % kOutputs, m / kOutputs % 32);
    solid(0x0A0B0C);
    for (int p = 0; p <= kLayers * kRows; ++p)
        play(p % kRows, config::kFixtureModeChain, 0, 1, p / kRows % kLayers);
    EXPECT_EQ(g_plays, kLayers * kRows);
    EXPECT_EQ(g_group[kGroups - 1].count, config::kMaxGroupMembers);
    const Frame f = frame(0);
    for (const Leds& shows : f.shows)
        EXPECT_TRUE(shows == Leds(kOutputPx, 0x0A0B0C));
    EXPECT_EQ(pf_lay_out(), kOutputs * static_cast<int>(config::kMaxFixtures));
    EXPECT_EQ(pf_where(7), kOutputPx);
}

// The line calculator: what the page asks is what line_logic.h is asked (its own
// tests are in led_protocols).
static void test_a_line_is_worked_out() {
    pf_line(48, 9.75f, 20, 5, 1, 10);
    pf_line_fixture(43.2f, 5.8f, 1);
    pf_line_limits(384, 0.10f, 48);
    EXPECT_EQ(pf_line_solve(1), line::kSupply);
    const line::Load at = line::solve(g_line, 1);
    const float* load   = pf_line_load();
    EXPECT_TRUE(load[0] == at.amps && load[1] == at.source_w && load[2] == at.v[9]);
    EXPECT_TRUE(pf_line_ceiling() == line::ceiling(g_line, g_limits));
    EXPECT_EQ(pf_line_solve(pf_line_ceiling()), 0);
    EXPECT_EQ(pf_line_most_fixtures(), 8);
    EXPECT_TRUE(pf_line_feeder() == -1);
    pf_line(12, 9.75f, 20, 5, 1, 4);  // LEDs straight on the line
    pf_line_fixture(20, 2.6f, 0);
    EXPECT_EQ(pf_line_solve(1), 0);
    EXPECT_TRUE(load[1] > 79.9f && load[1] < 80.1f);
    EXPECT_TRUE(pf_line_feeder() == line::longest_feeder(g_line, g_limits));
}

int main() {
    test_a_line_is_worked_out();
    test_the_rig_shows_what_plays_on_it();
    test_an_output_is_wired_as_the_page_said();
    test_a_look_plays_over_the_fixtures();
    test_a_look_runs_along_a_group();
    test_the_layers_lie_over_each_other();
    test_a_change_of_speed_carries_on();
    test_an_effect_is_described_field_by_field();
    test_the_leds_hang_where_the_plan_says();
    test_a_look_crosses_the_stage();
    test_nothing_gets_out_of_bounds();

    std::printf("PASS=%d FAIL=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
