// /api/show: what plays, the masters and the live controls — the one command
// behind the Live screen, a MIDI controller's pads, and what one pixfrog tells
// the others that go along with it.

#include "web_internal.h"
#include <strings.h>

namespace pixfrog::web::impl {

// ── What it says ─────────────────────────────────────────────────────────────

static double percent_of(uint16_t level) {
    return (static_cast<unsigned>(level) * 1000u + 32767u) / 65535u / 10.0;
}

// The fields an override asks for, as "set" takes them.
static cJSON* build_ride_json(const dmx::EffectOverride& o) {
    cJSON* js = cJSON_CreateObject();
    for (const auto& f : dmx::kOverrideFields) {
        const int v = o.*f.at;
        if (v < 0) continue;
        if (f.name)
            cJSON_AddStringToObject(js, f.id, f.name(static_cast<uint8_t>(v)));
        else if (f.max == 1)
            cJSON_AddBoolToObject(js, f.id, v != 0);
        else
            cJSON_AddNumberToObject(js, f.id,
                                    f.at == &dmx::EffectOverride::bank
                                        ? config::effect_number(static_cast<uint8_t>(v))
                                        : v);
    }
    if (o.num_colors > 0) {
        uint8_t rgb[config::kSceneColorsMax][3];
        for (size_t k = 0; k < config::kSceneColorsMax; ++k)
            for (size_t j = 0; j < 3; ++j)
                rgb[k][j] = static_cast<uint8_t>(o.color[k][j]);
        add_colors_json(js, rgb, static_cast<size_t>(o.num_colors));
    } else if (dmx::any_color(o)) {
        cJSON* ja = cJSON_AddArrayToObject(js, "slots");
        for (const auto& c : o.color) {
            char hex[8];
            const auto at = [&](size_t j) { return static_cast<unsigned>(c[j] < 0 ? 0 : c[j]); };
            snprintf(hex, sizeof(hex), "#%02x%02x%02x", at(0) & 0xFF, at(1) & 0xFF, at(2) & 0xFF);
            cJSON_AddItemToArray(ja,
                                 dmx::color_set(c) ? cJSON_CreateString(hex) : cJSON_CreateNull());
        }
    }
    return js;
}

// The places that have something of their own:
// [{"layer":0,"group":-1,"scene":3,"desk":false,"set":{…}}, …]. "group" -1 is
// everything, "scene" -1 none, -2 a look of the live controls'.
static cJSON* build_rows_json() {
    cJSON* jr = cJSON_CreateArray();
    for (size_t l = 0; l < config::kLayers; ++l)
        for (size_t r = 0; r < config::kRows; ++r) {
            const dmx::PlaceView v = dmx::place_view(l, r);
            if (v.scene == -1 && !dmx::override_asks(v.ride)) continue;
            cJSON* jo = cJSON_CreateObject();
            cJSON_AddNumberToObject(jo, "layer", static_cast<double>(l));
            cJSON_AddNumberToObject(jo, "group", config::group_of_row(static_cast<uint8_t>(r)));
            cJSON_AddNumberToObject(jo, "scene", v.scene);
            if (v.desk) cJSON_AddBoolToObject(jo, "desk", true);
            cJSON_AddItemToObject(jo, "set", build_ride_json(v.ride));
            cJSON_AddItemToArray(jr, jo);
        }
    return jr;
}

// [{"blend":"cover","level":100}, …], to the last one that is not just that.
cJSON* build_layers_json(const config::SceneLayer* layers, size_t n) {
    cJSON* jl = cJSON_CreateArray();
    for (size_t l = 0; l < n; ++l) {
        cJSON* jo = cJSON_CreateObject();
        cJSON_AddStringToObject(jo, "blend", config::blend_id(layers[l].blend));
        cJSON_AddNumberToObject(jo, "level", ((255 - layers[l].dim) * 100 + 127) / 255);
        cJSON_AddItemToArray(jl, jo);
    }
    return jl;
}

cJSON* build_show_json() {
    cJSON* js       = cJSON_CreateObject();
    const auto list = [&](const char* key, size_t n, auto value) {
        cJSON* ja = cJSON_AddArrayToObject(js, key);
        for (size_t i = 0; i < n; ++i)
            cJSON_AddItemToArray(ja, cJSON_CreateNumber(value(i)));
    };
    const size_t groups = config::get_groups().count;

    // The levels: "_local" is what is set here, its twin what shows after the desk's.
    cJSON_AddNumberToObject(js, "grand", percent_of(dmx::grand_effective()));
    cJSON_AddNumberToObject(js, "grand_local", percent_of(dmx::grand_master()));
    list("group_master", groups, [](size_t g) { return percent_of(dmx::group_master_local(g)); });
    cJSON_AddBoolToObject(js, "blackout", dmx::blackout_effective());
    cJSON_AddBoolToObject(js, "blackout_local", dmx::blackout_local());
    cJSON_AddNumberToObject(js, "group_blackout", dmx::group_blackout_local());
    cJSON_AddNumberToObject(js, "strobe_hz", dmx::strobe_effective() / 10.0);
    cJSON_AddNumberToObject(js, "strobe_hz_local", dmx::strobe_local() / 10.0);
    list("group_strobe_hz", groups, [](size_t g) { return dmx::group_strobe_local(g) / 10.0; });
    cJSON_AddNumberToObject(js, "fade_ms", dmx::scene_fade_ms());
    cJSON_AddNumberToObject(js, "bpm", dmx::tempo() / 10.0);
    cJSON_AddBoolToObject(js, "freeze", dmx::frozen());
    cJSON_AddBoolToObject(js, "follow", config::get_global().follow_live);
    cJSON_AddStringToObject(js, "control",
                            !config::get_control().enabled ? "off"
                            : dmx::control_live()          ? "live"
                                                           : "idle");

    config::SceneLayer layers[config::kLayers];
    for (size_t l = 0; l < config::kLayers; ++l)
        layers[l] = dmx::layer(l);
    cJSON_AddItemToObject(js, "layers", build_layers_json(layers, config::kLayers));
    cJSON_AddItemToObject(js, "rows", build_rows_json());
    cJSON_AddNumberToObject(js, "triggers", dmx::triggers_on());  // bit n = trigger n
    // Outputs where what plays waits: their pixels come first (config "priority").
    cJSON_AddNumberToObject(js, "covered", dmx::covered_outputs());
    if (const dmx::Outline o = dmx::outline(); o.count)
        list("within", o.count * 2u, [&o](size_t i) { return o.corner[i / 2][i % 2] * 0.25; });
    return js;
}

// ── What it is told ──────────────────────────────────────────────────────────
// A scene, an effect, a trigger or a group goes by its place in its list, or by its name.
// {"groups":1                   where: a bit mask, or a list of groups;
//  "all":true                  and what the groups have not of their own.
//                               Neither = everywhere
//  "layer": 0..3               on that layer. Left out: the first for a look, where
//                               its parts go for a scene, all of them to stop or clear
//  "within": [x0,y0,x1,y1,…]    the stage the looks on everything cross, when
//                               this rig is a part of a larger one: the corners
//                               of it all, 1 to 16 points in LED pitches on this
//                               box's own plan. null = this rig alone, as for a
//                               scene started without a word of it
//  "stop": scene                that scene alone, where it plays there
//  "scene": scene | null        play it there | stop what plays there
//  "set": {"palette":2,…}       ride the look there: the fields of
//                               dmx::kOverrideFields and "colors" (1 to 4),
//                               null = back to the scene's own; or "slots", up
//                               to 4 of the look's colours one by one, null =
//                               left as it is. "effect" -1 is the colours alone,
//                               -3 black
//  "clear": true                nothing ridden there any more
//  "now": true                  at once: no crossfade (a colour being dragged)
//  "level": 0..100, "blend": "cover"|"add"|"max"|"mask"
//                               of "layer", as a whole
//  "master": 0..100, "blackout": true|false|"toggle", "strobe_hz": 0..25
//                               there; everywhere = the grand master's
//  "triggers": {"2":"press", "Blinder":"release"}
//                               "press" and "release" its button; "keep" while it
//                               is down, said again within dmx::kHoldMs; "on" and
//                               "off" whatever it was
//  "bpm": 0..480, "beat": true, "freeze": true|false|"toggle", "fade_ms": n|null
//                               of the whole box
//  "clock": [show, flash]       the clocks of the box it goes along with, ms
//  "boxes": [{"ip":"…","show":{…}}, …]
//                               the boxes that go along with this one, below
// All of them optional, in that order, all or nothing.

namespace {

// What is done to a trigger.
enum Press : uint8_t { kPress, kKeep, kRelease, kTurnOn, kTurnOff, kPresses };
constexpr const char* kPressIds[kPresses] = { "press", "keep", "release", "on", "off" };

struct ShowCommand {
    dmx::Targets on;
    bool nowhere = false;  // it names places this box does not have
    bool scene = false, clear = false, now = false, beat = false;
    int scene_index = -1;  // -1 = stop
    int stop        = -1;
    bool within     = false;
    dmx::Outline outline;
    dmx::OverrideEdit set;
    int level = -1, blend = -1;
    uint32_t triggers[kPresses]                                   = {};  // bit n = trigger n
    int master                                                    = -1;
    enum Switch : uint8_t { kLeave, kOff, kOn, kToggle } blackout = kLeave, freeze = kLeave;
    int strobe_hz10 = -1;
    int bpm10       = -1;
    bool fade       = false;
    int fade_ms     = -1;
    bool clock      = false;
    dmx::Clocks clocks{};
};

bool number_in(const cJSON* j, double lo, double hi) {
    return cJSON_IsNumber(j) && j->valuedouble >= lo && j->valuedouble <= hi;
}

// What a list has at a place, by that place or by its name in any case; -1 =
// nothing there.
template <typename NameAt> int listed(const cJSON* it, size_t n, NameAt name_at) {
    if (!cJSON_IsString(it))
        return number_in(it, 0, static_cast<double>(n) - 1) ? it->valueint : -1;
    char name[32];
    for (size_t i = 0; i < n; ++i)
        if (name_at(i, name) && strcasecmp(name, it->valuestring) == 0) return static_cast<int>(i);
    return -1;
}
using Name = char (&)[32];
int listed_scene(const cJSON* it) {
    return listed(it, config::num_scenes(), [](size_t i, Name to) {
        config::Scene sc;
        return config::copy_scene(i, sc) && std::snprintf(to, sizeof(to), "%s", sc.name) > 0;
    });
}
int listed_effect(const cJSON* it) {
    return listed(it, config::num_effects(), [](size_t i, Name to) {
        config::Effect e;
        return config::copy_effect(i, e) && std::snprintf(to, sizeof(to), "%s", e.name) > 0;
    });
}
int listed_trigger(const char* key) {
    char* end    = nullptr;
    const long n = std::strtol(key, &end, 10);
    if (end != key && *end == '\0')
        return n >= 0 && n < static_cast<long>(config::num_triggers()) ? static_cast<int>(n) : -1;
    config::Trigger t;
    for (size_t i = 0; config::copy_trigger(i, t); ++i)
        if (strcasecmp(t.name, key) == 0) return static_cast<int>(i);
    return -1;
}
int listed_group(const cJSON* it) {
    return listed(it, config::get_groups().count, [](size_t i, Name to) {
        return std::snprintf(to, sizeof(to), "%s", config::get_groups().groups[i].name) > 0;
    });
}

bool parse_outline(const cJSON* j, dmx::Outline& o) {
    const int n = cJSON_IsArray(j) ? cJSON_GetArraySize(j) : 0;
    if (n < 2 || n % 2 || n > static_cast<int>(dmx::Outline::kMost * 2)) return false;
    int k = 0;
    for (const cJSON* it = j->child; it; it = it->next, ++k) {
        if (!number_in(it, INT16_MIN / 4.0, INT16_MAX / 4.0)) return false;
        const double q         = it->valuedouble * 4;
        o.corner[k / 2][k % 2] = static_cast<int16_t>(q < 0 ? q - 0.5 : q + 0.5);
    }
    o.count = static_cast<uint16_t>(n / 2);
    return true;
}

// One field of "set": nullptr, or why not.
const char* parse_ridden(const cJSON* js, const cJSON* it, dmx::OverrideEdit& e) {
    if (std::strcmp(it->string, "colors") == 0) {
        uint8_t rgb[config::kSceneColorsMax][3];
        const int n = cJSON_IsNull(it) ? -1 : parse_colors_json(js, rgb);
        if (!n) return "set colors: 1 to 4 \"#rrggbb\", or null";
        e.colors = true;
        if (n < 0) return nullptr;
        e.to.num_colors = static_cast<int16_t>(n);
        for (size_t k = 0; k < config::kSceneColorsMax; ++k)
            for (size_t j = 0; j < 3; ++j)
                e.to.color[k][j] = rgb[k % static_cast<size_t>(n)][j];
        return nullptr;
    }
    if (std::strcmp(it->string, "slots") == 0) {
        static constexpr char kRefused[] = "set slots: up to 4 \"#rrggbb\" or null";
        const int many                   = cJSON_IsArray(it) ? cJSON_GetArraySize(it) : 0;
        if (many < 1 || many > static_cast<int>(config::kSceneColorsMax)) return kRefused;
        size_t k = 0;
        for (const cJSON* c = it->child; c; c = c->next, ++k) {
            uint8_t rgb[3];
            if (cJSON_IsNull(c)) continue;
            if (!parse_hex_color(c, rgb)) return kRefused;
            e.slots |= static_cast<uint8_t>(1u << k);
            for (size_t j = 0; j < 3; ++j)
                e.to.color[k][j] = rgb[j];
        }
        return nullptr;
    }
    size_t n = 0;
    while (n < dmx::kNumOverrideFields && std::strcmp(it->string, dmx::kOverrideFields[n].id) != 0)
        ++n;
    if (n == dmx::kNumOverrideFields) return "set: no such field";
    const auto& f = dmx::kOverrideFields[n];
    int v         = -1;
    if (cJSON_IsNull(it)) {
    } else if (f.name) {
        for (int k = 0; cJSON_IsString(it) && k <= f.max && v < 0; ++k)
            if (std::strcmp(it->valuestring, f.name(static_cast<uint8_t>(k))) == 0) v = k;
        if (v < 0) return "set: no such wave, mode or shape";
    } else if (f.max == 1 && cJSON_IsBool(it)) {
        v = cJSON_IsTrue(it);
    } else if (f.at == &dmx::EffectOverride::bank) {
        v = number_in(it, -3, -1) ? config::effect_of_number(it->valueint) : listed_effect(it);
        if (v < 0 || v == config::kSameEffect)
            return "set effect: one of the effect bank, -1 (the colours alone) or -3 (black)";
    } else if (f.at == &dmx::EffectOverride::palette) {
        if (!number_in(it, 0, static_cast<double>(config::num_palettes()) - 1))
            return "set palette: an index in the palette bank";
        v = it->valueint;
    } else {
        if (!number_in(it, 0, f.max)) return "set: a value out of range";
        v = it->valueint;
        if (f.at == &dmx::EffectOverride::speed && v == 0) v = -1;  // as stored
    }
    e.fields   |= 1u << n;
    e.to.*f.at  = static_cast<int16_t>(v);
    return nullptr;
}

const char* parse_show(const cJSON* j, ShowCommand& c, bool afar) {
    using Switch      = ShowCommand::Switch;
    const char* why   = nullptr;
    const auto refuse = [&](const char* reason) {
        if (!afar && !why) why = reason;
    };
    const auto field  = [&](const char* key) { return cJSON_GetObjectItemCaseSensitive(j, key); };
    const auto number = [&](const char* key, double lo, double hi, double unit, int& out,
                            const char* refused) {
        const cJSON* it = field(key);
        if (!it) return;
        if (number_in(it, lo, hi))
            out = static_cast<int>(it->valuedouble * unit + 0.5);
        else
            refuse(refused);
    };
    const auto onoff = [&](const char* key, Switch& out, const char* refused) {
        const cJSON* it = field(key);
        if (!it) return;
        if (cJSON_IsBool(it))
            out = cJSON_IsTrue(it) ? ShowCommand::kOn : ShowCommand::kOff;
        else if (!afar && cJSON_IsString(it) && std::strcmp(it->valuestring, "toggle") == 0)
            out = ShowCommand::kToggle;  // from afar it is said twice (tell_boxes)
        else
            refuse(refused);
    };
    int groups = 0;
    if (const cJSON* list = field("groups"); cJSON_IsArray(list)) {
        for (const cJSON* it = list->child; it; it = it->next)
            if (const int g = listed_group(it); g >= 0)
                groups |= 1 << g;
            else
                refuse("groups: no such group");
    } else {
        number("groups", 0, (1u << config::kMaxGroups) - 1, 1, groups, "groups: 0..65535");
    }
    const bool all = cJSON_IsTrue(field("all"));
    c.nowhere      = field("groups") && !groups && !all;
    if (c.nowhere) refuse("groups: one at least, or leave it out for everywhere");
    c.on       = dmx::on_groups(static_cast<uint32_t>(groups));
    c.on.rows |= all ? 1u : 0u;
    int layer  = -1;
    number("layer", 0, config::kLayers - 1.0, 1, layer, "layer: 0..3");
    c.on.layer = static_cast<int8_t>(layer);
    if (const cJSON* it = field("stop")) {
        c.stop = listed_scene(it);
        if (c.stop < 0) refuse("stop: one of the scene list");
    }
    if (const cJSON* it = field("scene")) {
        c.scene_index = listed_scene(it);
        c.scene       = c.scene_index >= 0 || cJSON_IsNull(it);
        if (!c.scene) refuse("scene: one of the scene list, or null");
    }
    if (const cJSON* it = field("within")) {
        dmx::Outline o;
        c.within = cJSON_IsNull(it) || parse_outline(it, o);
        if (c.within)
            c.outline = o;
        else
            refuse("within: 1 to 16 points, x and y in LED pitches, or null");
    }
    if (const cJSON* js = field("set")) {
        if (!cJSON_IsObject(js)) refuse("set: an object");
        for (const cJSON* it = cJSON_IsObject(js) ? js->child : nullptr; it; it = it->next)
            if (const char* refused = parse_ridden(js, it, c.set)) refuse(refused);
    }
    c.clear = cJSON_IsTrue(field("clear"));
    c.now   = cJSON_IsTrue(field("now"));
    c.beat  = cJSON_IsTrue(field("beat"));
    number("level", 0, 100, 2.55, c.level, "level: 0..100");
    if (const cJSON* it = field("blend")) {
        for (uint8_t b = 0; cJSON_IsString(it) && b < config::kBlendCount; ++b)
            if (std::strcmp(it->valuestring, config::blend_id(b)) == 0) c.blend = b;
        if (c.blend < 0) refuse("blend: cover, add, max or mask");
    }
    if ((c.level >= 0 || c.blend >= 0) && layer < 0) refuse("level, blend: with a \"layer\"");
    if (const cJSON* jt = field("triggers")) {
        if (!cJSON_IsObject(jt)) refuse("triggers: an object");
        for (const cJSON* it = cJSON_IsObject(jt) ? jt->child : nullptr; it; it = it->next) {
            const int i = listed_trigger(it->string);
            const int p = cJSON_IsString(it) ? lookup(kPressIds, kPresses, it->valuestring) : -1;
            if (i < 0 || p < 0)
                refuse("triggers: one of the list, to press, keep, release, on or off");
            else
                c.triggers[p] |= 1u << i;
        }
    }
    number("master", 0, 100, 655.35, c.master, "master: 0..100");
    onoff("blackout", c.blackout, "blackout: true|false|\"toggle\"");
    number("strobe_hz", 0, 25, 10, c.strobe_hz10, "strobe_hz: 0..25");
    number("bpm", 0, dmx::kTempoMax / 10.0, 10, c.bpm10, "bpm: 0..480");
    onoff("freeze", c.freeze, "freeze: true|false|\"toggle\"");
    c.fade = cJSON_IsNull(field("fade_ms"));
    if (!c.fade) {
        number("fade_ms", 0, config::kMaxSceneFadeMs, 1, c.fade_ms, "fade_ms: 0..25500");
        c.fade = c.fade_ms >= 0;
    }
    if (const cJSON* it = field("clock")) {
        constexpr double kMost = 1e14;  // ms: three thousand years
        const cJSON* show      = cJSON_GetArrayItem(it, 0);
        const cJSON* flash     = cJSON_GetArrayItem(it, 1);
        c.clock                = number_in(show, 0, kMost) && number_in(flash, 0, kMost);
        if (c.clock)
            c.clocks = { static_cast<uint64_t>(show->valuedouble),
                         static_cast<uint64_t>(flash->valuedouble) };
        else
            refuse("clock: two times in ms");
    }
    return why;
}

void run_levels(const ShowCommand& c) {
    const uint32_t groups = c.on.groups();
    const bool all        = c.on.everything();
    if (c.master >= 0) {
        const auto level = static_cast<uint16_t>(c.master);
        if (all) dmx::grand_set(level);
        dmx::group_master_set(groups, level);
    }
    if (c.blackout != ShowCommand::kLeave) {
        bool dark = c.blackout == ShowCommand::kOn;
        if (c.blackout == ShowCommand::kToggle)  // dark when anything there is lit
            dark = (all && !dmx::blackout_local()) ||
                   (dmx::group_blackout_local() & groups) != groups;
        if (all) dmx::blackout_set(dark);
        dmx::group_blackout_set(groups, dark);
    }
    if (c.strobe_hz10 >= 0) {
        const auto hz10 = static_cast<uint8_t>(c.strobe_hz10);
        if (all) dmx::strobe_set(hz10);
        dmx::group_strobe_set(groups, hz10);
    }
    if (c.on.layer < 0) return;
    const auto layer = static_cast<size_t>(c.on.layer);
    if (c.level >= 0) dmx::layer_level_set(layer, static_cast<uint8_t>(c.level));
    if (c.blend >= 0) dmx::layer_blend_set(layer, static_cast<uint8_t>(c.blend));
}

// "on" twice is on: what another box is told, it is told twice (tell_boxes).
void run_triggers(const ShowCommand& c) {
    const uint32_t on = dmx::triggers_on();
    for (uint8_t i = 0; i < config::kMaxTriggers; ++i) {
        const auto asked = [&](Press p) { return ((c.triggers[p] >> i) & 1) != 0; };
        const bool is_on = ((on >> i) & 1) != 0;
        if (asked(kPress) || (asked(kTurnOn) && !is_on)) dmx::trigger_press(i);
        if (asked(kKeep) || (asked(kTurnOn) && is_on)) dmx::trigger_keep(i);
        if (asked(kRelease)) dmx::trigger_release(i);
        if (asked(kTurnOff)) dmx::trigger_release(i, true);
    }
}

// What it does at the places it names.
void run_there(const ShowCommand& c) {
    const int32_t fade = c.now ? 0 : dmx::kDefaultFade;
    if (c.clear) dmx::live_clear(c.on);
    if (c.stop >= 0) dmx::scene_stop_scene(static_cast<uint8_t>(c.stop), c.on, fade);
    if (c.scene && c.scene_index >= 0)
        dmx::scene_start_at(static_cast<uint8_t>(c.scene_index), c.on, fade, c.outline);
    else if (c.scene)
        dmx::scene_stop_at(c.on, fade);
    if (c.set.any()) dmx::live_ride(c.on, c.set, fade);
    run_levels(c);
}

// ── The boxes that go along ──────────────────────────────────────────────────
// Each does its "show" of "boxes" as its own POST /api/show would — best by
// names, for its lists are its own. It is told so by an ArtCommand (artnet.h),
// "Show={…}&", with the clocks of this box, on which the effects of both move
// in step; without a "show" it is told the time.

constexpr char kShowCommand[] = "Show=";

// The text of that command; its length, 0 when it is too long for one.
size_t box_command(cJSON* show, char (&text)[artnet::kCommandTextMax]) {
    const dmx::Clocks now = dmx::clocks();
    const cJSON* clock    = cJSON_GetObjectItemCaseSensitive(show, "clock");
    cJSON_SetNumberValue(cJSON_GetArrayItem(clock, 0), now.show);
    cJSON_SetNumberValue(cJSON_GetArrayItem(clock, 1), now.flash);
    size_t n = sizeof(kShowCommand) - 1;
    std::memcpy(text, kShowCommand, n);
    if (!cJSON_PrintPreallocated(show, text + n, static_cast<int>(sizeof(text) - n), false))
        return 0;
    n += std::strlen(text + n);
    // "&" ends a command. In JSON it is a letter of a name: spelled out.
    static constexpr char kSpelled[] = "\\u0026";
    constexpr size_t kLonger         = sizeof(kSpelled) - 2;
    for (char* at = text; (at = std::strchr(at, '&')) != nullptr;) {
        if (n + kLonger >= sizeof(text)) return 0;
        std::memmove(at + sizeof(kSpelled) - 1, at + 1, std::strlen(at));
        std::memcpy(at, kSpelled, sizeof(kSpelled) - 1);
        n += kLonger;
    }
    if (n + 1 >= sizeof(text)) return 0;
    text[n++] = '&';
    return n;
}

bool box_ip(const cJSON* box, uint32_t& ip) {
    const cJSON* it = cJSON_GetObjectItemCaseSensitive(box, "ip");
    return cJSON_IsString(it) && parse_ip(it->valuestring, ip) && ip >> 24 > 0 && ip >> 24 < 224;
}

// Makes each entry of "boxes" ready to be said: nullptr, or why not.
const char* ready_boxes(const cJSON* boxes) {
    if (!boxes) return nullptr;
    if (!cJSON_IsArray(boxes)) return "boxes: a list";
    char text[artnet::kCommandTextMax];
    for (cJSON* box = boxes->child; box; box = box->next) {
        uint32_t ip = 0;
        if (!box_ip(box, ip)) return "boxes: each with its \"ip\"";
        if (!cJSON_HasObjectItem(box, "show")) cJSON_AddObjectToObject(box, "show");
        cJSON* show = cJSON_GetObjectItemCaseSensitive(box, "show");
        if (!cJSON_IsObject(show)) return "boxes: \"show\" is an object";
        const double times[2] = {};
        cJSON_DeleteItemFromObjectCaseSensitive(show, "clock");
        cJSON_AddItemToObject(show, "clock", cJSON_CreateDoubleArray(times, 2));
        if (!box_command(show, text)) return "boxes: a \"show\" too long for an ArtCommand";
    }
    return nullptr;
}

void tell_boxes(const cJSON* boxes) {
    char text[artnet::kCommandTextMax];
    for (const cJSON* box = boxes ? boxes->child : nullptr; box; box = box->next) {
        uint32_t ip    = 0;
        const size_t n = box_command(cJSON_GetObjectItemCaseSensitive(box, "show"), text);
        if (n && box_ip(box, ip)) artnet::send_command(ip, text, n);
    }
}

}  // namespace

const char* apply_show_json(const cJSON* j, bool afar) {
    config::ScopedLock lock;  // the lists stay what they are from the name to the scene
    ShowCommand c;
    if (!cJSON_IsObject(j)) return "an object";
    if (const char* why = parse_show(j, c, afar)) return why;

    // The time first: what follows fades over it.
    if (c.fade) dmx::fade_set(c.fade_ms);
    if (c.within) dmx::outline_set(c.outline);
    if (!c.nowhere) run_there(c);
    run_triggers(c);
    if (c.bpm10 >= 0) dmx::tempo_set(static_cast<uint16_t>(c.bpm10));
    if (c.beat) dmx::tempo_beat();
    if (c.freeze != ShowCommand::kLeave)
        dmx::freeze_set(c.freeze == ShowCommand::kToggle ? !dmx::frozen()
                                                         : c.freeze == ShowCommand::kOn);
    if (c.clock) dmx::clocks_keep(c.clocks);
    return nullptr;
}

esp_err_t handle_post_show(httpd_req_t* req) {
    if (!require_auth(req)) return ESP_OK;
    char* buf = big_body_buffer();
    if (!buf) return send_err(req, 500, "out of memory");
    if (!read_body(req, buf, kBigBodyMax - 1)) return send_err(req, 400, "body too large or empty");
    cJSON* j = cJSON_Parse(buf);
    if (!j) return send_err(req, 400, "invalid JSON");
    const cJSON* boxes = cJSON_GetObjectItemCaseSensitive(j, "boxes");
    const char* why    = ready_boxes(boxes);
    if (!why) why = apply_show_json(j);
    esp_err_t sent = ESP_OK;
    if (why) {
        sent = send_err(req, 400, why);
    } else {
        tell_boxes(boxes);
        sent = send_json(req, build_show_json());
        tell_boxes(boxes);  // again, as a datagram can get lost: told twice it is done once
    }
    cJSON_Delete(j);
    return sent;
}

}  // namespace pixfrog::web::impl

namespace pixfrog::web {

// How deep the brackets of a JSON text go, those in its strings aside. cJSON
// calls itself at each: a datagram of nothing else would take more stack than
// the task that receives it has.
static int json_depth(const char* json, size_t len) {
    int deep = 0, deepest = 0;
    bool in_string = false;
    for (size_t i = 0; i < len; ++i) {
        const char c = json[i];
        if (c == '"')
            in_string = !in_string;
        else if (in_string)
            i += c == '\\';
        else if (c == '[' || c == '{')
            deepest = ++deep > deepest ? deep : deepest;
        else if (c == ']' || c == '}')
            --deep;
    }
    return deepest;
}

void follow_show(const char* json, size_t len, uint32_t from_ip) {
    if (json_depth(json, len) > 8) return;  // a command is three deep
    cJSON* j = cJSON_ParseWithLength(json, len);
    if (!j) return;
    impl::apply_show_json(j, true);
    cJSON_Delete(j);
    static uint32_t leader = 0;
    if (from_ip != leader) {
        char ip[16];
        impl::fmt_ip(ip, sizeof(ip), from_ip);
        ESP_LOGI(impl::TAG, "live commands from %s", ip);
        leader = from_ip;
    }
}

}  // namespace pixfrog::web
