// What someone asks of the look a place shows, beside what its scene or its
// profile says: the slots of the DMX control universe, the live controls, a
// fixture's DMX channels. Shared by dmx_manager.h and the drawing code
// (dmx_logic.h), so it holds nothing of ESP-IDF.

#pragma once

#include <cstddef>
#include <cstdint>

#include "config_store.h"

namespace pixfrog::dmx {

// -1 = left as it is.
struct EffectOverride {
    int16_t bank      = -1;  // another effect of the bank altogether, or config::kPlainEffect
    int16_t palette   = -1;  // another palette of the bank
    int16_t speed     = -1;  // a tempo, 128 = as stored (logic::tempo_scaled)
    int16_t param     = -1;
    int16_t generator = -1;
    int16_t ph_wave   = -1;
    int16_t ph_rate   = -1;
    int16_t ph_spread = -1;
    int16_t ph_width  = -1;
    int16_t ph_attack = -1;
    int16_t ph_decay  = -1;
    int16_t block     = -1;
    int16_t groups    = -1;
    int16_t wings     = -1;
    int16_t reverse   = -1;  // 0 forward, 1 from the far end
    int16_t fix_mode  = -1;  // config::kFixtureMode*
    int16_t color[config::kSceneColorsMax][3];
    EffectOverride() {
        for (auto& c : color)
            c[0] = c[1] = c[2] = -1;
    }
};

// Its fields, by the names the web API gives them.
constexpr uint8_t kRideShows = 1;  // picks what is seen: a place showing nothing lights up in it
constexpr uint8_t kRideShape = 2;  // tunes one effect: picking another one drops it
constexpr uint8_t kRideStays = 4;  // a taste, not a look: a scene started there keeps it
struct OverrideField {
    const char* id;
    int16_t EffectOverride::* at;
    uint8_t max;
    uint8_t flags;                 // kRide*
    const char* (*name)(uint8_t);  // its values by name; nullptr = plain numbers
};
inline constexpr OverrideField kOverrideFields[] = {
    { "effect", &EffectOverride::bank, config::kPlainEffect, kRideShows, nullptr },
    { "palette", &EffectOverride::palette, config::kMaxPalettes - 1, kRideShows | kRideStays,
      nullptr },
    { "speed", &EffectOverride::speed, 255, kRideStays, nullptr },
    { "param", &EffectOverride::param, 255, kRideShape, nullptr },
    { "generator", &EffectOverride::generator, config::kSceneFxCount - 1, kRideShows | kRideShape,
      nullptr },
    { "wave", &EffectOverride::ph_wave, config::kPhaserWaveCount - 1, kRideShape,
      config::phaser_wave_id },
    { "rate", &EffectOverride::ph_rate, 255, kRideShape, nullptr },
    { "spread", &EffectOverride::ph_spread, 255, kRideShape, nullptr },
    { "width", &EffectOverride::ph_width, 255, kRideShape, nullptr },
    { "attack", &EffectOverride::ph_attack, 255, kRideShape, nullptr },
    { "decay", &EffectOverride::ph_decay, 255, kRideShape, nullptr },
    { "block", &EffectOverride::block, 255, kRideShape, nullptr },
    { "groups", &EffectOverride::groups, 255, kRideShape, nullptr },
    { "wings", &EffectOverride::wings, 255, kRideShape, nullptr },
    { "reverse", &EffectOverride::reverse, 1, 0, nullptr },
    { "mode", &EffectOverride::fix_mode, config::kFixtureModeCount - 1, 0,
      config::fixture_mode_id },
};
constexpr size_t kNumOverrideFields = sizeof(kOverrideFields) / sizeof(kOverrideFields[0]);

inline bool color_set(const int16_t (&c)[3]) {
    return c[0] >= 0 || c[1] >= 0 || c[2] >= 0;
}

// Asks for something in one of the fields of `flags` (0 = any at all).
inline bool override_asks(const EffectOverride& o, uint8_t flags = 0) {
    for (const auto& f : kOverrideFields)
        if (o.*f.at >= 0 && (!flags || (f.flags & flags))) return true;
    if (flags && !(flags & (kRideShows | kRideStays))) return false;
    for (const auto& c : o.color)
        if (color_set(c)) return true;
    return false;
}

inline bool same_override(const EffectOverride& a, const EffectOverride& b) {
    for (const auto& f : kOverrideFields)
        if (a.*f.at != b.*f.at) return false;
    for (size_t k = 0; k < config::kSceneColorsMax; ++k)
        for (size_t j = 0; j < 3; ++j)
            if (a.color[k][j] != b.color[k][j]) return false;
    return true;
}

// `over`, and `under` where it asks for nothing. An effect of `over` is the
// whole of it, and so is a palette: what `under` tuned of its own stays out.
inline EffectOverride layered(const EffectOverride& over, const EffectOverride& under) {
    EffectOverride r = over;
    for (const auto& f : kOverrideFields)
        if (r.*f.at < 0 && !(over.bank >= 0 && (f.flags & kRideShape))) r.*f.at = under.*f.at;
    if (over.palette >= 0) return r;
    for (size_t k = 0; k < config::kSceneColorsMax; ++k)
        if (!color_set(r.color[k]))
            for (size_t j = 0; j < 3; ++j)
                r.color[k][j] = under.color[k][j];
    return r;
}

// A change to an override: the fields it names, each to a value or back to -1.
struct OverrideEdit {
    EffectOverride to;
    uint32_t fields = 0;  // bit n = kOverrideFields[n]
    uint8_t colors  = 0;  // bit k = colour k

    bool any() const { return fields != 0 || colors != 0; }
};

inline void apply_edit(EffectOverride& o, const OverrideEdit& e) {
    // An effect comes as it is, a palette whole: what tuned the last one goes.
    const auto clear = [&](uint8_t flag) {
        for (const auto& f : kOverrideFields)
            if (f.flags & flag) o.*f.at = -1;
    };
    const auto named = [&](int16_t EffectOverride::* at) {
        for (size_t n = 0; n < kNumOverrideFields; ++n)
            if (kOverrideFields[n].at == at) return ((e.fields >> n) & 1) != 0;
        return false;
    };
    if (named(&EffectOverride::bank)) clear(kRideShape);
    if (named(&EffectOverride::palette))
        for (auto& c : o.color)
            c[0] = c[1] = c[2] = -1;
    for (size_t n = 0; n < kNumOverrideFields; ++n)
        if ((e.fields >> n) & 1) o.*kOverrideFields[n].at = e.to.*kOverrideFields[n].at;
    for (size_t k = 0; k < config::kSceneColorsMax; ++k)
        if ((e.colors >> k) & 1)
            for (size_t j = 0; j < 3; ++j)
                o.color[k][j] = e.to.color[k][j];
}

}  // namespace pixfrog::dmx
