// picture_logic — what the board comes to on each fixture: the looks it asks for,
// resolved, one over the other, and how they are laid over each other.
//
// On a layer a fixture shows one look: that of the group taken last among those it
// is in, or else everything's. A group follows everything for what it does not
// set itself: with no effect of its own it is the same picture in its own colours,
// drawn along the same run; with one, it runs along the group, in the colours and
// at the tempo of everything when it has none.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "board_logic.h"
#include "config_store.h"
#include "dmx_logic.h"
#include "effect_override.h"

namespace pixfrog::dmx::logic {

constexpr size_t kMaxRun   = config::kNumChannels * config::kMaxFixtures;  // of everything
constexpr size_t kMaxLooks = kLayers * kRows;

// What a place draws.
struct Look {
    config::Effect effect;
    config::Across across;  // config::ScenePart::across
    uint32_t motion;        // the same effect moving: the key of its clock (FxClock)
    uint32_t sum;           // of what it looks like, its motion aside
    uint8_t mode;           // config::ScenePart::fixture_mode
    uint8_t layer;
    uint8_t clock;  // the row whose clock it goes by
    uint8_t run;    // and the one whose fixtures it runs along
    bool desk;      // the desk's
    bool dark;      // kBlackEffect
};

inline uint32_t mix(uint32_t h, const void* of, size_t n) {  // FNV-1a
    const auto* b = static_cast<const uint8_t*>(of);
    for (size_t i = 0; i < n; ++i)
        h = (h ^ b[i]) * 16777619u;
    return h;
}

// `e` as `ride` has it, `which` being its place in the bank. The colours are no part
// of the motion: they fade over it.
inline void finish_look(config::Effect& e, uint8_t which, const EffectOverride& ride, Look& out) {
    apply_effect_override(e, ride);
    // The colours alone, still: one is a wash, several blend along the run.
    if (which == config::kSteadyEffect && ride.generator < 0)
        e.generator = config::effect_num_colors(e) > 1 ? config::kSceneFxGradient
                                                       : config::kSceneFxSolid;
    out.dark = which == config::kBlackEffect;
    if (out.dark) e = config::Effect{};
    out.motion = which | (static_cast<uint32_t>(ride.generator + 1) << 8);
}

// The part that plays at a place, and where its effect comes from.
struct Source {
    int8_t scene           = kNoScene;  // or kLiveLook: `part` then
    uint8_t layer          = 0;
    uint8_t row            = config::kRowEverything;
    config::ScenePart part = kSteadyPart;
};

// What `from` shows as `ride` asks, into `out`. False when the scene has nothing there.
inline bool resolve(const Source& from, const EffectOverride& ride, Look& out) {
    const int pal         = ride.num_colors >= 0 ? config::kNoPalette : ride.palette;
    uint8_t which         = config::kSteadyEffect;
    config::ScenePart own = from.part;
    if (from.scene == kLiveLook)
        config::copy_part_look(own, out.effect, ride.bank, pal, &which);
    else if (from.scene < 0 ||
             !config::copy_scene_look(static_cast<size_t>(from.scene), from.layer, from.row,
                                      out.effect, own, ride.bank, pal, &which))
        return false;
    finish_look(out.effect, which, ride, out);
    out.mode   = apply_mode_override(own.fixture_mode, ride);
    out.across = apply_across_override(own.across, ride);
    return true;
}

// What the desk and the live controls ask of a place together, value by value.
inline EffectOverride asked(const Board& b, const EffectOverride& desk,
                            const EffectOverride& live) {
    return config::outranks(b.ranks.order, config::Source::Live, config::Source::Desk)
             ? layered(live, desk)
             : layered(desk, live);
}

inline bool has_colours(const EffectOverride& o) {
    return o.palette >= 0 || any_color(o);
}
inline void take_colours(EffectOverride& to, const EffectOverride& from) {
    to.palette    = from.palette;
    to.num_colors = from.num_colors;
    std::memcpy(to.color, from.color, sizeof(to.color));
}

// The look of row `r` of layer `l`: where it comes from, what is ridden on it, the
// rows whose fixtures it runs along and whose clock it goes by. `desk(l, r)`: what the
// control universe asks there (an EffectOverride). False when it shows nothing.
struct Asked {
    Source from;
    EffectOverride ride;
    uint8_t run, clock;
    bool desk;
};
template <typename Desk>
inline bool ask(const Board& b, size_t l, size_t r, Desk desk, Asked& out) {
    const Row& own = b.rows[l][r];
    out.from       = Source{ own.scene, static_cast<uint8_t>(l), static_cast<uint8_t>(r) };
    out.ride       = asked(b, desk(l, r), own.ride);
    out.run = out.clock = static_cast<uint8_t>(r);
    out.desk            = own.desk;
    if (r == config::kRowEverything) return own.shows();

    EffectOverride& ride       = out.ride;
    const Row& all             = b.rows[l][config::kRowEverything];
    const EffectOverride under = asked(b, desk(l, config::kRowEverything), all.ride);
    bool same                  = !own.shows();
    config::Scene sc;
    if (same) {
        if (!all.shows() || !override_asks(ride)) return false;
        out.desk = all.desk;
    } else if (ride.bank < 0 && own.scene == kLiveLook) {
        same = all.shows();
    } else if (ride.bank < 0 && config::copy_scene(static_cast<size_t>(own.scene), sc)) {
        const auto* part = config::scene_part_for(sc, l, static_cast<uint8_t>(r));
        same             = part && part->effect == config::kSameEffect && all.shows();
        if (same && !has_colours(ride))
            ride.palette = static_cast<int16_t>(config::part_palette(*part));
    }
    if (same && ride.bank < 0) {
        const bool along = ride.fix_mode >= 0 || ride.across >= 0 || ride.reverse >= 0;
        ride             = layered(ride, under);
        out.from         = Source{ all.scene, static_cast<uint8_t>(l), config::kRowEverything };
        out.clock        = config::kRowEverything;
        if (!along) out.run = config::kRowEverything;
        return true;
    }
    if (own.scene >= 0) return true;
    // A look of its own: along the group, and the rest from everything.
    out.from.scene             = kLiveLook;
    out.from.part.fixture_mode = config::pack_scene_mode(config::kFixtureModeChain);
    if (!has_colours(ride)) {
        take_colours(ride, under);
        if (!has_colours(ride) && all.scene >= 0 &&
            config::copy_scene(static_cast<size_t>(all.scene), sc))
            if (const auto* p = config::scene_part_for(sc, l, config::kRowEverything))
                ride.palette = static_cast<int16_t>(config::part_palette(*p));
    }
    if (ride.speed < 0) ride.speed = under.speed;
    return true;
}

// A trigger's own look.
inline void look_of_trigger(const config::Trigger& t, Look& out) {
    const config::ScenePart part{ config::kRowEverything, t.effect, t.fixture_mode, t.palette,
                                  t.across };
    EffectOverride ride;
    if (t.speed) ride.speed = t.speed;
    resolve(Source{ kLiveLook, 0, config::kRowEverything, part }, ride, out);
}

// ── The picture ─────────────────────────────────────────────────────────────

// What every fixture shows, the layers one over the other.
struct Picture {
    Look looks[kMaxLooks];  // the lower layers first
    size_t count = 0;
    int8_t shown[kLayers][config::kNumChannels][config::kMaxFixtures];  // of `looks`, -1 = none
    config::SceneLayer layers[kLayers]{};

    Picture() { clear(); }
    void clear() {
        count = 0;
        std::memset(shown, -1, sizeof(shown));
    }

    // The lowest layer seen on a fixture: the ones under it, and what the output
    // shows by itself, are covered. -1 = not even that is.
    int lowest(size_t o, size_t f) const {
        for (int l = kLayers - 1; l >= 0; --l)
            if (shown[l][o][f] >= 0 && layers[l].blend == config::kBlendCover && !layers[l].dim)
                return l;
        return -1;
    }
    // Two fixtures, or the same one in two frames, that show the same have the same.
    uint32_t sum(size_t o, size_t f) const {
        const int from = lowest(o, f);
        uint32_t h     = from < 0 ? 1 : 2;
        for (size_t l = from < 0 ? 0 : static_cast<size_t>(from); l < kLayers; ++l) {
            const int8_t k = shown[l][o][f];
            if (k < 0) continue;
            h = mix(h, &looks[k].sum, sizeof(looks[k].sum));
            h = mix(h, &layers[l].blend, 1);
        }
        return h;
    }
};

// Of the board `b`, with the fixtures `lit(output, fixture)` says there are.
template <typename Desk, typename Lit>
inline void build_picture(const Board& b, const config::GroupsConfig& groups, Desk desk, Lit lit,
                          Picture& p) {
    p.clear();
    for (size_t l = 0; l < kLayers; ++l) {
        p.layers[l] = b.layers[l];
        if (b.layers[l].dim == 255) continue;
        uint32_t left = 0;
        for (size_t r = 0; r <= groups.count && r < kRows; ++r)
            if (b.rows[l][r].asks() || override_asks(desk(l, r))) left |= 1u << r;
        while (left) {
            const size_t r = next_row(b.rows[l], left);
            Asked a;
            Look& look = p.looks[p.count];
            if (!ask(b, l, r, desk, a) || !resolve(a.from, a.ride, look)) continue;
            look.layer            = static_cast<uint8_t>(l);
            look.run              = a.run;
            look.clock            = a.clock;
            look.desk             = a.desk;
            uint32_t h            = mix(2166136261u, &look.effect.generator,
                                        sizeof(look.effect) - offsetof(config::Effect, generator));
            h                     = mix(h, &look.across, sizeof(look.across));
            const uint8_t where[] = { look.mode, look.run, look.dark };
            look.sum              = mix(h, where, sizeof(where));
            const auto id         = static_cast<int8_t>(p.count);
            bool seen             = false;
            const auto show       = [&](size_t o, size_t f) {
                if (b.covered(o, look.desk) || !lit(o, f)) return;
                p.shown[l][o][f] = id;
                seen             = true;
            };
            if (r == config::kRowEverything) {
                for (size_t o = 0; o < config::kNumChannels; ++o)
                    for (size_t f = 0; f < config::kMaxFixtures; ++f)
                        show(o, f);
            } else {
                const config::FixtureGroup& g = groups.groups[r - 1];
                for (size_t m = 0; m < g.count; ++m)
                    show(g.members[m].output, g.members[m].fixture);
            }
            if (seen) ++p.count;
        }
    }
}

}  // namespace pixfrog::dmx::logic
