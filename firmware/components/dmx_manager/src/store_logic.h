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
#include "picture_logic.h"

namespace pixfrog::dmx::logic {

struct Stored {
    config::Scene scene{};
    // To add to the banks, after what they hold: the scene's parts count on it.
    config::Effect effects[config::kMaxSceneParts]{};
    config::Palette palettes[config::kMaxSceneParts]{};
    uint8_t num_effects  = 0;
    uint8_t num_palettes = 0;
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

// The colours `ride` asks for, among those `shown` has, as a palette of the bank + 1:
// one set by hand is kept whole, colours changed one by one go in their place. `own`
// when it asks for none, 0 when there is no room.
inline uint8_t palette_of(const EffectOverride& ride, const config::Effect& shown, uint8_t own,
                          Stored& st) {
    if (ride.palette >= 0 && static_cast<size_t>(ride.palette) < config::num_palettes() &&
        !any_color(ride))
        return static_cast<uint8_t>(ride.palette + 1);
    if (!any_color(ride)) return own;
    config::Palette p{};
    const bool whole = ride.num_colors > 0;
    p.num_colors     = whole ? static_cast<uint8_t>(ride.num_colors) : shown.num_colors;
    for (size_t k = 0; k < config::kSceneColorsMax; ++k)
        for (size_t j = 0; j < 3; ++j)
            p.colors[k][j] = whole && color_set(ride.color[k])
                               ? static_cast<uint8_t>(ride.color[k][j] < 0 ? 0 : ride.color[k][j])
                               : shown.colors[k][j];
    return static_cast<uint8_t>(bank_place(
                                    p, config::num_palettes(),
                                    [](size_t i) { return config::get_palette(i); }, st.palettes,
                                    st.num_palettes, same_palette) +
                                1);
}

// The part that shows what row `r` of layer `l` does. False when that is nothing of its
// own.
inline bool part_of_row(const Board& b, size_t l, size_t r, Stored& st, config::ScenePart& out) {
    const Row& row = b.rows[l][r];
    Asked a;
    Look shown, bare;
    const auto none = [](size_t, size_t) { return EffectOverride{}; };
    if (!row.asks() || !ask(b, l, r, none, a) || !resolve(a.from, a.ride, shown)) return false;
    EffectOverride ride = a.ride;
    // The numbers of a phaser that has no wave are nothing to remember.
    if (shown.effect.ph_wave == config::kPhaserNone)
        ride.ph_rate = ride.ph_spread = ride.ph_width = ride.ph_attack = ride.ph_decay = -1;
    out              = config::ScenePart{};
    out.row          = static_cast<uint8_t>(r);
    out.fixture_mode = config::pack_scene_mode(config::scene_mode_of(shown.mode),
                                               config::scene_reverse_of(shown.mode),
                                               static_cast<uint8_t>(l));
    out.across       = shown.across;
    config::Scene sc;
    if (a.from.scene >= 0 && config::copy_scene(static_cast<size_t>(a.from.scene), sc))
        if (const auto* p = config::scene_part_for(sc, a.from.layer, a.from.row))
            out.palette = p->palette;
    out.palette = palette_of(ride, shown.effect, out.palette, st);

    // The picture of everything, in other colours.
    if (r != config::kRowEverything && a.run == config::kRowEverything) {
        EffectOverride rest = row.ride;
        rest.palette        = -1;
        drop_colors(rest);
        if (!override_asks(rest)) {
            out.effect       = config::kSameEffect;
            out.fixture_mode = config::pack_scene_mode(config::kFixtureModeEach, false,
                                                       static_cast<uint8_t>(l));
            out.across       = config::Across{};
            return row.scene >= 0 || has_colours(row.ride);
        }
    }

    const auto which = static_cast<uint8_t>(shown.motion);
    if (which >= config::kBlackEffect &&
        (shown.dark || !override_asks(ride, kRideShape))) {  // kSteadyEffect, or dark
        out.effect = which;
        return true;
    }
    // The effect as tuned, in the colours of its own a palette stands in for.
    EffectOverride shape = ride;
    shape.palette        = -1;
    drop_colors(shape);
    shape.num_colors = config::kSceneColorsMax;
    resolve(a.from, shape, bare);
    if (which == config::kSteadyEffect) {
        bare.effect.generator  = shown.effect.generator;
        bare.effect.num_colors = shown.effect.num_colors;
    }
    const bool own_colors = out.palette == 0;
    const auto same       = [&](const config::Effect& x, const config::Effect& y) {
        return same_effect(x, y, own_colors);
    };
    if (which < config::num_effects() && same(config::get_effect(which), bare.effect)) {
        out.effect = which;
        return true;
    }
    out.effect = static_cast<uint8_t>(bank_place(
        bare.effect, config::num_effects(), [](size_t i) { return config::get_effect(i); },
        st.effects, st.num_effects, same));
    return true;
}

// nullptr, or why it cannot be: the scene that shows what `b` shows, in `st`.
// With the banks locked; nothing is added to them.
inline const char* store_board(const Board& b, const char* name, Stored& st) {
    config::Scene& sc = st.scene;
    std::strncpy(sc.name, name, sizeof(sc.name) - 1);
    config::close_name(sc.name);
    static_assert(config::kMaxSceneParts == 12);
    for (size_t l = 0; l < kLayers; ++l) {
        sc.layers[l]  = b.layers[l];
        uint32_t left = (1u << (config::get_groups().count + 1)) - 1;
        while (left) {
            config::ScenePart p;
            if (!part_of_row(b, l, next_row(b.rows[l], left), st, p)) continue;
            if (sc.num_parts == config::kMaxSceneParts)
                return "more than 12 looks at once: a scene holds 12 parts";
            sc.parts[sc.num_parts++] = p;
        }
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
