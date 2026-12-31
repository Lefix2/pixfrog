// store_logic — what plays, as a scene of the list. A look somebody tuned by
// hand is in no bank: its effect and its colours join them under the scene's
// name, unless one there is the same already.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "board_logic.h"
#include "config_store.h"
#include "dmx_logic.h"
#include "effect_override.h"

namespace pixfrog::dmx::logic {

struct Stored {
    config::Scene scene{};
    // To add to the banks, after what they hold: the scene's parts count on it.
    config::Effect effects[config::kMaxSceneParts]{};
    config::Palette palettes[config::kMaxSceneParts]{};
    uint8_t num_effects  = 0;
    uint8_t num_palettes = 0;
    bool wider           = false;  // a group plays on some of its bars; the scene takes them all
};

// The same look, whatever they are called — and whatever their colours, for a
// part that brings its own.
inline bool same_effect(config::Effect a, config::Effect b, bool colors) {
    for (config::Effect* e : { &a, &b }) {
        config::sanitize_effect(*e);
        std::memset(e->name, 0, sizeof(e->name));
        for (size_t k = colors ? e->num_colors : 0; k < config::kSceneColorsMax; ++k)
            std::memset(e->colors[k], 0, sizeof(e->colors[k]));
    }
    return std::memcmp(&a, &b, sizeof(a)) == 0;
}
inline bool same_palette(config::Palette a, config::Palette b) {
    config::sanitize_palette(a);
    config::sanitize_palette(b);
    return a.num_colors == b.num_colors && std::memcmp(a.colors, b.colors, a.num_colors * 3u) == 0;
}

// The place of `item` in a bank of `count` and in what is to be added to it;
// added there when it is in neither. -1 when that is full.
template <typename T, typename Get, typename Same>
inline int bank_place(const T& item, size_t count, Get get, T* added, uint8_t& num_added,
                      Same same) {
    for (size_t i = 0; i < count; ++i)
        if (same(get(i), item)) return static_cast<int>(i);
    for (size_t j = 0; j < num_added; ++j)
        if (same(added[j], item)) return static_cast<int>(count + j);
    if (num_added == config::kMaxSceneParts) return -1;
    added[num_added] = item;
    return static_cast<int>(count + num_added++);
}

// The part that shows what `ride` makes of a scene, or of the live look `own`,
// on `output` or along `group`. False when nothing is there to show.
inline bool part_of_look(int scene, const config::ScenePart& own, size_t output, int group,
                         EffectOverride ride, Stored& st, config::ScenePart& out) {
    Drawn shown, bare;
    if (!resolve(scene, own, output, group, ride, shown)) return false;
    // The numbers of a phaser that has no wave are nothing to remember.
    if (shown.effect.ph_wave == config::kPhaserNone)
        ride.ph_rate = ride.ph_spread = ride.ph_width = ride.ph_attack = ride.ph_decay = -1;
    out = own;
    config::Scene sc;
    if (scene >= 0 && config::copy_scene(static_cast<size_t>(scene), sc))
        if (const auto* p = group >= 0 ? config::scene_part_for_group(sc, group)
                                       : config::scene_part_for(sc, output))
            out = *p;
    out.mask         = group >= 0 ? 0 : static_cast<uint8_t>(1u << output);
    out.fixture_mode = config::pack_scene_mode(config::scene_mode_of(shown.mode),
                                               config::scene_reverse_of(shown.mode), group);
    out.across       = shown.across;

    if (any_color(ride)) {
        // A palette set by hand is kept whole; colours changed one by one, as
        // they show among those of the look.
        config::Palette p{};
        const bool whole = ride.num_colors > 0;
        p.num_colors     = whole ? static_cast<uint8_t>(ride.num_colors) : shown.effect.num_colors;
        for (size_t k = 0; k < config::kSceneColorsMax; ++k)
            for (size_t j = 0; j < 3; ++j)
                p.colors[k][j] = whole && color_set(ride.color[k])
                                   ? static_cast<uint8_t>(ride.color[k][j] < 0 ? 0
                                                                               : ride.color[k][j])
                                   : shown.effect.colors[k][j];
        const int at = bank_place(
            p, config::num_palettes(), [](size_t i) { return config::get_palette(i); }, st.palettes,
            st.num_palettes, same_palette);
        out.palette = static_cast<uint8_t>(at + 1);
    } else if (ride.palette >= 0 && static_cast<size_t>(ride.palette) < config::num_palettes()) {
        out.palette = static_cast<uint8_t>(ride.palette + 1);
    }

    const auto which = static_cast<uint8_t>(shown.motion);
    const bool tuned = override_asks(ride, kRideShape);
    if (which == config::kSteadyEffect && !tuned) {
        out.effect = config::kSteadyEffect;
        return true;
    }
    // The effect as tuned, in the colours of its own a palette stands in for.
    EffectOverride shape = ride;
    shape.palette        = -1;
    drop_colors(shape);
    shape.num_colors = config::kSceneColorsMax;
    resolve(scene, own, output, group, shape, bare);
    if (which == config::kSteadyEffect) {
        bare.effect.generator  = shown.effect.generator;
        bare.effect.num_colors = shown.effect.num_colors;
    }
    const bool own_colors = out.palette == 0;
    const auto same       = [&](const config::Effect& a, const config::Effect& b) {
        return same_effect(a, b, own_colors);
    };
    if (which < config::num_effects() && same(config::get_effect(which), bare.effect)) {
        out.effect = which;
        return true;
    }
    const int at = bank_place(
        bare.effect, config::num_effects(), [](size_t i) { return config::get_effect(i); },
        st.effects, st.num_effects, same);
    out.effect = static_cast<uint8_t>(at);
    return true;
}

// nullptr, or why it cannot be: the scene that shows what `b` shows, in `st`.
// With the banks locked; nothing is added to them.
inline const char* store_board(const Board& b, const char* name, Stored& st) {
    config::Scene& sc = st.scene;
    std::strncpy(sc.name, name, sizeof(sc.name) - 1);
    config::close_name(sc.name);
    const auto add = [&](const config::ScenePart& p) {
        for (size_t k = 0; k < sc.num_parts; ++k) {
            config::ScenePart& at  = sc.parts[k];
            config::ScenePart same = p;
            same.mask              = at.mask;
            if (config::part_group(p) < 0 && std::memcmp(&same, &at, sizeof(at)) == 0) {
                at.mask |= p.mask;
                return true;
            }
        }
        if (sc.num_parts == config::kMaxSceneParts) return false;
        sc.parts[sc.num_parts++] = p;
        return true;
    };
    constexpr const char* kFull = "more than 8 looks at once: a scene holds 8 parts";

    config::ScenePart p;
    for (size_t o = 0; o < config::kNumChannels; ++o) {
        const Look& l = b.outputs[o].now;
        if (part_of_look(l.scene, l.part, o, -1, l.ride, st, p) && !add(p)) return kFull;
    }
    // The groups: a part covers those before it, so a play comes after the ones
    // it covers.
    uint32_t left = 0;
    for (size_t i = 0; i < kMaxPlays; ++i)
        if (b.plays[i].scene != kNoScene) left |= 1u << i;
    const auto& groups = config::get_groups();
    // Some bar of play `i`'s group shows another of `plays` — or no play at all.
    const auto covered = [&](size_t i, uint32_t plays, bool or_none) {
        const auto& g = groups.groups[b.plays[i].group];
        for (size_t m = 0; m < g.count; ++m) {
            const int8_t at = b.owner[g.members[m].output][g.members[m].fixture];
            if (at < 0 ? or_none : at != static_cast<int8_t>(i) && ((plays >> at) & 1)) return true;
        }
        return false;
    };
    const auto covers = [&](size_t i, uint32_t plays) {
        for (size_t k = 0; k < kMaxPlays; ++k)
            if (k != i && ((plays >> k) & 1) && covered(k, 1u << i, false)) return true;
        return false;
    };
    while (left) {
        size_t next = 0;
        while (next < kMaxPlays && !(((left >> next) & 1) && !covers(next, left)))
            ++next;
        if (next == kMaxPlays)  // each covers another: no order shows that
            for (next = 0; !((left >> next) & 1);)
                ++next;
        left &= ~(1u << next);
        if (covered(next, ~left, true)) st.wider = true;
        const Play& pl = b.plays[next];
        if (static_cast<size_t>(pl.group) < groups.count &&
            part_of_look(pl.scene, pl.part, 0, pl.group, b.groups[pl.group].now, st, p) && !add(p))
            return kFull;
    }
    if (sc.num_parts == 0) return "nothing plays";

    const auto label = [&](char* to, size_t cap, size_t j) {
        if (j == 0) {
            std::snprintf(to, cap, "%s", sc.name);
            return;
        }
        char base[13];
        std::snprintf(base, sizeof(base), "%.12s", sc.name);
        config::close_name(base);
        std::snprintf(to, cap, "%s %c", base, static_cast<char>('1' + j));
    };
    for (size_t j = 0; j < st.num_effects; ++j)
        label(st.effects[j].name, sizeof(st.effects[j].name), j);
    for (size_t j = 0; j < st.num_palettes; ++j)
        label(st.palettes[j].name, sizeof(st.palettes[j].name), j);
    return nullptr;
}

}  // namespace pixfrog::dmx::logic
