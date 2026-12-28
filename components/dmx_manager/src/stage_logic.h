// Where every LED hangs: the shapes of the stage plan (config::StageConfig)
// turned into positions, in LED pitches, x to the right and y down.
//
// Header-only and free of ESP-IDF headers, like dmx_logic.h: compiled into the
// web UI's drawing engine (web_config/engine) and into the host tests.
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>

#include "config_store.h"
#include "dmx_logic.h"
#include "led_protocols.h"

namespace pixfrog::dmx::stage {

struct Point {
    float x, y;
};

inline Point point_of(const config::StageItem& it, size_t k) {
    return Point{ it.points[k][0] * 0.25f, it.points[k][1] * 0.25f };
}

// `leds` LEDs on the shape of `it`, evenly: led(i) is where the i-th is. On a
// path each sits in the middle of its share of the length, so the pitch stays
// even from one bar to the next when they touch.
class Shape {
  public:
    Shape(const config::StageItem& item, uint16_t leds) : it_(item), leds_(leds) {
        segments_ = item.shape == config::kStagePath && (item.arg & 1) ? item.count
                                                                       : item.count - 1u;
        for (size_t k = 0; k < segments_; ++k) {
            const Point a = point_of(it_, k), b = point_of(it_, (k + 1) % it_.count);
            upto_[k + 1] = upto_[k] +
                           std::sqrt((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y));
        }
    }

    Point led(uint16_t i) const {
        if (it_.shape == config::kStageRing) {
            const Point c = point_of(it_, 0), first = point_of(it_, 1);
            const float turn = (it_.arg & 1 ? -6.2831853f : 6.2831853f) * static_cast<float>(i) /
                               static_cast<float>(leds_);
            const float s = std::sin(turn), k = std::cos(turn);
            const float dx = first.x - c.x, dy = first.y - c.y;
            return Point{ c.x + dx * k - dy * s, c.y + dx * s + dy * k };
        }
        if (it_.shape == config::kStageGrid) {
            const uint32_t rows = it_.arg & ~config::kStageSameWay & 0xFFu;
            const uint32_t cols = (leds_ + rows - 1) / rows, row = i / cols;
            const bool back    = (row & 1) && !(it_.arg & config::kStageSameWay);
            const uint32_t col = back ? cols - 1 - i % cols : i % cols;
            return across((static_cast<float>(col) + 0.5f) / static_cast<float>(cols),
                          (static_cast<float>(row) + 0.5f) / static_cast<float>(rows));
        }
        const float at = (static_cast<float>(i) + 0.5f) * upto_[segments_] /
                         static_cast<float>(leds_);
        size_t k = 0;
        while (k + 1 < segments_ && upto_[k + 1] <= at)
            ++k;
        const Point a = point_of(it_, k), b = point_of(it_, (k + 1) % it_.count);
        const float len = upto_[k + 1] - upto_[k], u = len > 0 ? (at - upto_[k]) / len : 0;
        return Point{ a.x + (b.x - a.x) * u, a.y + (b.y - a.y) * u };
    }

  private:
    // A grid's point `u` of the way along its rows and `v` down its columns.
    Point across(float u, float v) const {
        const Point a = point_of(it_, 0), b = point_of(it_, 1), d = point_of(it_, 2);
        return Point{ a.x + (b.x - a.x) * u + (d.x - a.x) * v,
                      a.y + (b.y - a.y) * u + (d.y - a.y) * v };
    }

    const config::StageItem& it_;
    uint16_t leds_;
    size_t segments_;
    float upto_[config::kStagePointsMax + 1] = {};  // the path's length up to each point
};

// Calls visit(fixture, index in it, physical LED) for each LED of the strip
// that has a place on the plan, in strip order. The fixture is kStageRest for
// those outside every fixture; a dead LED between two fixtures hangs nowhere.
template <typename Visit> inline void each_led(const config::ChannelConfig& cc, Visit visit) {
    const size_t nf      = config::fixture_count(cc.fixtures, config::kMaxFixtures);
    const size_t ng      = logic::channel_gap_count(cc);
    const uint32_t count = led::is_off(cc.protocol) ? 0 : logic::channel_physical_pixels(cc);
    size_t f             = 0;
    uint16_t rest        = 0;
    for (uint32_t p = 0; p < count; ++p) {
        while (f < nf &&
               p >= static_cast<uint32_t>(cc.fixtures[f].pos) + config::fixture_len(cc.fixtures[f]))
            ++f;
        if (f < nf && p >= cc.fixtures[f].pos)
            visit(static_cast<uint8_t>(f), static_cast<uint16_t>(p - cc.fixtures[f].pos), p);
        else if (nf == 0 || led::live_index(p, cc.gaps, ng) >= 0)
            visit(config::kStageRest, rest++, p);
    }
}

// One thing on the stage: a fixture, or what an output has outside them.
struct Unit {
    config::StageItem at;
    uint16_t leds;  // on its shape
    bool placed;    // by the plan; false = laid out by lay_out()
};
constexpr size_t kMaxUnits = config::kNumChannels * (config::kMaxFixtures + 1);

struct Box {
    float x0, y0, x1, y1;
    bool empty = true;
    void add(Point p) {
        if (empty) *this = Box{ p.x, p.y, p.x, p.y, false };
        if (p.x < x0) x0 = p.x;
        if (p.x > x1) x1 = p.x;
        if (p.y < y0) y0 = p.y;
        if (p.y > y1) y1 = p.y;
    }
    void add(const config::StageItem& it) {
        if (it.shape == config::kStageRing) {
            const Point c = point_of(it, 0), p = point_of(it, 1);
            const float r = std::sqrt((p.x - c.x) * (p.x - c.x) + (p.y - c.y) * (p.y - c.y));
            add(Point{ c.x - r, c.y - r });
            add(Point{ c.x + r, c.y + r });
            return;
        }
        for (size_t k = 0; k < it.count; ++k)
            add(point_of(it, k));
        if (it.shape == config::kStageGrid) {
            const Point a = point_of(it, 0), b = point_of(it, 1), d = point_of(it, 2);
            add(Point{ b.x + d.x - a.x, b.y + d.y - a.y });
        }
    }
};

// Everything on the outputs (`chan(o)`, each a config::ChannelConfig), with
// its place: the plan's, else in rows under what the plan places — a row an
// output, its fixtures end to end. Returns the count, output by output and
// fixture by fixture, what is outside them last.
template <typename Chan>
inline size_t lay_out(Chan chan, const config::StageConfig& plan, Unit* out, size_t cap) {
    size_t n = 0;
    for (uint8_t o = 0; o < config::kNumChannels; ++o) {
        each_led(chan(o), [&](uint8_t fixture, uint16_t index, uint32_t) {
            size_t k = n;
            while (k > 0 && out[k - 1].at.output == o && out[k - 1].at.fixture != fixture)
                --k;
            if (k > 0 && out[k - 1].at.output == o) {
                out[k - 1].leds = static_cast<uint16_t>(index + 1);
            } else if (n < cap) {
                // The LEDs of no fixture stay last, whichever came first.
                size_t to = n++;
                if (fixture != config::kStageRest && to > 0 && out[to - 1].at.output == o &&
                    out[to - 1].at.fixture == config::kStageRest) {
                    out[to] = out[to - 1];
                    --to;
                }
                out[to] = Unit{ { o, fixture, config::kStagePath, 0, 2, {} }, 1, false };
            }
        });
    }

    Box box{};
    config::StageItem it;
    for (size_t at = 0; (at = config::stage_read(plan, at, it)) != 0;)
        for (size_t k = 0; k < n; ++k)
            if (out[k].at.output == it.output && out[k].at.fixture == it.fixture) {
                out[k].at     = it;
                out[k].placed = true;
                box.add(it);
            }

    constexpr float kGap = 2;  // between two in a row
    const auto each_row  = [&](auto unit, auto end) {
        for (size_t k = 0; k < n;) {
            const uint8_t o = out[k].at.output;
            float x         = box.empty ? 0 : box.x0;
            const float x0  = x;
            for (; k < n && out[k].at.output == o; ++k)
                if (!out[k].placed) {
                    unit(out[k], x);
                    x += static_cast<float>(out[k].leds) + kGap;
                }
            if (x > x0) end(x - x0 - kGap);
        }
    };
    float widest = 0;
    each_row([](Unit&, float) {}, [&](float w) { widest = w > widest ? w : widest; });
    const float step = widest / 14 > 6 ? widest / 14 : 6;  // room enough to tell them apart
    float y          = box.empty ? 0 : box.y1 + step;
    const auto q     = [](float v) {
        const float s = v * 4;
        return static_cast<int16_t>(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
    };
    each_row(
        [&](Unit& u, float x) {
            u.at.points[0][0] = q(x);
            u.at.points[1][0] = q(x + static_cast<float>(u.leds));
            u.at.points[0][1] = u.at.points[1][1] = q(y);
        },
        [&](float) { y += step; });
    return n;
}

}  // namespace pixfrog::dmx::stage
