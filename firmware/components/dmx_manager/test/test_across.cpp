// Host-side unit tests for effects across the stage plan (across_logic.h):
// every LED shows the colour of the line over the stage where it hangs,
// whatever its strip's wiring, and the line follows the stage, the group and
// the point it is asked for.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <set>
#include <vector>

#include "across_logic.h"

using namespace pixfrog;
namespace cfg = pixfrog::config;
using dmx::logic::FxTime;
using dmx::stage::Point;
using dmx::stage::Reach;

static int g_pass = 0;
static int g_fail = 0;

#define EXPECT_EQ(a, b)                                                                            \
    do {                                                                                           \
        const long long va = static_cast<long long>(a);                                            \
        const long long vb = static_cast<long long>(b);                                            \
        if (va == vb) {                                                                            \
            ++g_pass;                                                                              \
        } else {                                                                                   \
            ++g_fail;                                                                              \
            std::printf("FAIL %s:%d: %s != %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, va,   \
                        vb);                                                                       \
        }                                                                                          \
    } while (0)

#define EXPECT_TRUE(cond)                                                                          \
    do {                                                                                           \
        if (cond) {                                                                                \
            ++g_pass;                                                                              \
        } else {                                                                                   \
            ++g_fail;                                                                              \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                            \
        }                                                                                          \
    } while (0)

// ── A rig ───────────────────────────────────────────────────────────────────

struct Led {
    Point at;
    int fixture;  // -1 = none
    int pixel;    // of its output's buffer
    int rgb;
};

struct Rig {
    cfg::ChannelConfig out[cfg::kNumChannels]{};
    bool whole[cfg::kNumChannels]{};
    cfg::StageConfig plan{};
    cfg::FixtureGroup group{};
    std::unique_ptr<dmx::stage::Stage> stage{ new dmx::stage::Stage };
    std::unique_ptr<dmx::stage::Lines> lines{ new dmx::stage::Lines };

    // One fixture, the whole strip, until fixture() cuts it up.
    cfg::ChannelConfig& strip(int o, int leds) {
        out[o].protocol = led::Protocol::WS2815;
        cfg::set_one_fixture(out[o], static_cast<uint16_t>(leds));
        whole[o] = true;
        return out[o];
    }
    void fixture(int o, int first, int count, bool reversed = false) {
        cfg::Fixture* f = out[o].fixtures;
        if (whole[o]) f[0] = cfg::Fixture{};
        whole[o]                                    = false;
        f[cfg::fixture_count(f, cfg::kMaxFixtures)] = cfg::make_fixture(
            static_cast<uint16_t>(first), static_cast<uint16_t>(count), reversed);
        cfg::count_pixels(out[o]);
    }
    void hang(int o, int f, uint8_t shape, uint8_t arg, std::vector<float> xy) {
        cfg::StageItem it{ static_cast<uint8_t>(o),
                           static_cast<uint8_t>(f),
                           shape,
                           arg,
                           static_cast<uint8_t>(xy.size() / 2),
                           {} };
        for (size_t k = 0; k < xy.size(); ++k)
            it.points[k / 2][k % 2] = static_cast<int16_t>(std::lround(xy[k] * 4));
        EXPECT_TRUE(cfg::stage_add(plan, it));
    }
    void bar(int o, int f, float x0, float y0, float x1, float y1) {
        hang(o, f, cfg::kStagePath, 0, { x0, y0, x1, y1 });
    }
    void member(int o, int f) {
        group.members[group.count++] = { static_cast<uint8_t>(o), static_cast<uint8_t>(f) };
    }
    void ready() {
        dmx::stage::build(
            *stage, [this](size_t o) -> const cfg::ChannelConfig& { return out[o]; }, plan);
    }

    // What the LEDs of output `o` show with `px` in its buffer, and where they
    // hang — worked out from the plan, not from the stage under test.
    std::vector<Led> leds(int o, const uint8_t* px, uint8_t bpp = 3) const {
        const cfg::ChannelConfig& c = out[o];
        std::vector<int32_t> shows(led::kMaxPixelsPerChannel);  // the pixel of each LED
        const led::ChannelDesc d = dmx::logic::desc_of(c);
        led::Walk walk(d);
        for (uint32_t p = 0; p < d.pixel_count; ++p)
            shows[p] = walk.pixel(p);
        std::vector<Led> r;
        dmx::stage::each_led(c, [&](uint8_t f, uint16_t i, uint32_t p) {
            if (shows[p] < 0) return;
            const uint8_t* q = px + shows[p] * bpp;
            for (size_t u = 0; u < stage->num_units; ++u) {
                const auto& unit = stage->units[u];
                if (unit.at.output != o || unit.at.fixture != f) continue;
                r.push_back(Led{ dmx::stage::Shape(unit.at, unit.leds).led(i), f,
                                 static_cast<int>(q - px) / bpp, q[0] << 16 | q[1] << 8 | q[2] });
            }
        });
        return r;
    }
    dmx::logic::Span span(const cfg::FixtureRef& r) const {
        dmx::logic::Span of[cfg::kMaxFixtures];
        dmx::logic::fixture_spans(out[r.output], of);
        return of[r.fixture];
    }
    // `e` along `on`, as its LEDs show it from their outputs' buffers.
    std::vector<Led> along(const std::vector<cfg::FixtureRef>& on, bool everything,
                           const cfg::Effect& e, cfg::Across a, const FxTime& t, uint8_t mode) {
        std::vector<uint16_t> lens;
        for (const cfg::FixtureRef& r : on)
            lens.push_back(span(r).count);
        std::vector<uint8_t> strip(4096 * 3);
        const uint32_t n = dmx::stage::fill_along(
            strip.data(), strip.size(),
            dmx::stage::Along{ on.data(), lens.data(), on.size(), everything },
            [this](const cfg::FixtureRef& r) { return span(r); }, e, mode, a, t, stage.get(),
            lines.get());
        std::vector<Led> r;
        uint32_t from = 0;
        for (size_t m = 0; m < on.size(); from += lens[m++]) {
            std::vector<uint8_t> px(led::kMaxPixelsPerChannel * 3);
            dmx::logic::put_member(px.data(), 3, span(on[m]), strip.data() + from * 3, lens[m]);
            for (const Led& l : leds(on[m].output, px.data()))
                if (l.fixture == on[m].fixture) r.push_back(l);
        }
        EXPECT_EQ(n, from);
        return r;
    }
    // The fixtures of output `o` in `e` playing on everything.
    std::vector<Led> play(int o, const cfg::Effect& e, cfg::Across a, const FxTime& t,
                          uint8_t mode = cfg::kFixtureModeEach) {
        std::vector<cfg::FixtureRef> on;
        for (size_t f = 0; f < cfg::fixture_count(out[o].fixtures, cfg::kMaxFixtures); ++f)
            on.push_back({ static_cast<uint8_t>(o), static_cast<uint8_t>(f) });
        return along(on, true, e, a, t, mode);
    }
    // Every output playing it.
    std::vector<Led> play_all(const cfg::Effect& e, cfg::Across a, const FxTime& t,
                              uint8_t mode = cfg::kFixtureModeEach) {
        std::vector<Led> r;
        for (int o = 0; o < static_cast<int>(cfg::kNumChannels); ++o) {
            if (led::is_off(out[o].protocol)) continue;
            const auto some = play(o, e, a, t, mode);
            r.insert(r.end(), some.begin(), some.end());
        }
        return r;
    }
    // And the group, its LEDs only, member after member.
    std::vector<Led> play_group(const cfg::Effect& e, cfg::Across a, const FxTime& t,
                                uint8_t mode = cfg::kFixtureModeEach) {
        return along({ group.members, group.members + group.count }, false, e, a, t, mode);
    }
};

static cfg::Effect effect(uint8_t generator, uint8_t speed = 0, uint8_t param = 0,
                          std::vector<int> colors = { 0xFF0000 }) {
    cfg::Effect e{};
    e.generator  = generator;
    e.speed      = speed;
    e.param      = param;
    e.num_colors = static_cast<uint8_t>(colors.size());
    for (size_t k = 0; k < colors.size(); ++k)
        for (int j = 0; j < 3; ++j)
            e.colors[k][j] = static_cast<uint8_t>(colors[k] >> (16 - 8 * j));
    return e;
}
static FxTime at(const cfg::Effect& e, uint64_t ms) {
    return dmx::logic::wall_time(e, ms);
}
static bool lit(const Led& l) {
    return l.rgb != 0;
}
static int count_lit(const std::vector<Led>& leds) {
    return static_cast<int>(std::count_if(leds.begin(), leds.end(), lit));
}
// The middle of the lit ones, along x or y.
static float middle(const std::vector<Led>& leds, bool y = false) {
    float sum = 0;
    for (const Led& l : leds)
        if (lit(l)) sum += y ? l.at.y : l.at.x;
    return sum / static_cast<float>(count_lit(leds));
}

// Six upright bars of 30, 20 apart, three an output; every other one wired from
// the bottom.
static void six_bars(Rig& r) {
    for (int k = 0; k < 6; ++k) {
        if (k % 3 == 0) r.strip(k / 3, 90);
        r.fixture(k / 3, k % 3 * 30, 30);
        const auto x = static_cast<float>(k * 20);
        if (k % 2)
            r.bar(k / 3, k % 3, x, 30, x, 0);
        else
            r.bar(k / 3, k % 3, x, 0, x, 30);
    }
    r.ready();
}

// A wall of LEDs, one pitch apart: 32 upright bars of 32, two outputs.
static void wall(Rig& r) {
    for (int k = 0; k < 32; ++k) {
        if (k % 16 == 0) r.strip(k / 16, 512);
        r.fixture(k / 16, k % 16 * 32, 32);
        const auto x = static_cast<float>(k);
        r.bar(k / 16, k % 16, x, 0, x, 31);
    }
    r.ready();
}
// LED `x`, `y` of what it plays.
static int on_wall(const std::vector<Led>& leds, int x, int y) {
    return leds[static_cast<size_t>(x * 32 + y)].rgb;
}
// The most a colour of an LED differs from another's.
static int apart(int a, int b) {
    int most = 0;
    for (int s : { 0, 8, 16 })
        most = std::max(most, std::abs((a >> s & 255) - (b >> s & 255)));
    return most;
}

// ── Geometry ────────────────────────────────────────────────────────────────

static void test_the_angle_is_close_enough() {
    float worst = 0;
    for (int k = 0; k < 36000; ++k) {
        const double w = k * (2 * M_PI / 36000);
        for (float r : { 0.25f, 1.0f, 900.0f }) {
            const float t = dmx::stage::turns_of(static_cast<float>(std::cos(w)) * r,
                                                 static_cast<float>(std::sin(w)) * r);
            EXPECT_TRUE(t >= 0 && t < 1);
            float off = std::fabs(t - static_cast<float>(k) / 36000);
            off       = std::fmin(off, 1 - off);  // around
            worst     = std::fmax(worst, off);
        }
    }
    EXPECT_TRUE(worst < 1.0f / 8000);
    EXPECT_EQ(dmx::stage::turns_of(0, 0), 0);
    EXPECT_EQ(dmx::stage::turns_of(-0.0f, -0.0f), 0);
}

// The corners tell where a line in any direction starts and ends: exactly for
// what is made of bars, however they are tilted, close for a ring.
static void test_the_corners_of_a_stage() {
    std::vector<Point> bars, ring;
    for (int k = 0; k < 200; ++k) {  // tilted by 11°, half way between two of the 16
        const auto u = static_cast<float>(k);
        bars.push_back({ 40 + u * 0.98079f, 10 + u * 0.19509f });
        bars.push_back({ 40 + u * 0.98079f - 9.7545f, 10 + u * 0.19509f + 49.04f });
        const double w = k * (2 * M_PI / 200);
        ring.push_back({ static_cast<float>(100 * std::cos(w)) - 30,
                         static_cast<float>(100 * std::sin(w)) + 7 });
    }
    const auto check = [](const std::vector<Point>& leds, float slack) {
        Reach all, a, b;
        for (size_t k = 0; k < leds.size(); ++k) {
            all.add(leds[k]);
            (k % 3 ? a : b).add(leds[k]);
        }
        Reach sum;
        sum.add(a);
        sum.add(Reach{});  // nothing adds nothing
        sum.add(b);
        for (int turn = 0; turn < 360; ++turn) {
            const auto w  = static_cast<float>(turn * (M_PI / 180));
            const Point d = { std::cos(w), std::sin(w) };
            float most = -1e9f, farthest = 0;
            for (const Point& p : leds) {
                most     = std::fmax(most, p.x * d.x + p.y * d.y);
                farthest = std::fmax(farthest, std::hypot(p.x - d.x * 60, p.y - d.y * 60));
            }
            EXPECT_TRUE(all.along(d) <= most + 0.01f && all.along(d) >= most - slack - 0.01f);
            EXPECT_TRUE(std::fabs(all.along(d) - sum.along(d)) <= slack + 0.01f);
            const float from = all.from({ d.x * 60, d.y * 60 });
            EXPECT_TRUE(from <= farthest + 0.01f && from >= farthest - slack - 0.01f);
        }
        return all;
    };
    check(bars, 0);
    const Reach round = check(ring, 2);
    EXPECT_TRUE(std::fabs(round.inside(0, 0).x + 130) < 0.1f);
    EXPECT_TRUE(std::fabs(round.inside(1, 1).y - 107) < 0.1f);
    EXPECT_TRUE(std::fabs(round.inside(0.5f, 0.5f).x + 30) < 0.1f);
}

// ── The three shapes ────────────────────────────────────────────────────────

// Upright bars under a sweep to the right: each has one colour, of its place.
// Turned down, all six run it together.
static void test_a_sweep_goes_the_way_it_points() {
    Rig r;
    six_bars(r);
    const cfg::Effect e = effect(cfg::kSceneFxGradient, 0, 1, { 0xFF0000, 0x0000FF, 0x00FF00 });
    auto leds           = r.play_all(e, cfg::make_across(cfg::kAcrossSweep, 0), at(e, 0));
    EXPECT_EQ(leds.size(), 180);
    std::set<int> colors;
    for (size_t k = 0; k < leds.size(); ++k) {
        colors.insert(leds[k].rgb);
        EXPECT_EQ(leds[k].rgb, leds[k / 30 * 30].rgb);
    }
    EXPECT_EQ(colors.size(), 6);
    leds = r.play_all(e, cfg::make_across(cfg::kAcrossSweep, 90), at(e, 0));
    colors.clear();
    for (size_t k = 0; k < leds.size(); ++k) {
        colors.insert(leds[k].rgb);
        const size_t up = k / 30 % 2 ? k / 30 * 30 + 29 - k % 30 : k;
        EXPECT_EQ(leds[k].rgb, leds[up % 30].rgb);  // whichever way the bar is wired
    }
    EXPECT_TRUE(colors.size() > 25);

    // A head runs where the arrow points, and from the far end when reversed.
    // 100 px/s, so 0.6 s across, and as wide as two bars are apart.
    const cfg::Effect run = effect(cfg::kSceneFxChase, 50, 12);
    struct {
        int turn;
        bool y;
        int sign;
    } const ways[] = { { 0, false, 1 }, { 90, true, 1 }, { 180, false, -1 }, { 270, true, -1 } };
    for (const auto& w : ways) {
        const auto a       = cfg::make_across(cfg::kAcrossSweep, w.turn);
        const float before = middle(r.play_all(run, a, at(run, 150)), w.y);
        const float after  = middle(r.play_all(run, a, at(run, 450)), w.y);
        EXPECT_TRUE((after - before) * static_cast<float>(w.sign) > (w.y ? 10 : 35));
        const uint8_t back = cfg::pack_scene_mode(cfg::kFixtureModeEach, true, -1);
        const float first  = middle(r.play_all(run, a, at(run, 150), back), w.y);
        const float then   = middle(r.play_all(run, a, at(run, 450), back), w.y);
        EXPECT_TRUE((then - first) * static_cast<float>(w.sign) < (w.y ? -10 : -35));
    }
}

// From a point outwards: what is as far from it has the same colour, the point
// first. Reversed, it closes in.
static void test_circles_come_out_of_their_point() {
    Rig r;
    r.strip(0, 200);  // a 20 x 10 screen
    r.hang(0, 0, cfg::kStageGrid, 10, { 0, 0, 20, 0, 0, 10 });
    r.ready();
    const cfg::Effect e = effect(cfg::kSceneFxChase, 50, 3);
    const auto far      = [&](cfg::Across a, uint64_t ms, Point c, uint8_t mode = 0) {
        float near = 1e9f, most = 0;
        for (const Led& l : r.play(0, e, a, at(e, ms), mode)) {
            if (!lit(l)) continue;
            near = std::fmin(near, std::hypot(l.at.x - c.x, l.at.y - c.y));
            most = std::fmax(most, std::hypot(l.at.x - c.x, l.at.y - c.y));
        }
        EXPECT_TRUE(most >= near && most - near < 2.5f);  // a circle, not wider than its head
        return near;
    };
    const auto a = cfg::make_across(cfg::kAcrossCircles);
    const Point middle{ 10, 5 };
    EXPECT_TRUE(far(a, 60, middle) < 1);
    EXPECT_TRUE(far(a, 200, middle) > 2);
    EXPECT_TRUE(far(a, 400, middle) > 6);
    const uint8_t back = cfg::pack_scene_mode(cfg::kFixtureModeEach, true, -1);
    EXPECT_TRUE(far(a, 30, middle, back) > 8);
    EXPECT_TRUE(far(a, 540, middle, back) < 2);
    // The point put in the corner the LEDs start from: twice as far to go.
    const auto corner = cfg::make_across(cfg::kAcrossCircles, 0, 0, 0);
    EXPECT_TRUE(far(corner, 0, { 0.5f, 0.5f }) < 1);
    EXPECT_TRUE(far(corner, 400, { 0.5f, 0.5f }) > 12);
}

// Around a point, clockwise from the turn.
static void test_a_radar_turns_around_its_point() {
    Rig r;
    r.strip(0, 80);
    r.hang(0, 0, cfg::kStageRing, 0, { 50, 50, 70, 50 });  // the first LED on the right
    r.ready();
    const cfg::Effect e = effect(cfg::kSceneFxChase, 50, 3);
    const auto where    = [&](int turn, uint64_t ms, uint8_t mode = 0) {
        float x = 0, y = 0;
        for (const Led& l :
             r.play(0, e, cfg::make_across(cfg::kAcrossRadar, turn), at(e, ms), mode))
            if (lit(l)) x += l.at.x - 50, y += l.at.y - 50;
        return dmx::stage::turns_of(x, y);
    };
    const auto close = [](float a, float b) {
        const float off = std::fabs(a - b);
        return std::fmin(off, 1 - off) < 0.05f;
    };
    EXPECT_TRUE(close(where(0, 0), 0));
    EXPECT_TRUE(close(where(0, 150), 0.25f));  // down first: clockwise
    EXPECT_TRUE(close(where(0, 450), 0.75f));
    EXPECT_TRUE(close(where(90, 0), 0.25f));
    EXPECT_TRUE(close(where(90, 300), 0.75f));
    const uint8_t back = cfg::pack_scene_mode(cfg::kFixtureModeEach, true, -1);
    EXPECT_TRUE(close(where(0, 150, back), 0.75f));
    // It ends where it starts: stripes hold in it a whole number of times,
    // whatever their width asks for.
    for (int width : { 3, 7, 10, 25, 200 }) {
        const cfg::Effect s = effect(cfg::kSceneFxStripes, 0, static_cast<uint8_t>(width),
                                     { 0xFF0000, 0x0000FF });
        const auto leds     = r.play(0, s, cfg::make_across(cfg::kAcrossRadar), at(s, 0));
        int changes         = 0;
        std::vector<int> run{ 0 };
        for (size_t k = 0; k < leds.size(); ++k) {
            if (leds[k].rgb != leds[(k + 1) % leds.size()].rgb) ++changes, run.push_back(0);
            ++run.back();
        }
        EXPECT_EQ(changes % 2, 0);
        EXPECT_TRUE(changes >= 2);
        run[0] += run.back();  // around
        run.pop_back();
        EXPECT_TRUE(*std::max_element(run.begin(), run.end()) -
                        *std::min_element(run.begin(), run.end()) <=
                    2);
    }
}

// ── The wiring ──────────────────────────────────────────────────────────────

// Lit by three, with dead LEDs, fixtures mounted backwards: an LED
// shows the colour of where it hangs — or where the middle one of the three
// does —, whatever its number.
static void test_an_led_shows_its_place_however_it_is_wired() {
    const cfg::Effect e = effect(cfg::kSceneFxRainbow, 0, 1);
    for (int wiring = 0; wiring < 16; ++wiring) {
        Rig r;
        cfg::ChannelConfig& c = r.strip(0, 100);
        if (wiring & 4) {
            c.gaps[0] = { 10, 6 };
            c.gaps[1] = { 60, 4 };
            cfg::set_one_fixture(c, 110);
        }
        if (wiring & 8) {
            r.fixture(0, 0, 40);
            r.fixture(0, 40, 30, true);
            r.fixture(0, 70, wiring & 4 ? 40 : 30);
            r.bar(0, 0, 0, 0, 40, 40);
            r.bar(0, 1, 100, 10, 60, 0);
            r.hang(0, 2, cfg::kStageRing, 1, { 80, 40, 80, 30 });
        } else {
            r.hang(0, 0, cfg::kStagePath, 0, { 0, 0, 60, 0, 60, 40, 100, 0 });
        }
        for (cfg::Fixture& f : c.fixtures) {
            f.reversed ^= (wiring & 1) != 0;
            f.grouping  = wiring & 2 ? 3 : 1;
        }
        cfg::count_pixels(c);
        r.ready();
        for (int turn : { 0, 45, 90, 200 }) {
            const double w  = turn * (M_PI / 180);
            const auto leds = r.play(0, e, cfg::make_across(cfg::kAcrossSweep, turn), at(e, 0));
            EXPECT_EQ(leds.size(), 100);
            const auto along = [&](const Led& l) {
                return l.at.x * std::cos(w) + l.at.y * std::sin(w);
            };
            double low = 1e9, high = -1e9;
            for (const Led& l : leds) {
                low  = std::min(low, along(l));
                high = std::max(high, along(l));
            }
            const auto cells = static_cast<int>(high - low + 1.5);
            std::vector<uint8_t> line(static_cast<size_t>(cells) * 3);
            dmx::logic::fill_effect_run(line.data(), line.size(), static_cast<uint16_t>(cells), 3,
                                        e, at(e, 0));
            for (size_t k = 0; k < leds.size(); ++k) {
                size_t first = k, last = k;  // the LEDs it is lit with
                while (first > 0 && leds[first - 1].pixel == leds[k].pixel)
                    --first;
                while (last + 1 < leds.size() && leds[last + 1].pixel == leds[k].pixel)
                    ++last;
                bool there = false;
                for (const size_t middle : { (first + last) / 2, (first + last + 1) / 2 }) {
                    const double a  = along(leds[middle]);
                    const auto cell = static_cast<int>((a - low + 0.5) * cells / (high - low + 1));
                    for (int near = cell - 1; near <= cell + 1; ++near)
                        if (near >= 0 && near < cells) {
                            const uint8_t* p = &line[static_cast<size_t>(near) * 3];
                            there = there || leds[k].rgb == (p[0] << 16 | p[1] << 8 | p[2]);
                        }
                }
                EXPECT_TRUE(there);
            }
        }
    }
}

// What an output has outside its fixtures stays dark, as everywhere, on the plan
// or not. Without a plan the outputs are rows.
static void test_what_plays_and_what_does_not() {
    const cfg::Effect e = effect(cfg::kSceneFxSolid, 0, 0, { 0xFFFFFF });
    const auto a        = cfg::make_across(cfg::kAcrossSweep);
    Rig r;
    r.strip(0, 60);
    r.fixture(0, 10, 20);
    r.strip(1, 40);
    r.ready();
    EXPECT_EQ(count_lit(r.play(0, e, a, at(e, 0))), 20);
    EXPECT_EQ(count_lit(r.play(1, e, a, at(e, 0))), 40);  // one fixture, all of it
    r.bar(0, 0, 0, 5, 40, 5);
    r.ready();
    EXPECT_EQ(count_lit(r.play(0, e, a, at(e, 0))), 20);

    // Four strips the plan says nothing of: a sweep down goes from one output
    // to the next.
    Rig rows;
    for (int o = 0; o < 4; ++o)
        rows.strip(o, 30);
    rows.ready();
    const cfg::Effect run = effect(cfg::kSceneFxChase, 50, 6);
    float last            = -1;
    for (uint64_t ms : { 0, 200, 400, 590 }) {
        const float y = middle(
            rows.play_all(run, cfg::make_across(cfg::kAcrossSweep, 90), at(run, ms)), true);
        EXPECT_TRUE(y > last);
        last = y;
    }
    // A bar put on the plan and three that are not: the sweep crosses the one,
    // the others take what is at their height — the end of it, further along.
    rows.bar(0, 0, 0, 0, 30, 0);
    rows.ready();
    const cfg::Effect g = effect(cfg::kSceneFxGradient, 0, 1, { 0xFF0000, 0x0000FF });
    const auto placed   = rows.play(0, g, a, at(g, 0));
    EXPECT_TRUE(placed[0].rgb != placed[15].rgb);
    const auto loose = rows.play(1, g, a, at(g, 0));
    for (size_t k = 0; k < 30; ++k)
        EXPECT_EQ(loose[k].rgb, placed[k].rgb);
}

// ── Groups ──────────────────────────────────────────────────────────────────

// On a group an effect crosses that group: two bars of six have the whole of
// it. On all of them it is what the outputs show.
static void test_an_effect_stays_within_its_group() {
    Rig r;
    six_bars(r);
    r.member(1, 1);  // the fifth
    r.member(0, 2);  // the third
    const cfg::Effect e = effect(cfg::kSceneFxGradient, 0, 1, { 0xFF0000, 0x0000FF });
    const auto a        = cfg::make_across(cfg::kAcrossSweep);
    auto leds           = r.play_group(e, a, at(e, 0));
    EXPECT_EQ(leds.size(), 60);
    EXPECT_TRUE((leds[30].rgb & 255) < 20);  // the third is the start of it, wherever listed
    EXPECT_TRUE((leds[30].rgb >> 16) > 235);
    EXPECT_EQ(leds[0].rgb, leds[29].rgb);
    EXPECT_TRUE(leds[0].rgb != leds[30].rgb);

    Rig all;
    six_bars(all);
    for (int k = 0; k < 6; ++k)
        all.member(k / 3, k % 3);
    for (uint8_t shape : { cfg::kAcrossSweep, cfg::kAcrossCircles, cfg::kAcrossRadar })
        for (uint8_t g : { cfg::kSceneFxRainbow, cfg::kSceneFxTwinkle, cfg::kSceneFxBlobs }) {
            const cfg::Effect x = effect(g, 40, 0, { 0xFF0000, 0x0000FF });
            const auto to       = cfg::make_across(shape, 30, 90, 200);
            const auto one      = all.play_group(x, to, at(x, 700)),
                       two      = all.play_all(x, to, at(x, 700));
            EXPECT_EQ(one.size(), two.size());
            for (size_t k = 0; k < one.size(); ++k)
                EXPECT_EQ(one[k].rgb, two[k].rgb);
        }
}

// A member mounted backwards: the same.
static void test_a_group_goes_by_place_too() {
    for (int wiring = 0; wiring < 2; ++wiring) {
        Rig r;
        r.strip(0, 30);
        r.fixture(0, 0, 30, (wiring & 1) != 0);
        r.strip(1, 30);
        r.fixture(1, 0, 30);
        r.bar(0, 0, 0, 0, 30, 0);
        r.bar(1, 0, 0, 10, 30, 10);
        r.ready();
        r.member(0, 0);
        r.member(1, 0);
        for (uint8_t g : { cfg::kSceneFxGradient, cfg::kSceneFxTwinkle }) {
            const cfg::Effect e = effect(g, 40, 200, { 0xFF0000, 0x0000FF });
            const auto leds     = r.play_group(e, cfg::make_across(cfg::kAcrossSweep), at(e, 900));
            const auto alone    = r.play(0, e, cfg::make_across(cfg::kAcrossSweep), at(e, 900));
            for (size_t k = 0; k < 30; ++k) {
                if (g == cfg::kSceneFxGradient) EXPECT_EQ(leds[k].rgb, leds[30 + k].rgb);
                EXPECT_EQ(leds[k].rgb, alone[k].rgb);  // the group is the whole stage here
            }
        }
    }
}

// ── The phaser alone ────────────────────────────────────────────────────────

// The pattern stays on every bar, the dimmer wave crosses the stage; the invert
// comes after both, as always.
static void test_a_phaser_crosses_alone() {
    Rig r;
    six_bars(r);
    for (int k = 0; k < 6; ++k)
        r.member(k / 3, k % 3);
    cfg::Effect e = effect(cfg::kSceneFxGradient, 30, 1, { 0xFF8000, 0x0040FF });
    e.ph_wave     = cfg::kPhaserSin;
    e.ph_rate     = 10;
    e.ph_spread   = 16;
    const auto a  = cfg::make_across(cfg::kAcrossSweep, 0, 128, 128, true);
    for (bool invert : { false, true }) {
        e.flags             = invert ? cfg::kEffectDimmerInvert : 0;
        const auto t        = at(e, 1234);
        const auto shown    = r.play_all(e, a, t);
        const auto still    = r.play_all(dmx::stage::undimmed(e), cfg::Across{}, t);
        const auto on_group = r.play_group(e, a, t);
        const dmx::logic::EffectDimmer dimmer(e);
        std::set<int> levels;
        for (size_t k = 0; k < shown.size(); ++k) {
            // The bars are at 0, 20 … 100 of a line of 101.
            const uint8_t level = dmx::logic::phaser_dimmer(e, static_cast<uint32_t>(k / 30 * 20),
                                                            101, t);
            uint8_t px[3]       = { static_cast<uint8_t>(still[k].rgb >> 16),
                                    static_cast<uint8_t>(still[k].rgb >> 8),
                                    static_cast<uint8_t>(still[k].rgb) };
            dimmer.apply(px, level);
            levels.insert(level);
            EXPECT_EQ(shown[k].rgb, px[0] << 16 | px[1] << 8 | px[2]);
            EXPECT_EQ(on_group[k].rgb, shown[k].rgb);
        }
        EXPECT_TRUE(levels.size() >= 5);
    }
    // Without a phaser there is nothing to cross: the effect as it always was.
    e.ph_wave = cfg::kPhaserNone;
    EXPECT_TRUE(!dmx::stage::crosses(a, e));
    const auto t = at(e, 1234);
    const auto x = r.play_all(e, a, t), y = r.play_all(e, cfg::Across{}, t);
    for (size_t k = 0; k < x.size(); ++k)
        EXPECT_EQ(x[k].rgb, y[k].rgb);
}

// Pattern and phaser both across: the effect of a strip, along the stage.
static void test_the_dimmers_cross_with_the_pattern() {
    Rig r;
    six_bars(r);
    cfg::Effect e = effect(cfg::kSceneFxRainbow, 30, 1);
    e.ph_wave     = cfg::kPhaserPwm;
    e.ph_spread   = 32;
    e.ph_width    = 128;
    e.wings       = 2;
    const auto t  = at(e, 777);
    uint8_t line[101 * 3];
    dmx::logic::fill_effect_run(line, sizeof(line), 101, 3, e, t);
    const auto leds = r.play_all(e, cfg::make_across(cfg::kAcrossSweep), t);
    for (size_t k = 0; k < leds.size(); ++k) {
        const uint8_t* p = line + k / 30 * 20 * 3;
        EXPECT_EQ(leds[k].rgb, p[0] << 16 | p[1] << 8 | p[2]);
    }
    EXPECT_EQ(leds[0].rgb, leds[179].rgb);  // the wings meet in the middle of the stage
}

// ── Fire and blobs ──────────────────────────────────────────────────────────

// Flames stand on one end of the line and die at the other, each its own way
// from side to side: a neighbour burns much alike, not so one further away.
static void test_flames_have_a_width() {
    Rig r;
    wall(r);
    const cfg::Effect e = effect(cfg::kSceneFxFire, 60, 0, { 0xFFFFFF });
    const auto up       = cfg::make_across(cfg::kAcrossSweep, 270);
    long low = 0, middle = 0, top = 0, near = 0, far = 0;
    int later = 0;
    std::vector<Led> before;
    for (uint64_t ms = 100'000; ms < 104'000; ms += 16) {
        auto leds = r.play_all(e, up, at(e, ms));
        for (int x = 0; x < 32; ++x) {
            low    += on_wall(leds, x, 31) & 255;
            middle += on_wall(leds, x, 16) & 255;
            top    += on_wall(leds, x, 0) & 255;
            for (int y = 0; y < 32; ++y) {
                const int here  = on_wall(leds, x, y);
                near           += apart(here, on_wall(leds, x ? x - 1 : 1, y));
                far            += apart(here, on_wall(leds, x ^ 16, y));
                if (!before.empty()) later = std::max(later, apart(here, on_wall(before, x, y)));
            }
        }
        before = std::move(leds);
    }
    const long frames = 250, all = frames * 32 * 32;
    EXPECT_TRUE(low > middle * 5 / 4);
    EXPECT_TRUE(middle > top * 8);
    EXPECT_TRUE(far > all * 20);
    EXPECT_TRUE(near < far * 2 / 3);
    EXPECT_TRUE(later < 60);

    // Reversed they burn from the other end, the same.
    const auto a = r.play_all(e, up, at(e, 5000)),
               b = r.play_all(e, up, at(e, 5000), cfg::kSceneReverseBit);
    for (int x = 0; x < 32; ++x)
        for (int y = 0; y < 32; ++y)
            EXPECT_EQ(on_wall(a, x, y), on_wall(b, x, 31 - y));
}

// Out from a point they burn all around it, without a seam; around it, they
// change on the way out.
static void test_flames_around_a_point() {
    Rig r;
    r.strip(0, 720);
    r.fixture(0, 0, 360);
    r.fixture(0, 360, 360);
    r.hang(0, 0, cfg::kStageRing, 0, { 0, 0, 60, 0 });
    r.hang(0, 1, cfg::kStageRing, 0, { 0, 0, 20, 0 });
    r.ready();
    const cfg::Effect e = effect(cfg::kSceneFxFire, 60, 0, { 0xFFFFFF });
    int seam = 0, step = 0, differ = 0, out = 0;
    for (uint64_t ms = 100'000; ms < 104'000; ms += 50) {
        const auto leds = r.play_all(e, cfg::make_across(cfg::kAcrossCircles, 0), at(e, ms));
        EXPECT_TRUE(count_lit(leds) > 300);
        for (size_t k = 361; k < 720; ++k) {
            step   = std::max(step, apart(leds[k].rgb, leds[k - 1].rgb));
            differ = std::max(differ, apart(leds[k].rgb, leds[360].rgb));
        }
        seam             = std::max(seam, apart(leds[719].rgb, leds[360].rgb));
        const auto radar = r.play_all(e, cfg::make_across(cfg::kAcrossRadar, 0), at(e, ms));
        for (size_t k = 0; k < 360; ++k)
            out = std::max(out, apart(radar[k].rgb, radar[k + 360].rgb));
    }
    EXPECT_TRUE(seam <= step);
    EXPECT_TRUE(step < 60);
    EXPECT_TRUE(differ > 100);
    EXPECT_TRUE(out > 60);
}

// A blob of a sweep is round and wanders over all of the stage.
static void test_a_blob_is_a_spot() {
    Rig r;
    wall(r);
    const cfg::Effect e = effect(cfg::kSceneFxBlobs, 60, 1);
    float x[2] = { 99, 0 }, y[2] = { 99, 0 }, was_x = -1, was_y = -1, step = 0;
    for (uint64_t ms = 0; ms < 12'000; ms += 16) {
        const auto leds = r.play_all(e, cfg::make_across(cfg::kAcrossSweep), at(e, ms));
        // Where it is brightest, and how far it reaches there each way.
        float sum = 0, mx = 0, my = 0;
        for (const Led& l : leds)
            if ((l.rgb >> 16) > 200) ++sum, mx += l.at.x, my += l.at.y;
        EXPECT_TRUE(sum > 0);
        mx /= sum, my /= sum;
        x[0] = std::min(x[0], mx), x[1] = std::max(x[1], mx);
        y[0] = std::min(y[0], my), y[1] = std::max(y[1], my);
        if (was_x >= 0) step = std::max(step, std::hypot(mx - was_x, my - was_y));
        was_x = mx, was_y = my;
        if (mx < 13 || mx > 18 || my < 13 || my > 18) continue;
        float w[2] = { 99, 0 }, h[2] = { 99, 0 };
        for (const Led& l : leds)
            if (lit(l)) {
                w[0] = std::min(w[0], l.at.x), w[1] = std::max(w[1], l.at.x);
                h[0] = std::min(h[0], l.at.y), h[1] = std::max(h[1], l.at.y);
            }
        EXPECT_TRUE(w[1] - w[0] > 16 && w[1] - w[0] < 28);
        EXPECT_TRUE(std::fabs(w[1] - w[0] - h[1] + h[0]) <= 2);
    }
    EXPECT_TRUE(x[1] - x[0] > 20 && y[1] - y[0] > 20);
    EXPECT_TRUE(step < 2);
    // Around a point they are the ones of a strip.
    const auto rings = r.play_all(e, cfg::make_across(cfg::kAcrossCircles), at(e, 700));
    for (int k = 0; k < 16; ++k)
        EXPECT_EQ(on_wall(rings, k, 5), on_wall(rings, 31 - k, 26));
}

// Wings, Block and Groups go along the line, and the dimmers with them.
static void test_flames_and_blobs_take_the_rest_of_the_effect() {
    Rig r;
    wall(r);
    for (uint8_t g : { cfg::kSceneFxFire, cfg::kSceneFxBlobs }) {
        cfg::Effect e = effect(g, 60, 4, { 0xFF8000, 0x4000FF });
        const auto to = cfg::make_across(cfg::kAcrossSweep);
        const auto t  = at(e, 4321);
        e.wings       = 2;
        auto leds     = r.play_all(e, to, t);
        for (int x = 0; x < 16; ++x)
            for (int y = 0; y < 32; ++y)
                EXPECT_EQ(on_wall(leds, x, y), on_wall(leds, 31 - x, y));
        e.wings  = 0;
        e.block  = 4;
        leds     = r.play_all(e, to, t);
        bool own = false;
        for (int x = 0; x < 32; ++x)
            for (int y = 0; y < 32; ++y) {
                EXPECT_EQ(on_wall(leds, x, y), on_wall(leds, x / 4 * 4, y));
                own = own || on_wall(leds, x, y) != on_wall(leds, x, y / 4 * 4);
            }
        EXPECT_TRUE(own);
        e.block  = 0;
        e.groups = 8;
        leds     = r.play_all(e, to, t);
        for (int x = 8; x < 32; ++x)
            for (int y = 0; y < 32; ++y)
                EXPECT_EQ(on_wall(leds, x, y), on_wall(leds, x - 8, y));
        e.groups         = 0;
        const auto plain = r.play_all(e, to, t);
        e.ph_wave        = cfg::kPhaserSin;
        e.ph_rate        = 10;
        e.ph_spread      = 16;
        e.flags          = cfg::kEffectDimmerInvert;
        leds             = r.play_all(e, to, t);
        const dmx::logic::EffectDimmer dimmer(e);
        for (int x = 0; x < 32; ++x)
            for (int y = 0; y < 32; ++y) {
                const int p   = on_wall(plain, x, y);
                uint8_t px[3] = { static_cast<uint8_t>(p >> 16), static_cast<uint8_t>(p >> 8),
                                  static_cast<uint8_t>(p) };
                dimmer.apply(px, dmx::logic::phaser_dimmer(e, static_cast<uint32_t>(x), 32, t));
                EXPECT_EQ(on_wall(leds, x, y), px[0] << 16 | px[1] << 8 | px[2]);
            }
    }
}

// A row of LEDs has no width, or no length: it is a strip, or its end.
static void test_flames_and_blobs_on_a_row() {
    Rig r;
    r.strip(0, 60);
    r.bar(0, 0, 0, 0, 59, 0);
    r.ready();
    for (int turn : { 0, 90, 180, 270 })
        for (uint8_t g : { cfg::kSceneFxFire, cfg::kSceneFxBlobs }) {
            const cfg::Effect e = effect(g, 60, 3);
            const auto leds = r.play(0, e, cfg::make_across(cfg::kAcrossSweep, turn), at(e, 900));
            EXPECT_TRUE(count_lit(leds) > 20);
            for (size_t k = 1; k < leds.size() && turn % 180 == 0; ++k)
                EXPECT_TRUE(apart(leds[k].rgb, leds[k - 1].rgb) < 90);
            if (g != cfg::kSceneFxBlobs || turn) continue;
            uint8_t line[180];
            dmx::logic::fill_effect_run(line, sizeof(line), 60, 3, e, at(e, 900),
                                        dmx::logic::Run::Line);
            int most = 0;
            for (size_t k = 0; k < 60; ++k)
                most = std::max(most, std::abs((leds[k].rgb >> 16) - line[k * 3]));
            EXPECT_TRUE(most < 48);  // but for a radius of half a pixel more
        }
}

// ── As it plays ─────────────────────────────────────────────────────────────

// A thin, fast head lights every bar it passes, however far it jumps between
// two frames; on a strip it is what it always was.
static void test_a_fast_head_skips_no_bar() {
    Rig r;
    six_bars(r);
    for (uint8_t g : { cfg::kSceneFxChase, cfg::kSceneFxScanner }) {
        const cfg::Effect e = effect(g, 255, 1);  // 510 px/s: a pass in 0.12 s, 7 frames
        const auto a        = cfg::make_across(cfg::kAcrossSweep);
        dmx::logic::FxClock clock;
        std::vector<int> seen(6);
        bool was[6]    = {};
        const int secs = 6;
        for (int f = 0; f < 60 * secs; ++f) {
            const FxTime t = dmx::logic::clock_tick(clock, 1, e, static_cast<uint64_t>(f * 50 / 3));
            const auto leds = r.play_all(e, a, t);
            for (size_t b = 0; b < 6; ++b) {
                const bool on = lit(leds[b * 30]) && lit(leds[b * 30 + 29]);
                if (on && !was[b]) ++seen[b];
                was[b] = on;
            }
        }
        const double passes = 510.0 / 60 * secs;
        for (size_t b = 1; b < 5; ++b)  // at the ends a scanner's two passes are one
            EXPECT_TRUE(seen[b] >= passes * (g == cfg::kSceneFxChase ? 0.98 : 0.45));
        // Along a strip the frame's time is all that counts.
        dmx::logic::FxTime t = dmx::logic::clock_tick(clock, 1, e, 6016);
        EXPECT_TRUE(t.step > 0);
        uint8_t one[180], two[180];
        dmx::logic::fill_effect_run(one, sizeof(one), 60, 3, e, t);
        t.step = 0;
        dmx::logic::fill_effect_run(two, sizeof(two), 60, 3, e, t);
        EXPECT_EQ(std::memcmp(one, two, sizeof(one)), 0);
    }
}

// The arrow is dragged while it plays, and the point too: the pattern turns, it
// does not jump — after hours as after a second.
static void test_a_pattern_follows_the_arrow() {
    Rig r;
    six_bars(r);
    struct {
        uint8_t generator, param;
    } const all[]      = { { cfg::kSceneFxGradient, 1 }, { cfg::kSceneFxRainbow, 1 },
                           { cfg::kSceneFxWave, 1 },     { cfg::kSceneFxBlobs, 2 },
                           { cfg::kSceneFxScanner, 20 }, { cfg::kSceneFxStripes, 20 },
                           { cfg::kSceneFxChase, 20 },   { cfg::kSceneFxFire, 0 } };
    const auto changed = [](const std::vector<Led>& a, const std::vector<Led>& b) {
        int n = 0;
        for (size_t k = 0; k < a.size(); ++k)
            if (apart(a[k].rgb, b[k].rgb) > 110) ++n;
        return n;
    };
    for (const auto& g : all)
        for (uint64_t ms : { 1'000ull, 50'000'000ull }) {
            const cfg::Effect e = effect(g.generator, 60, g.param, { 0xFF0000, 0x0000FF });
            const FxTime t      = at(e, ms);
            int most            = 0;
            for (int turn = 0; turn < 360; turn += 3)
                most = std::max(
                    most, changed(r.play_all(e, cfg::make_across(cfg::kAcrossSweep, turn), t),
                                  r.play_all(e, cfg::make_across(cfg::kAcrossSweep, turn + 1), t)));
            for (uint8_t shape : { cfg::kAcrossCircles, cfg::kAcrossRadar })
                for (int x = 100; x < 160; x += 4)
                    most = std::max(
                        most,
                        changed(r.play_all(
                                    e, cfg::make_across(shape, 10, static_cast<uint8_t>(x), 90), t),
                                r.play_all(
                                    e, cfg::make_across(shape, 10, static_cast<uint8_t>(x + 1), 90),
                                    t)));
            if (most > 45)
                std::printf("generator %u at %llu ms: %d of 180 LEDs jump\n", g.generator,
                            static_cast<unsigned long long>(ms), most);
            EXPECT_TRUE(most <= 45);  // of 180: the edges move, the pattern does not
        }
}

// Sparks stay sparks: neighbours that hang at one place of the line each do as
// they like.
static void test_twinkle_is_each_leds_own() {
    Rig r;
    six_bars(r);
    cfg::Effect e = effect(cfg::kSceneFxTwinkle, 100, 128, { 0xFF0000, 0x0000FF });
    const auto a  = cfg::make_across(cfg::kAcrossSweep);
    std::set<int> bars_lit;
    int most = 0;
    for (uint64_t ms = 0; ms < 3000; ms += 100) {
        const auto leds = r.play_all(e, a, at(e, ms));
        for (size_t b = 0; b < 6; ++b) {
            const auto from = leds.begin() + static_cast<long>(b * 30);
            const int n     = static_cast<int>(std::count_if(from, from + 30, lit));
            if (n) bars_lit.insert(static_cast<int>(b));
            most = std::max(most, n);
        }
    }
    EXPECT_EQ(bars_lit.size(), 6);
    EXPECT_TRUE(most < 25);  // never a bar all at once
    e.block         = 5;     // unless they are asked to go by five
    const auto leds = r.play_all(e, a, at(e, 700));
    for (size_t k = 0; k < leds.size(); ++k)
        EXPECT_EQ(leds[k].rgb, leds[k / 5 * 5].rgb);
}

// Outputs of one scene, and both sides of a crossfade, share their lines.
static void test_a_line_is_drawn_once_a_frame() {
    std::unique_ptr<dmx::stage::Lines> lines{ new dmx::stage::Lines };
    Reach on;
    on.add(Point{ 0, 0 });
    on.add(Point{ 99, 0 });
    const dmx::stage::Course c(cfg::make_across(cfg::kAcrossSweep), false, on);
    EXPECT_EQ(c.cells, 100);
    const cfg::Effect a = effect(cfg::kSceneFxRainbow, 20), b = effect(cfg::kSceneFxWave, 20);
    const uint8_t* one = lines->colors(a, at(a, 100), c);
    const uint8_t* two = lines->colors(b, at(b, 100), c);
    EXPECT_TRUE(one != two);
    EXPECT_TRUE(lines->colors(a, at(a, 100), c) == one);
    EXPECT_TRUE(lines->colors(b, at(b, 100), c) == two);
    EXPECT_TRUE(lines->colors(a, at(a, 117), c) != one);  // another time
    EXPECT_TRUE(lines->levels(a, at(a, 100), c) != one);  // or its levels: another line
    const dmx::stage::Course turn(cfg::make_across(cfg::kAcrossRadar), false, on);
    EXPECT_TRUE(turn.loop());
    lines->colors(a, at(a, 100), turn);
    // Full: the first goes.
    uint8_t fresh[300];
    dmx::logic::fill_effect_run(fresh, sizeof(fresh), 100, 3, a, at(a, 100));
    EXPECT_EQ(std::memcmp(lines->colors(a, at(a, 100), c), fresh, sizeof(fresh)), 0);
}

// ── A stage of several rigs ─────────────────────────────────────────────────

// Four bars and a ring; some of them hung as another box's plan has them, that
// box's rig standing `dx`, `dy` further on the stage.
static void some_of_a_stage(Rig& r, int first, int count, float dx, float dy) {
    static const float kBars[4][4] = {
        { 0, 0, 0, 30 }, { 20, 5, 45, 24 }, { 100, 30, 100, 0 }, { 118, 3, 147, 3 }
    };
    for (int k = first; k < first + count; ++k) {
        const int o = k - first;
        r.strip(o, 30);
        if (k < 4)
            r.bar(o, 0, kBars[k][0] - dx, kBars[k][1] - dy, kBars[k][2] - dx, kBars[k][3] - dy);
        else
            r.hang(o, 0, cfg::kStageRing, 0, { 130 - dx, 18 - dy, 141.5f - dx, 18 - dy });
    }
    r.ready();
}
// Tells it where the corners of the whole stage are.
static void stand(Rig& r, const Reach& whole, float dx, float dy) {
    int16_t corner[Reach::kWays][2];
    for (size_t k = 0; k < Reach::kWays; ++k) {
        corner[k][0] = static_cast<int16_t>(std::lround(whole.corner[k].x * 4) - dx * 4);
        corner[k][1] = static_cast<int16_t>(std::lround(whole.corner[k].y * 4) - dy * 4);
    }
    dmx::stage::stand_within(*r.stage, corner, Reach::kWays);
}

// Two boxes draw what one with both their rigs would: a wave leaves the first
// where it enters the second.
static void test_rigs_that_stand_on_one_stage() {
    constexpr float kX = 60.25f, kY = -7.5f;  // of the second
    Rig all, left, right;
    some_of_a_stage(all, 0, 5, 0, 0);
    some_of_a_stage(left, 0, 2, 0, 0);
    some_of_a_stage(right, 2, 3, kX, kY);
    const Reach whole = all.stage->whole;
    stand(all, whole, 0, 0);
    stand(left, whole, 0, 0);
    stand(right, whole, kX, kY);

    cfg::Effect pulse  = effect(cfg::kSceneFxGradient, 0, 1, { 0xFF0000, 0x00FF00 });
    pulse.ph_wave      = cfg::kPhaserSin;
    pulse.ph_rate      = 20;
    pulse.ph_spread    = 40;
    cfg::Effect folded = effect(cfg::kSceneFxFire, 90, 0, { 0xFF4000 });
    folded.wings       = 2;
    const std::vector<cfg::Effect> looks = {
        effect(cfg::kSceneFxRainbow, 40),
        effect(cfg::kSceneFxGradient, 0, 1, { 0xFF0000, 0x0000FF, 0x00FF00 }),
        effect(cfg::kSceneFxFire, 90, 0, { 0xFF4000, 0xFFFF80 }),
        effect(cfg::kSceneFxBlobs, 60, 90, { 0xFF0000, 0x0000FF }),
        pulse,
        folded,
    };
    size_t leds = 0, off = 0;
    for (const auto& e : looks)
        for (const uint8_t shape : { cfg::kAcrossSweep, cfg::kAcrossCircles, cfg::kAcrossRadar })
            for (const int turn : { 0, 35, 90, 220 })
                for (const bool alone : { false, true }) {
                    const auto a = cfg::make_across(shape, turn, 60, 190, alone);
                    const auto t = at(e, 7'340);
                    auto one = all.play_all(e, a, t), two = left.play_all(e, a, t);
                    const auto rest = right.play_all(e, a, t);
                    two.insert(two.end(), rest.begin(), rest.end());
                    EXPECT_EQ(one.size(), two.size());
                    for (size_t k = 0; k < one.size(); ++k)
                        off += apart(one[k].rgb, two[k].rgb) > 24;
                    leds += one.size();
                }
    EXPECT_EQ(leds, 6u * 3 * 4 * 2 * 150);
    // An LED that hangs just between two cells of the line may take either.
    EXPECT_TRUE(off * 1000 < leds);

    // Alone, each runs over its own rig: not the same.
    const cfg::Effect e = looks[1];
    const auto a        = cfg::make_across(cfg::kAcrossSweep);
    const auto part     = right.play_all(e, a, at(e, 0));
    dmx::stage::stand_within(*right.stage, nullptr, 0);
    const auto own = right.play_all(e, a, at(e, 0));
    EXPECT_TRUE(apart(part[0].rgb, own[0].rgb) > 60);
    EXPECT_EQ(own[0].rgb, 0xFF0000);  // the colour it starts with
    right.ready();
    EXPECT_EQ(right.play_all(e, a, at(e, 0))[40].rgb, own[40].rgb);
}

// Each has its own sparks, whose LEDs go by the same numbers; a group its own
// stage as ever; and what is beyond the corners a box was told is at the end.
static void test_what_does_not_go_from_rig_to_rig() {
    Rig left, right;
    some_of_a_stage(left, 0, 2, 0, 0);
    some_of_a_stage(right, 0, 2, 0, 0);  // two rigs alike, side by side
    Reach whole = left.stage->whole;
    for (const Point& p : left.stage->whole.corner)
        whole.add(Point{ p.x + 80, p.y });
    const cfg::Effect sparks = effect(cfg::kSceneFxTwinkle, 100, 200);
    const auto sweep         = cfg::make_across(cfg::kAcrossSweep);
    const auto same          = [&] {
        size_t n = 0;
        for (uint64_t ms = 0; ms < 2000; ms += 100) {
            const auto a = left.play_all(sparks, sweep, at(sparks, ms)),
                       b = right.play_all(sparks, sweep, at(sparks, ms));
            for (size_t k = 0; k < a.size(); ++k)
                n += a[k].rgb == b[k].rgb;
        }
        return n;
    };
    EXPECT_EQ(same(), 20u * 60);
    stand(left, whole, 0, 0);
    stand(right, whole, 80, 0);
    EXPECT_TRUE(same() < 20u * 60 * 2 / 3);

    Rig bars;
    six_bars(bars);
    bars.member(0, 1);
    bars.member(1, 0);
    const cfg::Effect e       = effect(cfg::kSceneFxGradient, 0, 1, { 0xFF0000, 0x0000FF });
    const auto before         = bars.play_group(e, sweep, at(e, 0));
    const int16_t far[2][2]   = { { 0, 0 }, { 1200, 120 } },
                  tight[2][2] = { { 80, 0 }, { 240, 120 } };
    dmx::stage::stand_within(*bars.stage, far, 2);
    const auto after = bars.play_group(e, sweep, at(e, 0));
    for (size_t k = 0; k < before.size(); ++k)
        EXPECT_EQ(before[k].rgb, after[k].rgb);
    dmx::stage::stand_within(*bars.stage, tight, 2);  // the bars 2 to 4
    const auto six = bars.play_all(e, sweep, at(e, 0));
    EXPECT_EQ(six[0].rgb, six[30].rgb);
    EXPECT_TRUE(six[30].rgb != six[60].rgb && six[60].rgb != six[90].rgb);
    EXPECT_EQ(six[120].rgb, six[90].rgb);
    EXPECT_EQ(six[150].rgb, six[90].rgb);
}

// ── The edges ───────────────────────────────────────────────────────────────

// What does not fit is not drawn; without a stage, the fixtures play it on their
// own; only the members asked for are drawn.
static void test_capacity_and_members() {
    Rig r;
    r.strip(0, 20);
    r.strip(1, 20);
    r.ready();
    const cfg::Effect e            = effect(cfg::kSceneFxSolid, 0, 0, { 0xFFC080 });
    const cfg::Across sweep        = cfg::make_across(cfg::kAcrossSweep);
    const cfg::FixtureRef on[2]    = { { 0, 0 }, { 1, 0 } };
    const uint16_t lens[2]         = { 20, 20 };
    const dmx::stage::Along bars[] = { { on, lens, 2, true } };
    const auto span                = [&](const cfg::FixtureRef& f) { return r.span(f); };
    uint8_t px[40 * 3];
    std::memset(px, 0x55, sizeof(px));
    EXPECT_EQ(dmx::stage::fill_along(px, sizeof(px) - 1, bars[0], span, e, 0, sweep, at(e, 0),
                                     r.stage.get(), r.lines.get()),
              0);
    EXPECT_EQ(px[0], 0x55);
    const bool second[2] = { false, true };
    EXPECT_EQ(dmx::stage::fill_along(px, sizeof(px), bars[0], span, e, 0, sweep, at(e, 0),
                                     r.stage.get(), r.lines.get(), second),
              40);
    EXPECT_EQ(px[19 * 3], 0x55);
    for (int k = 20; k < 40; ++k)
        EXPECT_EQ(px[k * 3] << 16 | px[k * 3 + 1] << 8 | px[k * 3 + 2], 0xFFC080);
    // Before the stage could be allocated.
    EXPECT_EQ(dmx::stage::fill_along(px, sizeof(px), bars[0], span, e, 0, sweep, at(e, 0), nullptr,
                                     nullptr),
              40);
    EXPECT_EQ(px[2], 0x80);

    const cfg::FixtureRef gone[1] = { { 0, 3 } };  // a fixture the output has not
    const uint16_t none[1]        = { 0 };
    EXPECT_EQ(dmx::stage::fill_along(px, sizeof(px), dmx::stage::Along{ gone, none, 1 }, span, e, 0,
                                     sweep, at(e, 0), r.stage.get(), r.lines.get()),
              0);
}

// A stage of one LED, none at all, or as wide as the plan can say.
static void test_the_extremes_of_a_stage() {
    const uint8_t shapes[] = { cfg::kAcrossSweep, cfg::kAcrossCircles, cfg::kAcrossRadar };
    for (uint8_t shape : shapes)
        for (int turn : { 0, 33, 90, 359 }) {
            const cfg::Effect e = effect(cfg::kSceneFxRainbow, 100);
            Rig one;
            one.strip(0, 1);
            one.bar(0, 0, 3, 3, 3, 3);
            one.ready();
            EXPECT_EQ(count_lit(one.play(0, e, cfg::make_across(shape, turn, 0, 255), at(e, 9))),
                      1);
            Rig wide;
            wide.strip(0, 1024);
            wide.hang(0, 0, cfg::kStagePath, 0, { -8191, -8191, 8191, 8191 });
            wide.ready();
            const auto leds = wide.play(0, e, cfg::make_across(shape, turn, 255, 0), at(e, 9));
            EXPECT_EQ(count_lit(leds), 1024);
            for (uint8_t g : { cfg::kSceneFxFire, cfg::kSceneFxBlobs })
                for (uint8_t v : { 0, 255 }) {
                    cfg::Effect x = effect(g, 255, 16);
                    x.wings = x.block = v;
                    const auto to     = cfg::make_across(shape, turn, 255, 0);
                    EXPECT_EQ(one.play(0, x, to, at(x, 12'345'678'901)).size(), 1);
                    EXPECT_TRUE(count_lit(wide.play(0, x, to, at(x, 12'345'678'901))) > 0);
                }
        }
    const dmx::stage::Course nothing(cfg::make_across(cfg::kAcrossCircles), false, Reach{});
    EXPECT_EQ(nothing.cells, 1);
    // The point goes from one side of the box to the other, 128 in the middle.
    Reach box;
    box.add(Point{ -10, 0 });
    box.add(Point{ 30, 100 });
    std::unique_ptr<dmx::stage::Stage> stage{ new dmx::stage::Stage };
    const Point points[] = { { 10, 50 }, { -10, 0 }, { 30, 100 } };
    std::copy(std::begin(points), std::end(points), stage->at[0]);
    for (uint32_t k = 0; k < 3; ++k) {
        const uint8_t v = k == 0 ? 128 : k == 1 ? 0 : 255;
        int cell        = -2;
        dmx::stage::Course(cfg::make_across(cfg::kAcrossCircles, 0, v, v), false, box)
            .each(*stage, dmx::stage::Pixels{ 0, k, 1 },
                  [&](uint32_t, int32_t at_cell) { cell = at_cell; });
        EXPECT_EQ(cell, 0);
    }
}

int main() {
    test_the_angle_is_close_enough();
    test_the_corners_of_a_stage();
    test_a_sweep_goes_the_way_it_points();
    test_circles_come_out_of_their_point();
    test_a_radar_turns_around_its_point();
    test_an_led_shows_its_place_however_it_is_wired();
    test_what_plays_and_what_does_not();
    test_an_effect_stays_within_its_group();
    test_a_group_goes_by_place_too();
    test_a_phaser_crosses_alone();
    test_the_dimmers_cross_with_the_pattern();
    test_flames_have_a_width();
    test_flames_around_a_point();
    test_a_blob_is_a_spot();
    test_flames_and_blobs_take_the_rest_of_the_effect();
    test_flames_and_blobs_on_a_row();
    test_a_fast_head_skips_no_bar();
    test_a_pattern_follows_the_arrow();
    test_twinkle_is_each_leds_own();
    test_a_line_is_drawn_once_a_frame();
    test_rigs_that_stand_on_one_stage();
    test_what_does_not_go_from_rig_to_rig();
    test_capacity_and_members();
    test_the_extremes_of_a_stage();
    std::printf("PASS=%d FAIL=%d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
