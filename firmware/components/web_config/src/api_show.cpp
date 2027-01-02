// Show control API: the DMX control universe and its OFL fixture profile,
// /api/control, the fixtures' DMX profiles, the effects, palettes and scenes.

#include "web_internal.h"

namespace pixfrog::web::impl {

// ── DMX control universe JSON ───────────────────────────────────────────────
// {"enabled":true,"universe":100,"address":1,"footprint":6,
//  "slots":[{"fn":"master","group":-1,"index":0,"fine":true,"layer":0}, ...]}

cJSON* build_control_json() {
    const auto& c = config::get_control();
    cJSON* jc     = cJSON_CreateObject();
    cJSON_AddBoolToObject(jc, "enabled", c.enabled);
    cJSON_AddNumberToObject(jc, "universe", c.universe);
    cJSON_AddNumberToObject(jc, "address", c.address);
    cJSON_AddNumberToObject(jc, "footprint", static_cast<double>(config::control_footprint(c)));
    // Whether the universe pool had a slot left for it (the outputs come
    // first): false = the desk is not heard. Follows the last LUT rebuild.
    cJSON_AddBoolToObject(jc, "mapped", !c.enabled || dmx::control_pool_slot() >= 0);
    cJSON_AddNumberToObject(jc, "pool", static_cast<double>(dmx::kNumUniverses));
    cJSON* js = cJSON_CreateArray();
    for (size_t i = 0; i < c.count; ++i) {
        const auto& sl = c.slots[i];
        cJSON* j       = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "fn", config::ctl_fn_id(sl.fn));
        cJSON_AddNumberToObject(j, "group", config::group_of_row(sl.row));  // -1 = everything
        cJSON_AddNumberToObject(j, "index", sl.index);
        cJSON_AddBoolToObject(j, "fine", (sl.flags & config::kCtlFlagFine) != 0);
        cJSON_AddNumberToObject(j, "layer", config::control_slot_layer(sl));
        cJSON_AddItemToArray(js, j);
    }
    cJSON_AddItemToObject(jc, "slots", js);
    return jc;
}

// Applies the fields present in `jc` onto `c`. False (with *why) on anything
// out of range: nothing is half-applied by the caller then.
bool apply_control_json(const cJSON* jc, config::ControlConfig& c, const char** why) {
    const cJSON* it = cJSON_GetObjectItemCaseSensitive(jc, "enabled");
    if (it) {
        if (!cJSON_IsBool(it)) return *why = "enabled: boolean", false;
        c.enabled = cJSON_IsTrue(it) ? 1 : 0;
    }
    it = cJSON_GetObjectItemCaseSensitive(jc, "universe");
    if (it) {
        if (!cJSON_IsNumber(it) || !(it->valuedouble >= 0 && it->valuedouble <= 32767))
            return *why = "universe: 0..32767", false;
        c.universe = static_cast<uint16_t>(it->valuedouble);
    }
    it = cJSON_GetObjectItemCaseSensitive(jc, "address");
    if (it) {
        if (!cJSON_IsNumber(it) || !(it->valuedouble >= 1 && it->valuedouble <= 512))
            return *why = "address: 1..512", false;
        c.address = static_cast<uint16_t>(it->valuedouble);
    }
    it = cJSON_GetObjectItemCaseSensitive(jc, "preset");
    if (it) {
        if (cJSON_IsString(it) && strcmp(it->valuestring, "simple") == 0)
            config::control_apply_preset(c, config::ControlPreset::Simple);
        else if (cJSON_IsString(it) && strcmp(it->valuestring, "full") == 0)
            config::control_apply_preset(c, config::ControlPreset::Full);
        else
            return *why = "preset: simple|full", false;
    }
    it = cJSON_GetObjectItemCaseSensitive(jc, "slots");
    if (it) {
        if (!cJSON_IsArray(it) ||
            cJSON_GetArraySize(it) > static_cast<int>(config::kMaxControlSlots))
            return *why = "slots: array of at most 32", false;
        config::ControlSlot parsed[config::kMaxControlSlots]{};
        size_t n = 0;
        for (const cJSON* js = it->child; js; js = js->next) {
            const cJSON* fn = cJSON_GetObjectItemCaseSensitive(js, "fn");
            const int f     = cJSON_IsString(fn) ? config::ctl_fn_from_id(fn->valuestring) : -1;
            if (f < 0) return *why = "slots[].fn: unknown function", false;
            const auto what   = static_cast<config::CtlFn>(f);
            const auto number = [&](const char* key, int lo, int hi, int& out) {
                const cJSON* j = cJSON_GetObjectItemCaseSensitive(js, key);
                if (!j) return true;
                if (!cJSON_IsNumber(j) || !(j->valuedouble >= lo && j->valuedouble <= hi))
                    return false;
                out = static_cast<int>(j->valuedouble);
                return true;
            };
            int group = -1, index = 0, layer = 0;
            const size_t indexes = what == config::CtlFn::Trigger ? config::kMaxTriggers
                                                                  : config::kSceneColorsMax;
            if (!number("group", -1, config::kMaxGroups - 1, group))
                return *why = "slots[].group: 0..15 (-1 = everything)", false;
            if (!number("index", 0, static_cast<int>(indexes) - 1, index))
                return *why = "slots[].index: 0..3, of a trigger 0..31", false;
            if (!number("layer", 0, config::kLayers - 1, layer))
                return *why = "slots[].layer: 0..3", false;
            uint8_t flags = 0;
            if (what == config::CtlFn::Master &&
                cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(js, "fine")))
                flags = config::kCtlFlagFine;
            if (config::ctl_fn_layered(what)) flags |= static_cast<uint8_t>(layer << 4);
            const config::ControlSlot sl = config::control_slot(what, config::row_of_group(group),
                                                                static_cast<uint8_t>(index), flags);
            parsed[n++]                  = sl;
        }
        std::memcpy(c.slots, parsed, sizeof(c.slots));
        c.count = static_cast<uint8_t>(n);
    }
    config::ControlConfig check = c;
    config::sanitize_control(check);
    if (check.count < c.count) return *why = "the mode would end past DMX channel 512", false;
    return true;
}

// ── OFL fixture profile of the control mode ─────────────────────────────────
// Open Fixture Library format (importable in QLC+, and convertible to most
// desk formats on open-fixture-library.org): one mode, the slots in order.

static void ofl_range(cJSON* caps, int lo, int hi, cJSON* cap) {
    cJSON* r = cJSON_CreateArray();
    cJSON_AddItemToArray(r, cJSON_CreateNumber(lo));
    cJSON_AddItemToArray(r, cJSON_CreateNumber(hi));
    cJSON_AddItemToObject(cap, "dmxRange", r);
    cJSON_AddItemToArray(caps, cap);
}

static cJSON* ofl_cap(const char* type) {
    cJSON* c = cJSON_CreateObject();
    cJSON_AddStringToObject(c, "type", type);
    return c;
}

// "Master", "Master (Top)" of a group, "Effect (Top, layer 2)".
static void ofl_channel_name(char* out, size_t cap, const char* base,
                             const config::ControlSlot& sl) {
    const int group   = config::group_of_row(sl.row);
    const auto& bank  = config::get_groups();
    const int layer   = config::control_slot_layer(sl);
    const char* where = group >= 0 && group < bank.count ? bank.groups[group].name : "";
    char on[16]       = "";
    if (layer && sl.fn != static_cast<uint8_t>(config::CtlFn::Layer))
        snprintf(on, sizeof(on), "%slayer %d", *where ? ", " : "", layer + 1);
    if (*where || *on)
        snprintf(out, cap, "%s (%s%s)", base, where, on);
    else
        snprintf(out, cap, "%s", base);
}

// "0 = the effect's own, 1-255 = override" as an OFL capability pair.
static void ofl_override(cJSON* caps, cJSON* cap) {
    ofl_range(caps, 0, 0, ofl_cap("NoFunction"));
    ofl_range(caps, 1, 255, cap);
}

static cJSON* ofl_generic(const char* comment) {
    cJSON* c = ofl_cap("Generic");
    cJSON_AddStringToObject(c, "comment", comment);
    return c;
}

// Bands of `wide` over a list of `n`, from the second one up: `item(i)` is entry
// i's capability, the values past the list do nothing.
template <typename F> static void ofl_bands(cJSON* caps, size_t n, F item, size_t wide = 8) {
    const auto at = [wide](size_t band) { return static_cast<int>(wide * band); };
    for (size_t i = 0; i < n; ++i)
        ofl_range(caps, at(i + 1), at(i + 2) - 1, item(i));
    if (at(n + 1) <= 255) ofl_range(caps, at(n + 1), 255, ofl_cap("NoFunction"));
}

static cJSON* ofl_effect(const char* name) {
    cJSON* c = ofl_cap("Effect");
    cJSON_AddStringToObject(c, "effectName", name);
    return c;
}

// The effect bank: `none` names band 0.
static void ofl_bank(cJSON* caps, const char* none, const char* colour = nullptr) {
    if (colour) {
        ofl_range(caps, 0, 0, ofl_generic(none));
        ofl_range(caps, 1, 7, ofl_generic(colour));
    } else {
        ofl_range(caps, 0, 7, ofl_generic(none));
    }
    ofl_bands(caps, config::num_effects(),
              [](size_t i) { return ofl_effect(config::get_effect(i).name); });
}

// The palette pool, with the colours a desk shows on its picker.
static void ofl_palettes(cJSON* caps) {
    ofl_range(caps, 0, 3, ofl_generic("The scene's own colours"));
    ofl_bands(
        caps, config::num_palettes(),
        [](size_t i) {
            const auto& p = config::get_palette(i);
            cJSON* c      = ofl_cap("ColorPreset");
            cJSON_AddStringToObject(c, "comment", p.name);
            add_colors_json(c, p.colors, config::palette_num_colors(p));
            return c;
        },
        4);
}

// The Speed channel: a tempo over the look as a whole (the generator's motion
// and the dimmer phaser's rate), 128 = as stored, log scale to ÷10 / ×10.
static void ofl_tempo(cJSON* caps) {
    ofl_range(caps, 0, 0, ofl_cap("NoFunction"));
    cJSON* slow = ofl_cap("EffectSpeed");
    cJSON_AddStringToObject(slow, "speedStart", "1/10 of the stored tempo");
    cJSON_AddStringToObject(slow, "speedEnd", "the stored tempo");
    ofl_range(caps, 1, 127, slow);
    ofl_range(caps, 128, 128, ofl_generic("The stored tempo"));
    cJSON* fast = ofl_cap("EffectSpeed");
    cJSON_AddStringToObject(fast, "speedStart", "the stored tempo");
    cJSON_AddStringToObject(fast, "speedEnd", "10x the stored tempo");
    ofl_range(caps, 129, 255, fast);
}

// Bands of 8 over the phaser waves: band 0 = the effect's own, band 1 = none.
static void ofl_phaser_wave(cJSON* caps) {
    static const char* const kNames[] = { "No phaser",      "Phaser sine",      "Phaser cosine",
                                          "Phaser ramp up", "Phaser ramp down", "Phaser triangle",
                                          "Phaser PWM",     "Phaser bump" };
    static_assert(sizeof(kNames) / sizeof(kNames[0]) == config::kPhaserWaveCount,
                  "one name per waveform");
    ofl_range(caps, 0, 7, ofl_generic("The effect's own phaser"));
    ofl_bands(caps, config::kPhaserWaveCount, [](size_t w) { return ofl_effect(kNames[w]); });
}

// "0 = the effect's own, 1 = off, 2-255 = N" (Block / Groups / Wings).
static void ofl_count(cJSON* caps, const char* what) {
    char note[48];
    ofl_range(caps, 0, 0, ofl_generic("The effect's own"));
    ofl_range(caps, 1, 1, ofl_generic("Off"));
    snprintf(note, sizeof(note), "%s: the value itself, 2 to 255", what);
    ofl_range(caps, 2, 255, ofl_generic(note));
}

static cJSON* ofl_channel(const config::ControlSlot& sl) {
    cJSON* ch     = cJSON_CreateObject();
    cJSON* caps   = cJSON_CreateArray();
    const auto fn = static_cast<config::CtlFn>(sl.fn);
    switch (fn) {
    case config::CtlFn::Master:
        cJSON_AddItemToObject(ch, "capability", ofl_cap("Intensity"));
        break;
    case config::CtlFn::Layer:
        cJSON_AddItemToObject(ch, "capability", ofl_generic("How much of the layer shows"));
        break;
    case config::CtlFn::Trigger: {
        ofl_range(caps, 0, 127, ofl_cap("NoFunction"));
        config::Trigger t;
        ofl_range(caps, 128, 255,
                  config::copy_trigger(sl.index, t) ? ofl_effect(t.name) : ofl_cap("NoFunction"));
        break;
    }
    case config::CtlFn::Blackout: {
        ofl_range(caps, 0, 127, ofl_cap("NoFunction"));
        cJSON* c = ofl_cap("ShutterStrobe");
        cJSON_AddStringToObject(c, "shutterEffect", "Closed");
        ofl_range(caps, 128, 255, c);
        break;
    }
    case config::CtlFn::Strobe: {  // 0-9: none, the LED fixtures' dead band
        cJSON* c = ofl_cap("ShutterStrobe");
        cJSON_AddStringToObject(c, "shutterEffect", "Open");
        ofl_range(caps, 0, config::kStrobeDeadBand - 1, c);
        c = ofl_cap("ShutterStrobe");
        cJSON_AddStringToObject(c, "shutterEffect", "Strobe");
        cJSON_AddStringToObject(c, "speedStart", "1Hz");
        cJSON_AddStringToObject(c, "speedEnd", "25Hz");
        ofl_range(caps, config::kStrobeDeadBand, 255, c);
        break;
    }
    case config::CtlFn::Scene: {
        ofl_range(caps, 0, 7, ofl_cap("NoFunction"));
        ofl_bands(caps, config::num_scenes(),
                  [](size_t i) { return ofl_effect(config::get_scene(i).name); });
        break;
    }
    case config::CtlFn::Speed: ofl_tempo(caps); break;
    case config::CtlFn::Param: {
        ofl_range(caps, 0, 0, ofl_cap("NoFunction"));
        cJSON* c = ofl_cap("EffectParameter");
        cJSON_AddStringToObject(c, "parameterStart", "low");
        cJSON_AddStringToObject(c, "parameterEnd", "high");
        ofl_range(caps, 1, 255, c);
        break;
    }
    case config::CtlFn::Red:
    case config::CtlFn::Green:
    case config::CtlFn::Blue: {
        cJSON* c = ofl_cap("ColorIntensity");
        cJSON_AddStringToObject(c, "color",
                                fn == config::CtlFn::Red     ? "Red"
                                : fn == config::CtlFn::Green ? "Green"
                                                             : "Blue");
        cJSON_AddItemToObject(ch, "capability", c);
        break;
    }
    case config::CtlFn::Effect: {
        ofl_range(caps, 0, 0, ofl_cap("NoFunction"));
        int lo = 1;
        for (int v = 1; v <= 255; ++v) {
            const int e = dmx::effect_for_dmx_value(static_cast<uint8_t>(v));
            if (v == 255 || dmx::effect_for_dmx_value(static_cast<uint8_t>(v + 1)) != e) {
                ofl_range(caps, lo, v, ofl_effect(config::scene_fx_label(static_cast<uint8_t>(e))));
                lo = v + 1;
            }
        }
        break;
    }
    case config::CtlFn::Bank: ofl_bank(caps, "The scene's own effect"); break;
    case config::CtlFn::Palette: ofl_palettes(caps); break;
    case config::CtlFn::PhWave: ofl_phaser_wave(caps); break;
    case config::CtlFn::PhRate: {
        cJSON* c = ofl_cap("EffectSpeed");
        cJSON_AddStringToObject(c, "speedStart", "0.05Hz");
        cJSON_AddStringToObject(c, "speedEnd", "12.75Hz");
        ofl_override(caps, c);
        break;
    }
    case config::CtlFn::PhSpread:
        ofl_override(caps, ofl_generic("Phase spread along the run, value / 16 cycles"));
        break;
    case config::CtlFn::PhWidth:
        ofl_override(caps, ofl_generic("Share of the cycle the wave takes, value / 255"));
        break;
    case config::CtlFn::PhAttack:
        ofl_override(caps, ofl_generic("PWM fade-in, share of the lit part (1 = none)"));
        break;
    case config::CtlFn::PhDecay:
        ofl_override(caps, ofl_generic("PWM fade-out, share of the lit part (1 = none)"));
        break;
    case config::CtlFn::Block: ofl_count(caps, "Pixels sharing a value"); break;
    case config::CtlFn::Groups: ofl_count(caps, "Pattern repeats every"); break;
    case config::CtlFn::Wings: ofl_count(caps, "Mirrored parts"); break;
    case config::CtlFn::Fade: {
        cJSON* c = ofl_cap("Generic");
        cJSON_AddStringToObject(c, "comment", "Scene fade time, value x 0.1 s");
        cJSON_AddItemToObject(ch, "capability", c);
        break;
    }
    case config::CtlFn::Direction: {
        ofl_range(caps, 0, 0, ofl_cap("NoFunction"));
        cJSON* c = ofl_cap("EffectParameter");
        cJSON_AddStringToObject(c, "comment", "Forward");
        ofl_range(caps, 1, 127, c);
        c = ofl_cap("EffectParameter");
        cJSON_AddStringToObject(c, "comment", "From the far end (mirror: centre out)");
        ofl_range(caps, 128, 255, c);
        break;
    }
    case config::CtlFn::FixMode: {
        ofl_range(caps, 0, 0, ofl_cap("NoFunction"));
        const char* const kModes[] = { "Each fixture", "Fixtures in a row", "Mirrored",
                                       "From fixture to fixture" };
        static_assert(sizeof(kModes) / sizeof(kModes[0]) == config::kFixtureModeCount,
                      "one name per mode");
        for (int b = 0; b < config::kFixtureModeCount; ++b) {
            cJSON* c = ofl_cap("EffectParameter");
            cJSON_AddStringToObject(c, "comment", kModes[b]);
            ofl_range(caps, b ? b * 64 : 1, b * 64 + 63, c);
        }
        break;
    }
    case config::CtlFn::Across: {
        ofl_range(caps, 0, 0, ofl_cap("NoFunction"));
        const char* const kShapes[7] = { "Along the fixtures",
                                         "Across the stage: sweep",
                                         "Across the stage: circles",
                                         "Across the stage: radar",
                                         "Phaser across the stage: sweep",
                                         "Phaser across the stage: circles",
                                         "Phaser across the stage: radar" };
        for (int b = 0; b < 7; ++b) {
            cJSON* c = ofl_cap("EffectParameter");
            cJSON_AddStringToObject(c, "comment", kShapes[b]);
            ofl_range(caps, b ? b * 32 : 1, b == 6 ? 255 : b * 32 + 31, c);
        }
        break;
    }
    case config::CtlFn::Turn:
        ofl_override(caps, ofl_generic("Way across the stage: 1 right, 65 down, 129 left, 193 up"));
        break;
    case config::CtlFn::CentreX:
        ofl_override(caps, ofl_generic("Point on the stage, left (1) to right (255)"));
        break;
    case config::CtlFn::CentreY:
        ofl_override(caps, ofl_generic("Point on the stage, top (1) to bottom (255)"));
        break;
    case config::CtlFn::Fseq: {
        cJSON* c = ofl_cap("Generic");
        cJSON_AddStringToObject(c, "comment", "Stop the show file");
        ofl_range(caps, 0, 7, c);
        c = ofl_cap("Generic");
        cJSON_AddStringToObject(c, "comment", "Play show file n (8 values per file)");
        ofl_range(caps, 8, 255, c);
        break;
    }
    default: break;
    }
    if (cJSON_GetArraySize(caps) > 0)
        cJSON_AddItemToObject(ch, "capabilities", caps);
    else
        cJSON_Delete(caps);
    return ch;
}

static const char* ofl_base_name(const config::ControlSlot& sl, char* buf, size_t cap) {
    switch (static_cast<config::CtlFn>(sl.fn)) {
    case config::CtlFn::Master: return "Master";
    case config::CtlFn::Blackout: return "Blackout";
    case config::CtlFn::Strobe: return "Strobe";
    case config::CtlFn::Scene: return "Scene";
    case config::CtlFn::Speed: return "Speed";
    case config::CtlFn::Param: return "Adjust";
    case config::CtlFn::Red:
    case config::CtlFn::Green:
    case config::CtlFn::Blue:
        snprintf(buf, cap, "Colour %u %s", sl.index + 1u,
                 sl.fn == static_cast<uint8_t>(config::CtlFn::Red)     ? "red"
                 : sl.fn == static_cast<uint8_t>(config::CtlFn::Green) ? "green"
                                                                       : "blue");
        return buf;
    case config::CtlFn::Effect: return "Generator";
    case config::CtlFn::Fade: return "Fade time";
    case config::CtlFn::Fseq: return "Show file";
    case config::CtlFn::Direction: return "Direction";
    case config::CtlFn::FixMode: return "Fixture mode";
    case config::CtlFn::Bank: return "Effect";
    case config::CtlFn::Palette: return "Palette";
    case config::CtlFn::PhWave: return "Phaser wave";
    case config::CtlFn::PhRate: return "Phaser rate";
    case config::CtlFn::PhSpread: return "Phaser spread";
    case config::CtlFn::PhWidth: return "Phaser width";
    case config::CtlFn::PhAttack: return "Phaser attack";
    case config::CtlFn::PhDecay: return "Phaser decay";
    case config::CtlFn::Block: return "Block";
    case config::CtlFn::Groups: return "Groups";
    case config::CtlFn::Wings: return "Wings";
    case config::CtlFn::Across: return "Across the stage";
    case config::CtlFn::Turn: return "Way across";
    case config::CtlFn::CentreX: return "Centre X";
    case config::CtlFn::CentreY: return "Centre Y";
    case config::CtlFn::Layer:
        snprintf(buf, cap, "Layer %u", config::control_slot_layer(sl) + 1u);
        return buf;
    case config::CtlFn::Trigger: {
        config::Trigger t;
        if (config::copy_trigger(sl.index, t) && t.name[0])
            snprintf(buf, cap, "%s", t.name);
        else
            snprintf(buf, cap, "Trigger %u", sl.index + 1u);
        return buf;
    }
    default: return nullptr;
    }
}

// "Sep 30 2026" (app description) → "2026-09-30".
static void iso_date(char* out, size_t cap, const char* d) {
    static const char* const kMon = "JanFebMarAprMayJunJulAugSepOctNovDec";
    int mon                       = 1;
    for (int i = 0; i < 12; ++i)
        if (strncmp(d, kMon + 3 * i, 3) == 0) mon = i + 1;
    snprintf(out, cap, "%.4s-%02d-%02d", d + 7, mon, atoi(d + 4));
}

// An OFL fixture document without its channels yet.
static cJSON* ofl_fixture_root(const char* name, const char* category) {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "$schema",
                            "https://raw.githubusercontent.com/OpenLightingProject/"
                            "open-fixture-library/master/schemas/fixture.json");
    cJSON_AddStringToObject(root, "name", name);
    cJSON* cats = cJSON_CreateArray();
    cJSON_AddItemToArray(cats, cJSON_CreateString(category));
    cJSON_AddItemToObject(root, "categories", cats);
    cJSON* meta    = cJSON_CreateObject();
    cJSON* authors = cJSON_CreateArray();
    cJSON_AddItemToArray(authors, cJSON_CreateString("pixfrog"));
    cJSON_AddItemToObject(meta, "authors", authors);
    char date[12];
    iso_date(date, sizeof(date), esp_app_get_description()->date);
    cJSON_AddStringToObject(meta, "createDate", date);
    cJSON_AddStringToObject(meta, "lastModifyDate", date);
    cJSON_AddItemToObject(root, "meta", meta);
    return root;
}

// Adds channel `ch` under a name unique in `avail` ("Red", then "Red 2"…) and
// lists it in the mode; `fine` adds its 16-bit fine alias right after.
static void ofl_add_channel(cJSON* avail, cJSON* mode_chs, const char* base, cJSON* ch, bool fine) {
    char unique[80];
    snprintf(unique, sizeof(unique), "%s", base);
    for (int k = 2; cJSON_GetObjectItemCaseSensitive(avail, unique); ++k)
        snprintf(unique, sizeof(unique), "%.64s %d", base, k);
    cJSON_AddItemToArray(mode_chs, cJSON_CreateString(unique));
    if (fine) {
        char alias[88];
        snprintf(alias, sizeof(alias), "%s fine", unique);
        cJSON* aliases = cJSON_CreateArray();
        cJSON_AddItemToArray(aliases, cJSON_CreateString(alias));
        cJSON_AddItemToObject(ch, "fineChannelAliases", aliases);
        cJSON_AddItemToArray(mode_chs, cJSON_CreateString(alias));
    }
    cJSON_AddItemToObject(avail, unique, ch);
}

// Closes the document with its one mode, named after the footprint.
static cJSON* ofl_fixture_finish(cJSON* root, cJSON* avail, cJSON* mode_chs, size_t footprint) {
    cJSON_AddItemToObject(root, "availableChannels", avail);
    cJSON* modes = cJSON_CreateArray();
    cJSON* mode  = cJSON_CreateObject();
    char mname[24];
    snprintf(mname, sizeof(mname), "%u-channel", static_cast<unsigned>(footprint));
    cJSON_AddStringToObject(mode, "name", mname);
    cJSON_AddItemToObject(mode, "channels", mode_chs);
    cJSON_AddItemToArray(modes, mode);
    cJSON_AddItemToObject(root, "modes", modes);
    return root;
}

static cJSON* build_fixture_json() {
    const auto& c = config::get_control();
    char name[48];
    snprintf(name, sizeof(name), "pixfrog %s control", config::get_global().short_name);
    cJSON* root     = ofl_fixture_root(name, "Other");
    cJSON* avail    = cJSON_CreateObject();
    cJSON* mode_chs = cJSON_CreateArray();
    for (size_t i = 0; i < c.count; ++i) {
        const auto& sl = c.slots[i];
        char buf[32], base[64];
        const char* b = ofl_base_name(sl, buf, sizeof(buf));
        if (!b) {  // spare channel
            cJSON_AddItemToArray(mode_chs, cJSON_CreateNull());
            continue;
        }
        ofl_channel_name(base, sizeof(base), b, sl);
        ofl_add_channel(avail, mode_chs, base, ofl_channel(sl),
                        config::control_slot_width(sl) == 2);
    }
    return ofl_fixture_finish(root, avail, mode_chs, config::control_footprint(c));
}

esp_err_t handle_control_fixture(httpd_req_t* req) {
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"pixfrog-control.json\"");
    return send_json(req, build_fixture_json());
}

// ── POST /api/control ───────────────────────────────────────────────────────

esp_err_t handle_post_control(httpd_req_t* req) {
    if (!require_auth(req)) return ESP_OK;
    char buf[2048];
    if (!read_body(req, buf, sizeof(buf) - 1)) return send_err(req, 400, "body too large or empty");
    cJSON* j = cJSON_Parse(buf);
    if (!j) return send_err(req, 400, "invalid JSON");
    config::ControlConfig c = config::get_control();
    const char* why         = nullptr;
    const bool ok           = apply_control_json(j, c, &why);
    cJSON_Delete(j);
    if (!ok) return send_err(req, 400, why);
    config::set_control(c);
    dmx::mark_global_dirty();  // maps (or drops) the control universe
    return send_json(req, build_control_json());
}

// ── Fixture DMX profiles ─────────────────────────────────────────────────────
// POST /api/profiles              {"profiles":[{name, slots:[{fn, index?, fine?}]} | {preset}]}
//                                 replaces the bank, whole or not at all
// GET  /api/profile/{n}/fixture   the profile as an Open Fixture Library fixture

cJSON* build_profiles_json() {
    const auto& bank = config::get_profiles();
    cJSON* jps       = cJSON_CreateArray();
    for (size_t i = 0; i < bank.count; ++i) {
        const auto& p = bank.profiles[i];
        cJSON* jp     = cJSON_CreateObject();
        cJSON_AddStringToObject(jp, "name", p.name);
        cJSON_AddNumberToObject(jp, "footprint", static_cast<double>(config::profile_footprint(p)));
        cJSON* jslots = cJSON_AddArrayToObject(jp, "slots");
        for (size_t k = 0; k < p.count; ++k) {
            const auto& sl = p.slots[k];
            cJSON* js      = cJSON_CreateObject();
            cJSON_AddStringToObject(js, "fn", config::fix_fn_id(sl.fn));
            cJSON_AddNumberToObject(js, "index", sl.arg & config::kProfileArgColor);
            cJSON_AddBoolToObject(js, "fine", (sl.arg & config::kProfileArgFine) != 0);
            cJSON_AddItemToArray(jslots, js);
        }
        cJSON_AddItemToArray(jps, jp);
    }
    return jps;
}

bool set_profiles_json(const cJSON* j, const char** why, bool legacy_shutter) {
    static config::ProfileBank b;  // 548 B: off the httpd stack
    auto fail = [&](const char* msg) {
        *why = msg;
        return false;
    };
    const int n = cJSON_IsArray(j) ? cJSON_GetArraySize(j) : 0;
    if (n < 1 || n > static_cast<int>(config::kMaxProfiles))
        return fail("profiles: a list of 1 to 8");
    b = config::ProfileBank{};
    for (const cJSON* jp = j->child; jp; jp = jp->next) {
        config::Profile& p = b.profiles[b.count++];
        const cJSON* jpre  = cJSON_GetObjectItemCaseSensitive(jp, "preset");
        if (jpre) {
            int preset = -1;
            for (uint8_t k = 0;
                 cJSON_IsString(jpre) && k < static_cast<uint8_t>(config::ProfilePreset::Count);
                 ++k)
                if (std::strcmp(jpre->valuestring, config::profile_preset_id(
                                                       static_cast<config::ProfilePreset>(k))) == 0)
                    preset = k;
            if (preset < 0) return fail("preset: rgb, dim_rgb, rgb_fx or full");
            config::profile_apply_preset(p, static_cast<config::ProfilePreset>(preset));
        }
        const cJSON* jn = cJSON_GetObjectItemCaseSensitive(jp, "name");
        if (cJSON_IsString(jn)) {
            std::memset(p.name, 0, sizeof(p.name));
            std::strncpy(p.name, jn->valuestring, sizeof(p.name) - 1);
        }
        const cJSON* jslots = cJSON_GetObjectItemCaseSensitive(jp, "slots");
        if (!jslots) {
            if (!jpre) return fail("a profile needs slots or a preset");
            continue;
        }
        const int ns = cJSON_IsArray(jslots) ? cJSON_GetArraySize(jslots) : 0;
        if (ns < 1 || ns > static_cast<int>(config::kMaxProfileSlots))
            return fail("slots: 1 to 24 channel functions");
        p.count = 0;
        std::memset(p.slots, 0, sizeof(p.slots));
        for (const cJSON* js = jslots->child; js; js = js->next) {
            const cJSON* jf = cJSON_GetObjectItemCaseSensitive(js, "fn");
            int fn          = cJSON_IsString(jf) ? config::fix_fn_from_id(jf->valuestring) : -1;
            if (fn < 0) return fail("slot fn: an unknown function");
            if (legacy_shutter && fn == static_cast<int>(config::FixFn::Shutter))
                fn = static_cast<int>(config::FixFn::Strobe);
            uint8_t arg     = 0;
            const cJSON* ix = cJSON_GetObjectItemCaseSensitive(js, "index");
            if (ix) {
                if (!cJSON_IsNumber(ix) ||
                    !(ix->valuedouble >= 0 && ix->valuedouble <= config::kSceneColorsMax - 1))
                    return fail("slot index: colour 0..3");
                arg = static_cast<uint8_t>(ix->valuedouble);
            }
            if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(js, "fine")))
                arg |= config::kProfileArgFine;
            p.slots[p.count++] = config::ProfileSlot{ static_cast<uint8_t>(fn), arg };
        }
    }
    config::sanitize_profiles(b);  // flags only on the functions they belong to
    for (size_t i = 0; i < b.count; ++i)
        if (config::profile_footprint(b.profiles[i]) > 512)
            return fail("a profile cannot pass 512 channels");
    config::set_profiles(b);
    dmx::mark_global_dirty();  // footprints moved: the universe map follows
    return true;
}

esp_err_t handle_post_profiles(httpd_req_t* req) {
    return post_list(
        req, "profiles",
        [](const cJSON* j, const char** why) { return set_profiles_json(j, why, false); },
        build_profiles_json);
}

static const char* ofl_profile_base(const config::ProfileSlot& sl, char* buf, size_t cap) {
    const unsigned colour = (sl.arg & config::kProfileArgColor) + 1u;
    switch (static_cast<config::FixFn>(sl.fn)) {
    case config::FixFn::Dimmer: return "Dimmer";
    case config::FixFn::Red: snprintf(buf, cap, colour > 1 ? "Red %u" : "Red", colour); return buf;
    case config::FixFn::Green:
        snprintf(buf, cap, colour > 1 ? "Green %u" : "Green", colour);
        return buf;
    case config::FixFn::Blue:
        snprintf(buf, cap, colour > 1 ? "Blue %u" : "Blue", colour);
        return buf;
    case config::FixFn::White: return "White";
    case config::FixFn::Shutter: return "Shutter";
    case config::FixFn::Strobe: return "Strobe";
    case config::FixFn::Bank: return "Effect";
    case config::FixFn::Speed: return "Speed";
    case config::FixFn::Param: return "Adjust";
    case config::FixFn::PhWave: return "Phaser wave";
    case config::FixFn::PhRate: return "Phaser rate";
    case config::FixFn::PhSpread: return "Phaser spread";
    case config::FixFn::PhWidth: return "Phaser width";
    case config::FixFn::PhAttack: return "Phaser attack";
    case config::FixFn::PhDecay: return "Phaser decay";
    case config::FixFn::Block: return "Block";
    case config::FixFn::Groups: return "Groups";
    case config::FixFn::Wings: return "Wings";
    case config::FixFn::FxFade: return "Effect fade";
    default: return nullptr;
    }
}

// A profile slot as the control slot that maps a DMX value the same way.
static bool control_twin(const config::ProfileSlot& sl, config::ControlSlot& out) {
    config::CtlFn fn;
    switch (static_cast<config::FixFn>(sl.fn)) {
    case config::FixFn::Dimmer: fn = config::CtlFn::Master; break;
    case config::FixFn::Red: fn = config::CtlFn::Red; break;
    case config::FixFn::Green: fn = config::CtlFn::Green; break;
    case config::FixFn::Blue: fn = config::CtlFn::Blue; break;
    case config::FixFn::Strobe: fn = config::CtlFn::Strobe; break;
    case config::FixFn::Speed: fn = config::CtlFn::Speed; break;
    case config::FixFn::Param: fn = config::CtlFn::Param; break;
    case config::FixFn::PhWave: fn = config::CtlFn::PhWave; break;
    case config::FixFn::PhRate: fn = config::CtlFn::PhRate; break;
    case config::FixFn::PhSpread: fn = config::CtlFn::PhSpread; break;
    case config::FixFn::PhWidth: fn = config::CtlFn::PhWidth; break;
    case config::FixFn::PhAttack: fn = config::CtlFn::PhAttack; break;
    case config::FixFn::PhDecay: fn = config::CtlFn::PhDecay; break;
    case config::FixFn::Block: fn = config::CtlFn::Block; break;
    case config::FixFn::Groups: fn = config::CtlFn::Groups; break;
    case config::FixFn::Wings: fn = config::CtlFn::Wings; break;
    default: return false;
    }
    out = config::control_slot(fn);
    return true;
}

static cJSON* ofl_profile_channel(const config::ProfileSlot& sl) {
    config::ControlSlot twin;
    if (control_twin(sl, twin)) return ofl_channel(twin);
    cJSON* ch   = cJSON_CreateObject();
    cJSON* caps = cJSON_CreateArray();
    if (sl.fn == static_cast<uint8_t>(config::FixFn::Shutter)) {
        // The pro ladder (dmx::logic::shutter_from_dmx), open by default so a
        // desk's "home" lets the light out.
        struct Band {
            int lo, hi;
            const char* effect;
            const char* from;
            const char* to;
            bool random;
        };
        static const Band kBands[] = {
            { 0, 31, "Closed", nullptr, nullptr, false },
            { 32, 63, "Open", nullptr, nullptr, false },
            { 64, 95, "Strobe", "1Hz", "25Hz", false },
            { 96, 127, "Open", nullptr, nullptr, false },
            { 128, 159, "Pulse", "0.5Hz", "10Hz", false },
            { 160, 191, "Open", nullptr, nullptr, false },
            { 192, 223, "Strobe", "1Hz", "20Hz", true },
            { 224, 255, "Open", nullptr, nullptr, false },
        };
        for (const Band& b : kBands) {
            cJSON* c = ofl_cap("ShutterStrobe");
            cJSON_AddStringToObject(c, "shutterEffect", b.effect);
            if (b.from) {
                cJSON_AddStringToObject(c, "speedStart", b.from);
                cJSON_AddStringToObject(c, "speedEnd", b.to);
            }
            if (b.random) cJSON_AddBoolToObject(c, "randomTiming", true);
            ofl_range(caps, b.lo, b.hi, c);
        }
        cJSON_AddNumberToObject(ch, "defaultValue", 32);
        cJSON_AddItemToObject(ch, "capabilities", caps);
    } else if (sl.fn == static_cast<uint8_t>(config::FixFn::White)) {
        cJSON* c = ofl_cap("ColorIntensity");
        cJSON_AddStringToObject(c, "color", "White");
        cJSON_AddItemToObject(ch, "capability", c);
        cJSON_Delete(caps);
    } else if (sl.fn == static_cast<uint8_t>(config::FixFn::FxFade)) {
        ofl_range(caps, 0, 0, ofl_cap("NoFunction"));
        cJSON* c = ofl_cap("Generic");
        cJSON_AddStringToObject(c, "comment", "Effect change crossfade, value x 0.1 s");
        ofl_range(caps, 1, 255, c);
        cJSON_AddItemToObject(ch, "capabilities", caps);
    } else {  // Bank: 0 = the fixture's own light (its pixels under pixel
              // mapping), 1-7 = colour 1 steady either way, then the bank
        ofl_bank(caps, "No effect: colour 1, steady (its pixels, under pixel mapping)",
                 "Colour 1, steady");
        cJSON_AddItemToObject(ch, "capabilities", caps);
    }
    return ch;
}

static cJSON* build_profile_fixture_json(const config::Profile& p) {
    char name[48];
    snprintf(name, sizeof(name), "pixfrog %s", p.name[0] ? p.name : "fixture");
    cJSON* root     = ofl_fixture_root(name, "Pixel Bar");
    cJSON* avail    = cJSON_CreateObject();
    cJSON* mode_chs = cJSON_CreateArray();
    for (size_t i = 0; i < p.count; ++i) {
        char buf[16];
        const char* base = ofl_profile_base(p.slots[i], buf, sizeof(buf));
        if (!base) {  // spare channel
            cJSON_AddItemToArray(mode_chs, cJSON_CreateNull());
            continue;
        }
        ofl_add_channel(avail, mode_chs, base, ofl_profile_channel(p.slots[i]),
                        config::profile_slot_width(p.slots[i]) == 2);
    }
    return ofl_fixture_finish(root, avail, mode_chs, config::profile_footprint(p));
}

esp_err_t handle_profile_fixture(httpd_req_t* req) {
    const char* tail = req->uri + strlen("/api/profile/");
    const int idx    = atoi(tail);
    const auto& bank = config::get_profiles();
    if (idx < 0 || idx >= bank.count || !strstr(tail, "/fixture"))
        return send_err(req, 404, "no such profile");
    static char disposition[64];  // httpd keeps the pointer until the send
    snprintf(disposition, sizeof(disposition), "attachment; filename=\"pixfrog-profile-%d.json\"",
             idx + 1);
    httpd_resp_set_hdr(req, "Content-Disposition", disposition);
    return send_json(req, build_profile_fixture_json(bank.profiles[idx]));
}

// {"from":a,"to":b}, both below `count`. False (400 sent) on a bad body.
static bool read_move(httpd_req_t* req, size_t count, size_t& from, size_t& to) {
    char buf[64];
    if (!read_body(req, buf, sizeof(buf) - 1)) {
        send_err(req, 400, "body too large or empty");
        return false;
    }
    cJSON* j = cJSON_Parse(buf);
    if (!j) {
        send_err(req, 400, "invalid JSON");
        return false;
    }
    const cJSON* jf = cJSON_GetObjectItemCaseSensitive(j, "from");
    const cJSON* jt = cJSON_GetObjectItemCaseSensitive(j, "to");
    const int n     = static_cast<int>(count);
    const bool ok   = cJSON_IsNumber(jf) && cJSON_IsNumber(jt) && jf->valueint >= 0 &&
                    jf->valueint < n && jt->valueint >= 0 && jt->valueint < n;
    from = ok ? static_cast<size_t>(jf->valueint) : 0;
    to   = ok ? static_cast<size_t>(jt->valueint) : 0;
    cJSON_Delete(j);
    if (!ok) send_err(req, 400, "from/to: existing indices");
    return ok;
}

static esp_err_t send_index(httpd_req_t* req, int idx) {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddNumberToObject(root, "index", idx);
    return send_json(req, root);
}

// An effect, palette or scene body (a name and 4 colours + the phaser, or a
// name and up to 12 parts of ~170 B), in the shared buffer; nullptr once the error
// is answered.
static cJSON* read_scene_body(httpd_req_t* req) {
    if (!read_body(req, g_io_buf, sizeof(g_io_buf) - 1)) {
        send_err(req, 400, "body too large or empty");
        return nullptr;
    }
    cJSON* j = cJSON_Parse(g_io_buf);
    if (!j) send_err(req, 400, "invalid JSON");
    return j;
}

// ── Effect bank ──────────────────────────────────────────────────────────────
// POST /api/effect/{n}          partial update (apply_effect_json)
// POST /api/effect/{n}/delete   remove it (409 while a scene plays it); later
//                               effects shift down by one, the scenes follow
// POST /api/effects/add         append (optional effect JSON body) → {"index":n}
// POST /api/effects/move        {"from":a,"to":b}

// What the effects and the palettes — the banks scenes draw from — have in
// common: the same calls, on their own list.
template <typename T> struct BankApi {
    size_t (*count)();
    const T& (*get)(size_t);
    bool (*set)(size_t, const T&);
    int (*add)(const T&);
    bool (*erase)(size_t);
    bool (*move)(size_t, size_t);
    void (*edited)(config::SceneEdit, size_t, size_t);  // what plays follows
    const char* (*apply)(const cJSON*, T&);             // nullptr, or why it is refused
    const char *missing, *in_use, *full;
};
// An effect and a palette take what is valid and leave the rest.
template <typename T, void (*take)(const cJSON*, T&)>
static const char* lenient(const cJSON* j, T& item) {
    take(j, item);
    return nullptr;
}
static constexpr BankApi<config::Effect> kEffectApi{
    config::num_effects,     config::get_effect,
    config::set_effect,      config::add_effect,
    config::delete_effect,   config::move_effect,
    dmx::effect_list_edited, lenient<config::Effect, apply_effect_json>,
    "no such effect",        "effect in use by a scene or a trigger",
    "effect bank full"
};
static constexpr BankApi<config::Palette> kPaletteApi{
    config::num_palettes,     config::get_palette,
    config::set_palette,      config::add_palette,
    config::delete_palette,   config::move_palette,
    dmx::palette_list_edited, lenient<config::Palette, apply_palette_json>,
    "no such palette",        "palette in use by a scene or a trigger",
    "palette bank full"
};
static constexpr BankApi<config::Trigger> kTriggerApi{
    config::num_triggers,   config::get_trigger,  config::set_trigger,      config::add_trigger,
    config::delete_trigger, config::move_trigger, dmx::trigger_list_edited, apply_trigger_json,
    "no such trigger",      "trigger in use",     "trigger list full"
};

template <typename T>
static esp_err_t bank_post(httpd_req_t* req, const char* tail, const BankApi<T>& bank) {
    if (!require_auth(req)) return ESP_OK;
    const int n = atoi(tail);
    if (n < 0 || static_cast<size_t>(n) >= bank.count()) return send_err(req, 404, bank.missing);
    const auto i = static_cast<size_t>(n);
    if (strstr(tail, "/delete")) {
        if (!bank.erase(i)) return send_err(req, 409, bank.in_use);
        bank.edited(config::SceneEdit::Delete, i, 0);
        return send_ok(req);
    }

    cJSON* j = read_scene_body(req);
    if (!j) return ESP_OK;
    config::ScopedLock lock;  // read-modify-write
    T item          = bank.get(i);
    const char* why = bank.apply(j, item);
    cJSON_Delete(j);
    if (why) return send_err(req, 400, why);
    bank.set(i, item);
    return send_ok(req);
}

// Appends `item`, with the fields of the body — if there is one — over it.
template <typename T> static esp_err_t bank_add(httpd_req_t* req, T item, const BankApi<T>& bank) {
    if (!require_auth(req)) return ESP_OK;
    if (req->content_len > 0) {
        cJSON* j = read_scene_body(req);
        if (!j) return ESP_OK;
        const char* why = bank.apply(j, item);
        cJSON_Delete(j);
        if (why) return send_err(req, 400, why);
    }
    const int idx = bank.add(item);
    return idx < 0 ? send_err(req, 409, bank.full) : send_index(req, idx);
}

template <typename T> static esp_err_t bank_move(httpd_req_t* req, const BankApi<T>& bank) {
    if (!require_auth(req)) return ESP_OK;
    size_t from, to;
    if (!read_move(req, bank.count(), from, to)) return ESP_OK;
    bank.move(from, to);
    bank.edited(config::SceneEdit::Move, from, to);
    return send_ok(req);
}

esp_err_t handle_post_effect(httpd_req_t* req) {
    const char* tail = req->uri + strlen("/api/effect/");
    return bank_post(req, tail, kEffectApi);
}

esp_err_t handle_effects_add(httpd_req_t* req) {
    config::Effect e{};
    std::strncpy(e.name, "New effect", sizeof(e.name) - 1);
    e.num_colors = 1;
    std::memset(e.colors[0], 255, 3);
    return bank_add(req, e, kEffectApi);
}

esp_err_t handle_effects_move(httpd_req_t* req) {
    return bank_move(req, kEffectApi);
}

// ── Palette bank ─────────────────────────────────────────────────────────────
// POST /api/palette/{n}[/delete], /api/palettes/add, /api/palettes/move: as for
// the effects, with {"name", "colors": ["#rrggbb", …]} (1 to 4 colours).

esp_err_t handle_post_palette(httpd_req_t* req) {
    return bank_post(req, req->uri + strlen("/api/palette/"), kPaletteApi);
}

esp_err_t handle_palettes_add(httpd_req_t* req) {
    config::Palette p{};
    std::strncpy(p.name, "New palette", sizeof(p.name) - 1);
    p.num_colors = 1;
    std::memset(p.colors[0], 255, 3);
    return bank_add(req, p, kPaletteApi);
}

esp_err_t handle_palettes_move(httpd_req_t* req) {
    return bank_move(req, kPaletteApi);
}

// ── Triggers ─────────────────────────────────────────────────────────────────
// POST /api/trigger/{n}[/delete], /api/triggers/add, /api/triggers/move: as for the
// effects, with the fields of apply_trigger_json. They are pressed by /api/show.

esp_err_t handle_post_trigger(httpd_req_t* req) {
    return bank_post(req, req->uri + strlen("/api/trigger/"), kTriggerApi);
}

esp_err_t handle_triggers_add(httpd_req_t* req) {
    config::Trigger t{};
    std::strncpy(t.name, "New trigger", sizeof(t.name) - 1);
    t.effect = config::kSteadyEffect;
    return bank_add(req, t, kTriggerApi);
}

esp_err_t handle_triggers_move(httpd_req_t* req) {
    return bank_move(req, kTriggerApi);
}

// ── Live layout ──────────────────────────────────────────────────────────────
// POST /api/live/layout {"live_layout": {…}|null}: what the Live screen shows, and
// where, for every browser. The box keeps it without reading it.

esp_err_t handle_post_layout(httpd_req_t* req) {
    return post_list(req, "live_layout", set_layout_json, build_layout_json);
}

// ── Scenes ───────────────────────────────────────────────────────────────────
// POST /api/scene/{n}          partial update (apply_scene_json)
// POST /api/scene/{n}/play     play it
// POST /api/scene/{n}/delete   remove it; later scenes shift down by one
// POST /api/scenes/add         append (optional scene JSON body) → {"index":n};
//                              {"name":"…","from":"live"} = what plays now
// POST /api/scenes/move        {"from":a,"to":b}
// POST /api/scenes/stop

esp_err_t handle_post_scene(httpd_req_t* req) {
    if (!require_auth(req)) return ESP_OK;

    const char* tail = req->uri + strlen("/api/scene/");
    const int idx    = atoi(tail);
    if (idx < 0 || static_cast<size_t>(idx) >= config::num_scenes())
        return send_err(req, 404, "no such scene");

    if (strstr(tail, "/play")) {
        // Optional {"group": g}: on that fixture group alone.
        int group = -1;
        if (req->content_len > 0) {
            char pb[64];
            if (!read_body(req, pb, sizeof(pb) - 1)) return send_err(req, 400, "body too large");
            cJSON* pj       = cJSON_Parse(pb);
            const cJSON* jg = pj ? cJSON_GetObjectItemCaseSensitive(pj, "group") : nullptr;
            const bool bad  = !pj || (jg && (!cJSON_IsNumber(jg) || jg->valuedouble < 0 ||
                                            jg->valuedouble >= config::get_groups().count));
            if (!bad && jg) group = static_cast<int>(jg->valuedouble);
            cJSON_Delete(pj);
            if (bad) return send_err(req, 400, "group: an existing group");
        }
        dmx::scene_start_at(static_cast<uint8_t>(idx),
                            group < 0 ? dmx::Targets{} : dmx::on_groups(1u << group));
        return send_ok(req);
    }
    if (strstr(tail, "/stop")) {
        dmx::scene_stop_scene(static_cast<uint8_t>(idx));
        return send_ok(req);
    }
    if (strstr(tail, "/delete")) {
        config::delete_scene(static_cast<size_t>(idx));
        dmx::scene_list_edited(config::SceneEdit::Delete, static_cast<size_t>(idx));
        return send_ok(req);
    }

    cJSON* j = read_scene_body(req);
    if (!j) return ESP_OK;

    config::ScopedLock lock;  // read-modify-write
    auto sc         = config::get_scene(static_cast<size_t>(idx));
    const char* why = nullptr;
    const bool ok   = apply_scene_json(j, sc, &why);
    cJSON_Delete(j);
    if (!ok) return send_err(req, 400, why);
    config::set_scene(static_cast<size_t>(idx), sc);
    return send_ok(req);
}

esp_err_t handle_scenes_add(httpd_req_t* req) {
    if (!require_auth(req)) return ESP_OK;
    // A new scene plays the first effect everywhere until its parts are set.
    config::Scene sc = config::make_scene("New scene", 0);
    bool live        = false;
    if (req->content_len > 0) {
        cJSON* j = read_scene_body(req);
        if (!j) return ESP_OK;
        const char* why  = nullptr;
        const cJSON* src = cJSON_GetObjectItemCaseSensitive(j, "from");
        live             = cJSON_IsString(src) && std::strcmp(src->valuestring, "live") == 0;
        const bool ok    = apply_scene_json(j, sc, &why);
        cJSON_Delete(j);
        if (!ok) return send_err(req, 400, why);
    }
    if (live) {
        const char* why = nullptr;
        const int idx   = dmx::live_store(sc.name, &why);
        return idx < 0 ? send_err(req, 409, why) : send_index(req, idx);
    }
    const int idx = config::add_scene(sc);
    if (idx < 0) return send_err(req, 409, "scene list full");
    return send_index(req, idx);
}

esp_err_t handle_scenes_move(httpd_req_t* req) {
    if (!require_auth(req)) return ESP_OK;
    size_t from, to;
    if (!read_move(req, config::num_scenes(), from, to)) return ESP_OK;
    config::move_scene(from, to);
    dmx::scene_list_edited(config::SceneEdit::Move, from, to);
    return send_ok(req);
}

esp_err_t handle_scenes_stop(httpd_req_t* req) {
    if (!require_auth(req)) return ESP_OK;
    dmx::scene_stop();
    return send_ok(req);
}

}  // namespace pixfrog::web::impl
