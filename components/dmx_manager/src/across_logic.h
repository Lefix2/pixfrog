// Effects across the stage plan (config::Across): the effect is drawn once, on
// a line laid over the stage — straight, out from a point, or around it — and
// every LED takes the colour of the place of that line where it hangs. The
// generators, their sizes and their speeds are the ones of a strip, a cell of
// the line being an LED pitch of the plan.
//
// Header-only and free of ESP-IDF headers, like stage_logic.h.
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>

#include "config_store.h"
#include "dmx_logic.h"
#include "led_protocols.h"
#include "stage_logic.h"

namespace pixfrog::dmx::stage {

// The corners of something: of its LEDs, the farthest each of 16 ways around.
// Enough to know where a line across it starts and ends — exactly, or 2 % of its
// radius short on a round one — and quick to add up: the fixtures of a group,
// the stages of several boxes.
class Reach {
  public:
    static constexpr size_t kWays = 16;
    Point corner[kWays]           = {};     // clockwise from the right, 22.5° apart
    bool some                     = false;  // something was added

    void add(Point p) {
        for (size_t k = 0; k < kWays / 2; ++k) {
            const Point w = way(k);
            const float v = p.x * w.x + p.y * w.y;
            take(k, p, v);
            take(k + kWays / 2, p, -v);
        }
        some = true;
    }
    void add(const Reach& r) {
        for (size_t k = 0; r.some && k < kWays; ++k)
            take(k, r.corner[k], r.far_[k]);
        some = some || r.some;
    }

    // How far it goes the way `w` (a unit vector) points.
    float along(Point w) const {
        float most = corner[0].x * w.x + corner[0].y * w.y;
        for (const Point& p : corner)
            most = std::fmax(most, p.x * w.x + p.y * w.y);
        return most;
    }
    // From `c`, whichever way is the farthest.
    float from(Point c) const {
        float most = 0;
        for (const Point& p : corner)
            most = std::fmax(most, (p.x - c.x) * (p.x - c.x) + (p.y - c.y) * (p.y - c.y));
        return std::sqrt(most);
    }
    // `x` and `y` of the way (0 to 1) across the box around it.
    Point inside(float x, float y) const {
        const Point &right = corner[0], &bottom = corner[4], &left = corner[8], &top = corner[12];
        return Point{ left.x + (right.x - left.x) * x, top.y + (bottom.y - top.y) * y };
    }

  private:
    static Point way(size_t k) {
        constexpr float a = 0.92387953f, b = 0.70710678f, c = 0.38268343f;
        constexpr float kCos[kWays] = { 1, a, b, c, 0, -c, -b, -a, -1, -a, -b, -c, 0, c, b, a };
        return Point{ kCos[k], kCos[(k + kWays * 3 / 4) % kWays] };
    }
    void take(size_t k, Point p, float v) {
        if (some && v <= far_[k]) return;
        corner[k] = p;
        far_[k]   = v;
    }
    float far_[kWays] = {};
};

// What an effect that plays on several things crosses: those the plan places,
// or all of them when it places none. What it does not place hangs in rows
// under the plan for want of better, which is no reason to run down there.
class Frame {
  public:
    void add(const Reach& r, bool placed) { (placed ? placed_ : loose_).add(r); }
    const Reach& reach() const { return placed_.some ? placed_ : loose_; }

  private:
    Reach placed_, loose_;
};

// The stage as the effects see it. ~130 kB, never on a stack.
struct Stage {
    static constexpr size_t kRest = config::kMaxFixtures;  // the LEDs of no fixture
    static constexpr Point kNowhere{ 1e9f, 0 };

    struct Place {
        Reach reach;
        bool placed = false;  // by the plan
    };
    // Where each pixel of the outputs' buffers hangs; kNowhere when no effect
    // that crosses the stage lights it: past the strip's end, or outside the
    // fixtures of an output that has some and out of the plan too.
    Point at[config::kNumChannels][led::kMaxPixelsPerChannel];
    Place place[config::kNumChannels][config::kMaxFixtures + 1];
    Reach whole;
    Unit units[kMaxUnits];
    size_t num_units;
};

// `chan(o)`: output `o` as it is lit, a config::ChannelConfig.
template <typename Chan> inline void build(Stage& s, Chan chan, const config::StageConfig& plan) {
    s.num_units = lay_out(chan, plan, s.units, kMaxUnits);
    Frame whole;
    size_t first = 0;
    for (uint8_t o = 0; o < config::kNumChannels; ++o) {
        for (Point& p : s.at[o])
            p = Stage::kNowhere;
        for (Stage::Place& p : s.place[o])
            p = Stage::Place{};
        const config::ChannelConfig& cc = chan(o);
        const size_t ng                 = logic::channel_gap_count(cc);
        const bool fixtures  = config::fixture_count(cc.fixtures, config::kMaxFixtures) > 0;
        const uint32_t group = cc.grouping ? cc.grouping : 1;
        size_t units         = 0;
        while (first + units < s.num_units && s.units[first + units].at.output == o)
            ++units;
        std::optional<Shape> shape;
        const Unit* on = nullptr;
        each_led(cc, [&](uint8_t fixture, uint16_t index, uint32_t led) {
            if (!on || on->at.fixture != fixture) {
                on = nullptr;
                for (size_t k = first; k < first + units && !on; ++k)
                    if (s.units[k].at.fixture == fixture) on = &s.units[k];
                if (!on) return;
                shape.emplace(on->at, on->leds);
            }
            if (fixture == config::kStageRest && fixtures && !on->placed) return;
            const int32_t live = led::live_index(led, cc.gaps, ng);
            if (live < 0 || live >= cc.pixel_count) return;
            // A pixel that lights several LEDs hangs where the middle one does.
            const uint32_t px = cc.invert_direction ? cc.pixel_count - 1u - live : live;
            const Point p     = shape->led(index);
            Point& at         = s.at[o][px / group];
            if (at.x == Stage::kNowhere.x || px % group == group / 2) at = p;
            Stage::Place& place = s.place[o][fixture < Stage::kRest ? fixture : Stage::kRest];
            place.reach.add(p);
            place.placed = on->placed;
        });
        for (const Stage::Place& p : s.place[o])
            whole.add(p.reach, p.placed);
        first += units;
    }
    s.whole = whole.reach();
}

// What an effect on group `g` crosses.
inline Reach reach_of(const Stage& s, const config::FixtureGroup& g) {
    Frame on;
    for (size_t m = 0; m < g.count; ++m) {
        const Stage::Place& p = s.place[g.members[m].output][g.members[m].fixture];
        on.add(p.reach, p.placed);
    }
    return on.reach();
}

// The angle of (x, y) in turns, 0 to 1, clockwise from the right on the plan.
// Within 1/8000 of one: a polynomial, as atan2f() costs several times as much
// for every LED of every frame.
inline float turns_of(float x, float y) {
    const float ax = std::fabs(x), ay = std::fabs(y);
    const float hi = ax > ay ? ax : ay, lo = ax > ay ? ay : ax;
    if (hi == 0) return 0;
    const float z = lo / hi, z2 = z * z;
    float a = z * (0.158415f + z2 * (-0.045945f + z2 * 0.012626f));  // an eighth of a turn at most
    if (ay > ax) a = 0.25f - a;
    if (x < 0) a = 0.5f - a;
    if (y < 0) a = 1.0f - a;
    return a < 1.0f ? a : 0.0f;
}

// Pixels of an output's buffer to draw: `count` of them from `first`, `step` (1 or
// -1) from one to the next.
struct Pixels {
    size_t output;
    uint32_t first, count;
    int32_t step;
};

// The line of an effect over what it plays on.
class Course {
  public:
    static constexpr uint32_t kMaxCells = 4096;

    // `back`: from the far end of the line.
    Course(const config::Across& a, bool back, const Reach& on)
        : shape(config::across_shape(a)), back_(back) {
        const float w = static_cast<float>(config::across_turn(a)) * (3.14159265f / 180);
        const auto to = [](uint8_t v) {  // the point is a signed offset: 0 is the middle
            const float u = 0.5f + static_cast<float>(static_cast<int8_t>(v)) / 254;
            return u < 0 ? 0.0f : u;
        };
        way_   = Point{ std::cos(w), std::sin(w) };
        point_ = on.inside(to(a.cx), to(a.cy));
        float length, low = 0;
        if (shape == config::kAcrossSweep) {
            low    = -on.along(Point{ -way_.x, -way_.y });
            length = on.along(way_) - low;
        } else {
            length = on.from(point_);
            if (loop()) length *= 6.2831853f;  // a turn, where it is the longest
        }
        const float n = length + 1.5f;
        cells         = static_cast<uint16_t>(n < kMaxCells ? n : kMaxCells);
        // The LEDs at both ends sit in the middle of the first and last cells.
        scale_ = loop() ? static_cast<float>(cells) : static_cast<float>(cells) / (length + 1);
        zero_  = loop() ? 0.5f : (0.5f - low) * scale_;
    }

    bool loop() const { return shape == config::kAcrossRadar; }  // it ends where it starts

    const uint8_t shape;
    uint16_t cells;

    // Calls put(i, cell) for each of `on`; cell -1 for one that hangs nowhere.
    template <typename Put> void each(const Stage& stage, const Pixels& on, Put put) const {
        switch (shape) {
        case config::kAcrossSweep:
            walk(stage, on, put, [this](Point p) { return p.x * way_.x + p.y * way_.y; });
            break;
        case config::kAcrossCircles:
            walk(stage, on, put, [this](Point p) {
                const float x = p.x - point_.x, y = p.y - point_.y;
                return std::sqrt(x * x + y * y);
            });
            break;
        default:
            walk(stage, on, put, [this](Point p) {
                const float x = p.x - point_.x, y = p.y - point_.y;
                return turns_of(x * way_.x + y * way_.y, y * way_.x - x * way_.y);
            });
        }
    }

  private:
    template <typename Put, typename Along>
    void walk(const Stage& stage, const Pixels& on, Put put, Along along) const {
        const int32_t last = cells - 1;
        const Point* at    = stage.at[on.output] + on.first;
        for (uint32_t i = 0; i < on.count; ++i, at += on.step) {
            if (at->x == Stage::kNowhere.x) {
                put(i, -1);
                continue;
            }
            auto cell = static_cast<int32_t>(along(*at) * scale_ + zero_);
            if (cell > last) cell = loop() ? cell - cells : last;
            if (cell < 0) cell = 0;
            put(i, back_ ? last - cell : cell);
        }
    }

    bool back_;
    Point way_, point_;
    float scale_, zero_;
};

// The lines of the last few effects drawn, as outputs in the same scene share
// theirs and a crossfade goes back and forth between two. ~50 kB.
class Lines {
  public:
    // RGB of each cell: the effect with all it does to its pixels.
    const uint8_t* colors(const config::Effect& e, const logic::FxTime& t, const Course& c) {
        return line(e, t, c, false, [&](uint8_t* px) {
            logic::fill_effect_run(px, sizeof(Line::px), c.cells, 3, e, t,
                                   c.loop() ? logic::Run::Loop : logic::Run::Line);
        });
    }
    // The phaser's level of each cell.
    const uint8_t* levels(const config::Effect& e, const logic::FxTime& t, const Course& c) {
        return line(e, t, c, true, [&](uint8_t* px) {
            const logic::Matricks m = logic::matricks_for(e, c.cells);
            const uint32_t n        = m.active ? m.virt : c.cells;
            for (uint32_t i = 0; i < n; ++i)
                px[i] = logic::phaser_dimmer(e, i, n, t);
            logic::expand_matricks(px, c.cells, 1, m);
        });
    }

  private:
    struct Line {
        config::Effect effect;
        logic::FxTime at;
        uint16_t cells;
        bool loop, levels;
        bool drawn = false;
        uint8_t px[Course::kMaxCells * 3];
    };

    template <typename Draw>
    const uint8_t* line(const config::Effect& e, const logic::FxTime& t, const Course& c,
                        bool levels, Draw draw) {
        for (const Line& l : line_)
            if (l.drawn && l.cells == c.cells && l.loop == c.loop() && l.levels == levels &&
                l.at.ms == t.ms && l.at.gen == t.gen && l.at.ph == t.ph && l.at.step == t.step &&
                std::memcmp(&l.effect, &e, sizeof(e)) == 0)
                return l.px;
        Line& l  = line_[next_];
        next_    = static_cast<uint8_t>((next_ + 1) % kLines);
        l.effect = e;
        l.at     = t;
        l.cells  = c.cells;
        l.loop   = c.loop();
        l.levels = levels;
        l.drawn  = true;
        draw(l.px);
        return l.px;
    }

    static constexpr size_t kLines = 4;
    Line line_[kLines];
    uint8_t next_ = 0;
};

// Whether `e` crosses the stage as `a` asks: a phaser alone does not when the
// effect has none.
inline bool crosses(const config::Across& a, const config::Effect& e) {
    return config::across_shape(a) != config::kAcrossOff &&
           (!config::across_phaser_only(a) || logic::EffectDimmer(e).phaser);
}

// `e` before anything dims it, for its dimmers to be laid over it.
inline config::Effect undimmed(config::Effect e) {
    e.ph_wave  = config::kPhaserNone;
    e.flags   &= static_cast<uint8_t>(~config::kEffectDimmerInvert);
    return e;
}

// Draws `e` along `c` on the pixels `on`, `bpp` bytes each in `dst`. With its
// phaser alone to cross, they hold undimmed(e) already.
inline void cross(uint8_t* dst, uint8_t bpp, const Stage& stage, const Pixels& on, const Course& c,
                  bool phaser_only, const config::Effect& e, const logic::FxTime& t, Lines& lines) {
    const bool each_its_own = e.generator == config::kSceneFxTwinkle;
    if (!phaser_only && !each_its_own) {
        const uint8_t* line = lines.colors(e, t, c);
        c.each(stage, on, [&](uint32_t i, int32_t cell) {
            static constexpr uint8_t kDark[3] = {};
            const uint8_t* p                  = cell < 0 ? kDark : line + cell * 3;
            logic::set_px(dst, bpp, static_cast<uint16_t>(i), p[0], p[1], p[2]);
        });
        return;
    }
    const logic::EffectDimmer dimmer(e);
    const uint8_t* levels    = dimmer.phaser ? lines.levels(e, t, c) : nullptr;
    const logic::Palette pal = logic::effect_palette(e);
    const uint64_t ticks     = logic::fx::twinkle_ticks(t);
    const uint32_t block     = e.block > 1 ? e.block : 1;
    c.each(stage, on, [&](uint32_t i, int32_t cell) {
        const auto k = static_cast<uint16_t>(i);
        if (cell < 0) return logic::set_px(dst, bpp, k, 0, 0, 0);
        if (!phaser_only) {
            const uint32_t px = on.first + i * static_cast<uint32_t>(on.step);
            logic::set_px(dst, bpp, k,
                          logic::fx::twinkle_at(static_cast<uint32_t>(on.output) << 16 | px / block,
                                                pal, e.param, ticks));
        }
        dimmer.apply(dst + i * bpp, levels ? levels[cell] : uint8_t{ 255 });
    });
}

// Renders `e` on output `o`, `cc` as it is lit: across the stage when it does
// (`mode` then holds for what stays on the fixtures), else over its fixtures.
inline void fill_output(uint8_t* dst, size_t dst_capacity, const config::ChannelConfig& cc,
                        uint8_t bpp, size_t o, const config::Effect& e, uint8_t mode,
                        const config::Across& a, const logic::FxTime& t, const Stage* stage,
                        Lines* lines) {
    const uint32_t n = cc.pixel_count;
    if (!stage || !lines || !crosses(a, e) || bpp == 0 || n > led::kMaxPixelsPerChannel ||
        static_cast<size_t>(n) * bpp > dst_capacity)
        return logic::fill_effect_on_channel(dst, dst_capacity, cc, bpp, e, mode, t);
    const bool alone = config::across_phaser_only(a);
    if (alone) {
        const config::Effect pattern = undimmed(e);
        logic::fill_on_channel(dst, dst_capacity, cc, bpp, mode,
                               [&](uint8_t* d, size_t cap, uint16_t count) {
                                   logic::fill_effect_run(d, cap, count, bpp, pattern, t);
                               });
    }
    cross(dst, bpp, *stage, Pixels{ o, 0, n, 1 },
          Course(a, config::scene_reverse_of(mode), stage->whole), alone, e, t, *lines);
    logic::white_from_rgb(dst, n, bpp, config::white_mode(cc));
}

// The same on group `g`, into `strip`, RGB, member after member: what
// logic::render_group_strip gives, and logic::put_member lays out. `span(m)` is
// member `m` in its output's buffer (a logic::Span) and lens[m] its length. The
// effect stays within the group.
template <typename SpanOf>
inline uint32_t fill_group(uint8_t* strip, size_t cap, const config::FixtureGroup& g,
                           const uint16_t* lens, SpanOf span, const config::Effect& e, uint8_t mode,
                           const config::Across& a, const logic::FxTime& t, const Stage* stage,
                           Lines* lines) {
    if (!stage || !lines || !crosses(a, e))
        return logic::render_group_strip(strip, cap, lens, g.count, e, mode, t);
    const bool alone = config::across_phaser_only(a);
    uint32_t total   = 0;
    for (size_t m = 0; m < g.count; ++m)
        total += lens[m];
    if (total == 0 || static_cast<size_t>(total) * 3 > cap) return 0;
    if (alone) logic::render_group_strip(strip, cap, lens, g.count, undimmed(e), mode, t);
    const Course course(a, config::scene_reverse_of(mode), reach_of(*stage, g));
    size_t from = 0;
    for (size_t m = 0; m < g.count; from += lens[m++]) {
        const logic::Span s = span(m);
        if (!s.count) continue;
        const Pixels on{ g.members[m].output, s.reversed ? s.first + s.count - 1u : s.first,
                         s.count, s.reversed ? -1 : 1 };
        cross(strip + from * 3, 3, *stage, on, course, alone, e, t, *lines);
    }
    return total;
}

}  // namespace pixfrog::dmx::stage
