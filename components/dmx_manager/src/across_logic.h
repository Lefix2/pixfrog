// Effects across the stage plan (config::Across): the effect is drawn once, on
// a line laid over the stage — straight, out from a point, or around it — and
// every LED takes the colour of the place of that line where it hangs. The
// generators, their sizes and their speeds are the ones of a strip, a cell of
// the line being an LED pitch of the plan. Three of them are no line: sparks
// (twinkle) are each LED's own, flames (fire) also differ from one side of the
// line to the other, and so do the blobs of a sweep, which drift both ways.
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
    Reach rig;      // all of it
    Reach whole;    // what an effect on the outputs crosses: the same, or stand_within()
    uint32_t salt;  // for the sparks of two rigs of one stage to be each its own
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
    s.rig = s.whole = whole.reach();
    s.salt          = 0;
}

// Makes the rig a part of a larger stage, whose corners are these `count` points
// of its own plan, in quarters of an LED pitch; none = it stands alone again.
inline void stand_within(Stage& s, const int16_t (*corner)[2], size_t count) {
    s.whole = count ? Reach{} : s.rig;
    s.salt  = 0;
    for (size_t k = 0; k < count; ++k) {
        s.whole.add(Point{ corner[k][0] * 0.25f, corner[k][1] * 0.25f });
        const auto x = static_cast<uint16_t>(corner[k][0]), y = static_cast<uint16_t>(corner[k][1]);
        s.salt = logic::hash32(s.salt ^ (static_cast<uint32_t>(x) << 16 | y));
    }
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
            low     = -on.along(Point{ -way_.x, -way_.y });
            length  = on.along(way_) - low;
            side_   = -on.along(Point{ way_.y, -way_.x });
            wide    = on.along(Point{ -way_.y, way_.x }) - side_;
            breadth = wide / std::fmax(length, 1.0f);
        } else {
            constexpr float kPi = 3.1415927f;
            const float out     = on.from(point_);
            length              = loop() ? 2 * kPi * out : out;  // a turn, where it is the longest
            wide                = loop() ? out : kPi * out;
            breadth             = loop() ? 1 / kPi : kPi;
        }
        aside_        = wide > 0 ? 1 / wide : 0;
        const float n = length + 1.5f;
        cells         = static_cast<uint16_t>(n < kMaxCells ? n : kMaxCells);
        // The LEDs at both ends sit in the middle of the first and last cells.
        scale_ = loop() ? static_cast<float>(cells) : static_cast<float>(cells) / (length + 1);
        zero_  = loop() ? 0.5f : (0.5f - low) * scale_;
    }

    bool loop() const { return shape == config::kAcrossRadar; }  // it ends where it starts

    const uint8_t shape;
    uint16_t cells;
    // From one side of the line to the other, in LED pitches, and against its
    // length. Circles have a turn for a width and a radar the way out from its
    // point: halfway out, where they turn.
    float wide, breadth;

    // Calls put(i, cell) for each of `on`; cell -1 for one that hangs nowhere.
    template <typename Put> void each(const Stage& stage, const Pixels& on, Put put) const {
        walk(stage, on, [&](uint32_t i, int32_t cell, Point) { put(i, cell); });
    }
    // put(i, cell, side): and where it hangs from one side to the other, 0 to 1.
    template <typename Put> void each_aside(const Stage& stage, const Pixels& on, Put put) const {
        walk(stage, on, [&](uint32_t i, int32_t cell, Point p) {
            const float side = cell < 0 ? 0 : aside(p);
            put(i, cell, side < 0 ? 0 : side < 1 ? side : 1);
        });
    }

  private:
    float from_point(Point p) const {
        const float x = p.x - point_.x, y = p.y - point_.y;
        return std::sqrt(x * x + y * y);
    }
    float around_point(Point p) const {  // in turns, from the way
        const float x = p.x - point_.x, y = p.y - point_.y;
        return turns_of(x * way_.x + y * way_.y, y * way_.x - x * way_.y);
    }
    float aside(Point p) const {
        switch (shape) {
        case config::kAcrossSweep: return (p.y * way_.x - p.x * way_.y - side_) * aside_;
        case config::kAcrossCircles: return around_point(p);
        default: return from_point(p) * aside_;
        }
    }

    template <typename Put> void walk(const Stage& stage, const Pixels& on, Put put) const {
        switch (shape) {
        case config::kAcrossSweep:
            walk(stage, on, put, [this](Point p) { return p.x * way_.x + p.y * way_.y; });
            break;
        case config::kAcrossCircles:
            walk(stage, on, put, [this](Point p) { return from_point(p); });
            break;
        default: walk(stage, on, put, [this](Point p) { return around_point(p); });
        }
    }
    template <typename Put, typename Along>
    void walk(const Stage& stage, const Pixels& on, Put put, Along along) const {
        const int32_t last = cells - 1;
        const Point* at    = stage.at[on.output] + on.first;
        for (uint32_t i = 0; i < on.count; ++i, at += on.step) {
            if (at->x == Stage::kNowhere.x) {
                put(i, -1, *at);
                continue;
            }
            auto cell = static_cast<int32_t>(along(*at) * scale_ + zero_);
            if (cell > last) cell = loop() ? cell - cells : last;
            if (cell < 0) cell = 0;
            put(i, back_ ? last - cell : cell, *at);
        }
    }

    bool back_;
    Point way_, point_;
    float scale_, zero_, side_ = 0, aside_;
};

// Fire with a width to it: logic::fx::fire, whose noise also changes from one side
// of the line to the other. The noise at the corners of its cells is worked out
// once a frame, and an LED finds its own between the four around it.
struct Flames {
    static constexpr uint32_t kRows    = 8;  // cells along the line, as on a strip
    static constexpr uint32_t kColumns = 64;

    // `breadth` is Course::breadth; `closed`: the two sides are one.
    void draw(const logic::Palette& p, const logic::FxTime& t, float breadth, bool closed) {
        // Tongues are higher than they are wide.
        columns = std::fmin(kRows * 1.5f * breadth, static_cast<float>(kColumns));
        if (closed) columns = std::floor(columns + 0.5f);
        const auto around = closed ? static_cast<uint32_t>(columns) : 0;
        const uint32_t y = logic::fx::fire_ticks(t), base = logic::fx::fire_base(y);
        from[0] = static_cast<uint8_t>(base);
        from[1] = static_cast<uint8_t>(base * 3);
        corners(tongues[0], kRows + 2, kColumns + 2, base >> 8, columns, around, y / 4);
        corners(flicker[0], kRows * 3 + 2, kColumns * 3 + 2, base * 3 >> 8, columns * 3, around * 3,
                y / 2);
        for (uint32_t v = 0; v < 256; ++v)
            ramp[v] = logic::palette_ramp(p, v);
    }

    // `u` from the base, 0, to the tip, 65535; `side` 0 to 1.
    logic::Rgb at(uint32_t u, float side) const {
        const uint32_t up = u * kRows / 256, over = static_cast<uint32_t>(side * columns * 256);
        return ramp[logic::fx::fire_heat(
            u, between(tongues[0], kColumns + 2, from[0] + up, over),
            between(flicker[0], kColumns * 3 + 2, from[1] + up * 3, over * 3))];
    }

  private:
    static void corners(uint8_t* to, uint32_t rows, uint32_t stride, uint32_t first, float columns,
                        uint32_t around, uint32_t time) {
        const auto n    = static_cast<uint32_t>(columns) + 2;
        const auto soft = static_cast<int32_t>(logic::ease8(time & 255));
        for (uint32_t c = 0; c < n; ++c) {
            const uint32_t at   = (around ? c % around : c) * 0x85EBCA77u;
            const uint32_t now  = logic::hash32(at + (time >> 8) * 0xC2B2AE3Du),
                           next = logic::hash32(at + ((time >> 8) + 1) * 0xC2B2AE3Du);
            for (uint32_t r = 0; r < rows; ++r) {
                const uint32_t row = (first + r) * 0x9E3779B1u;
                const auto a       = static_cast<int32_t>(logic::hash32(row ^ now) & 255),
                           b       = static_cast<int32_t>(logic::hash32(row ^ next) & 255);
                to[r * stride + c] = static_cast<uint8_t>(a + (b - a) * soft / 255);
            }
        }
    }
    static uint32_t between(const uint8_t* of, uint32_t stride, uint32_t up, uint32_t over) {
        const uint8_t* c  = of + (up >> 8) * stride + (over >> 8);
        const auto fu     = static_cast<int32_t>(logic::ease8(up & 255)),
                   fo     = static_cast<int32_t>(logic::ease8(over & 255));
        const int32_t one = c[0] + (c[stride] - c[0]) * fu / 255,
                      two = c[1] + (c[stride + 1] - c[1]) * fu / 255;
        return static_cast<uint32_t>(one + (two - one) * fo / 255);
    }

    uint8_t tongues[kRows + 2][kColumns + 2];
    uint8_t flicker[kRows * 3 + 2][kColumns * 3 + 2];
    logic::Rgb ramp[256];
    float columns;
    uint8_t from[2];  // where the base is in the first row
};

// The blobs of a sweep: spots that bounce off the four sides of what it crosses.
struct Spots {
    // On `length` by `wide` LED pitches.
    void draw(const logic::Palette& p, uint8_t param, const logic::FxTime& t, uint32_t length,
              float wide) {
        count = logic::fx::blob_count(param);
        // Together they light as much of the stage as they do of a strip, and
        // where it is but a row they are the ones of a strip.
        const auto high = static_cast<float>(length), parts = static_cast<float>(count + 1);
        const float round = std::sqrt(high * wide / (3.1415927f * parts)),
                    row   = std::fmax(high, wide) / (2 * parts);
        radius            = std::fmax(2.0f, std::fmax(round, row));
        const auto place  = [&](uint32_t h, uint32_t span) {
            return span ? static_cast<float>(logic::fx::blob_on_line256(h, t, span)) / 256 : 0.0f;
        };
        for (uint32_t k = 0; k < count; ++k) {
            const uint32_t h = logic::fx::blob_hash(k);
            spot[k]          = Spot{ place(h, length - 1),
                            place(logic::hash32(h), static_cast<uint32_t>(wide + 0.5f)),
                            p.c[k % p.n] };
        }
    }

    logic::Rgb at(float x, float y) const {
        const auto add = [](uint32_t a, uint32_t b) {
            return static_cast<uint8_t>(a + b < 255 ? a + b : 255);
        };
        logic::Rgb sum{ 0, 0, 0 };
        for (uint32_t k = 0; k < count; ++k) {
            const float dx = x - spot[k].x, dy = y - spot[k].y, off = dx * dx + dy * dy;
            if (off >= radius * radius) continue;
            const auto level   = static_cast<uint32_t>(255 - 255 * std::sqrt(off) / radius);
            const logic::Rgb c = logic::scale_rgb(spot[k].color, logic::ease8(level));
            sum                = logic::Rgb{ add(sum.r, c.r), add(sum.g, c.g), add(sum.b, c.b) };
        }
        return sum;
    }

  private:
    struct Spot {
        float x, y;
        logic::Rgb color;
    };
    uint32_t count = 0;
    float radius   = 0;
    Spot spot[logic::fx::kMaxBlobs];
};

// The lines of the last few effects drawn, as outputs in the same scene share
// theirs and a crossfade goes back and forth between two. ~50 kB.
class Lines {
  public:
    // RGB of each cell: the effect with all it does to its pixels.
    const uint8_t* colors(const config::Effect& e, const logic::FxTime& t, const Course& c) {
        const auto draw = [&](Line& l) {
            logic::fill_effect_run(l.px, sizeof(l.px), c.cells, 3, e, t,
                                   c.loop() ? logic::Run::Loop : logic::Run::Line);
        };
        return line(e, t, Of{ Of::Colors, c.loop(), c.cells, 0 }, draw).px;
    }
    // The phaser's level of each cell.
    const uint8_t* levels(const config::Effect& e, const logic::FxTime& t, const Course& c) {
        const auto draw = [&](Line& l) {
            const logic::Matricks m = logic::matricks_for(e, c.cells);
            const uint32_t n        = m.active ? m.virt : c.cells;
            for (uint32_t i = 0; i < n; ++i)
                l.px[i] = logic::phaser_dimmer(e, i, n, t);
            logic::expand_matricks(l.px, c.cells, 1, m);
        };
        return line(e, t, Of{ Of::Levels, false, c.cells, 0 }, draw).px;
    }
    const Flames& flames(const config::Effect& e, const logic::FxTime& t, const Course& c) {
        const bool around = c.shape == config::kAcrossCircles;
        const auto draw   = [&](Line& l) {
            l.flames.draw(logic::effect_palette(e), t, c.breadth, around);
        };
        return line(e, t, Of{ Of::Flames, around, 0, c.breadth }, draw).flames;
    }

  private:
    struct Of {  // what was drawn, for which line
        enum : uint8_t { Colors, Levels, Flames } what;
        bool closed;
        uint16_t cells;
        float breadth;
        bool operator==(const Of& o) const {
            return what == o.what && closed == o.closed && cells == o.cells && breadth == o.breadth;
        }
    };
    struct Line {
        config::Effect effect;
        logic::FxTime at;
        Of of;
        bool drawn = false;
        union {
            uint8_t px[Course::kMaxCells * 3];
            Flames flames;
        };
    };

    template <typename Draw>
    const Line& line(const config::Effect& e, const logic::FxTime& t, const Of& of, Draw draw) {
        for (const Line& l : line_)
            if (l.drawn && l.of == of && l.at.ms == t.ms && l.at.gen == t.gen && l.at.ph == t.ph &&
                l.at.step == t.step && std::memcmp(&l.effect, &e, sizeof(e)) == 0)
                return l;
        Line& l  = line_[next_];
        next_    = static_cast<uint8_t>((next_ + 1) % kLines);
        l.effect = e;
        l.at     = t;
        l.of     = of;
        l.drawn  = true;
        draw(l);
        return l;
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
    const bool sparks = e.generator == config::kSceneFxTwinkle,
               flames = e.generator == config::kSceneFxFire,
               spots  = e.generator == config::kSceneFxBlobs && c.shape == config::kAcrossSweep;
    if (!phaser_only && !sparks && !flames && !spots) {
        const uint8_t* line = lines.colors(e, t, c);
        c.each(stage, on, [&](uint32_t i, int32_t cell) {
            static constexpr uint8_t kDark[3] = {};
            const uint8_t* p                  = cell < 0 ? kDark : line + cell * 3;
            logic::set_px(dst, bpp, static_cast<uint16_t>(i), p[0], p[1], p[2]);
        });
        return;
    }
    // Every LED has a colour of its own, that the dimmers are laid over. Block,
    // Groups and Wings go along the line as ever; from side to side there are none.
    const logic::EffectDimmer dimmer(e);
    const uint8_t* levels    = dimmer.phaser ? lines.levels(e, t, c) : nullptr;
    const logic::Palette pal = logic::effect_palette(e);
    const logic::Matricks m  = logic::matricks_for(e, c.cells);
    const uint32_t values    = m.active ? m.virt : c.cells;
    const uint32_t climb     = (65535u << 8) / (values > 1 ? values - 1 : 1);
    const uint64_t ticks     = logic::fx::twinkle_ticks(t);
    const Flames* fire       = flames && !phaser_only ? &lines.flames(e, t, c) : nullptr;
    Spots blobs;
    if (spots && !phaser_only) blobs.draw(pal, e.param, t, values * m.block, c.wide);
    c.each_aside(stage, on, [&](uint32_t i, int32_t cell, float side) {
        const auto k = static_cast<uint16_t>(i);
        if (cell < 0) return logic::set_px(dst, bpp, k, 0, 0, 0);
        if (!phaser_only) {
            const uint32_t v = logic::matricks_value(static_cast<uint32_t>(cell), m);
            logic::Rgb own;
            if (fire) {
                own = fire->at(v * climb >> 8, side);
            } else if (spots) {
                own = blobs.at(static_cast<float>(v * m.block), side * c.wide);
            } else {
                const uint32_t px  = on.first + i * static_cast<uint32_t>(on.step),
                               led = static_cast<uint32_t>(on.output) << 16 | px / m.block;
                own                = logic::fx::twinkle_at(led ^ stage.salt, pal, e.param, ticks);
            }
            logic::set_px(dst, bpp, k, own);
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
