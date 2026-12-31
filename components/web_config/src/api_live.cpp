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
        else  // no effect of the bank: the colours alone
            cJSON_AddNumberToObject(
                js, f.id,
                f.at == &dmx::EffectOverride::bank && v == config::kSteadyEffect ? -1 : v);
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

// What is ridden, places ridden alike together:
// [{"outputs":3,"groups":0,"set":{…}}, …].
static cJSON* build_rides_json() {
    cJSON* jr = cJSON_CreateArray();
    // 1.4 kB: neither on the stack of the httpd or the push task, nor in the
    // internal RAM.
    auto* v = static_cast<dmx::LiveView*>(
        heap_caps_malloc(sizeof(dmx::LiveView), MALLOC_CAP_SPIRAM));
    if (!v) return jr;
    dmx::live_view(*v);
    constexpr size_t kPlaces = config::kNumChannels + config::kMaxGroups;
    const auto at            = [v](size_t i) -> const dmx::EffectOverride& {
        return i < config::kNumChannels ? v->outputs[i] : v->groups[i - config::kNumChannels];
    };
    uint32_t done = 0;
    for (size_t i = 0; i < kPlaces; ++i) {
        if (((done >> i) & 1) || !dmx::override_asks(at(i))) continue;
        uint32_t alike = 0;
        for (size_t k = i; k < kPlaces; ++k)
            if (dmx::same_override(at(i), at(k))) alike |= 1u << k;
        done      |= alike;
        cJSON* jo  = cJSON_CreateObject();
        cJSON_AddNumberToObject(jo, "outputs", alike & dmx::kAllOutputs);
        cJSON_AddNumberToObject(jo, "groups", alike >> config::kNumChannels);
        cJSON_AddItemToObject(jo, "set", build_ride_json(at(i)));
        cJSON_AddItemToArray(jr, jo);
    }
    heap_caps_free(v);
    return jr;
}

cJSON* build_show_json() {
    cJSON* js       = cJSON_CreateObject();
    const auto list = [&](const char* key, size_t n, auto value) {
        cJSON* ja = cJSON_AddArrayToObject(js, key);
        for (size_t i = 0; i < n; ++i)
            cJSON_AddItemToArray(ja, cJSON_CreateNumber(value(i)));
    };
    constexpr size_t kOuts = config::kNumChannels;
    const size_t groups    = config::get_groups().count;

    // The levels: "master" is what each output shows at, after the grand master
    // and the desk's; "_local" and the others are the values set here.
    cJSON_AddNumberToObject(js, "grand", percent_of(dmx::grand_master()));
    list("master", kOuts, [](size_t o) { return percent_of(dmx::master_effective(o)); });
    list("master_local", kOuts, [](size_t o) { return percent_of(dmx::master_local(o)); });
    list("group_master", groups, [](size_t g) { return percent_of(dmx::group_master_local(g)); });
    cJSON_AddNumberToObject(js, "blackout", dmx::blackout_effective());
    cJSON_AddNumberToObject(js, "blackout_local", dmx::blackout_local());
    cJSON_AddNumberToObject(js, "group_blackout", dmx::group_blackout_local());
    list("strobe_hz", kOuts, [](size_t o) { return dmx::strobe_effective(o) / 10.0; });
    list("group_strobe_hz", groups, [](size_t g) { return dmx::group_strobe_local(g) / 10.0; });
    cJSON_AddNumberToObject(js, "fade_ms", dmx::scene_fade_ms());
    cJSON_AddNumberToObject(js, "bpm", dmx::tempo() / 10.0);
    cJSON_AddBoolToObject(js, "freeze", dmx::frozen());
    cJSON_AddBoolToObject(js, "follow", config::get_global().follow_live);
    cJSON_AddStringToObject(js, "control",
                            !config::get_control().enabled ? "off"
                            : dmx::control_live()          ? "live"
                                                           : "idle");

    // What plays: per output, and on groups ([[scene, group], …], the bars they
    // own). -1 = the live input, -2 = a look of the live controls'.
    list("scenes", kOuts, [](size_t o) { return dmx::scene_on_output(o); });
    // Outputs where it waits: their pixels come first (config "priority").
    cJSON_AddNumberToObject(js, "covered", dmx::covered_outputs());
    dmx::PlayInfo plays[16];
    const size_t np = dmx::active_plays(plays, 16);
    cJSON* jpl      = cJSON_AddArrayToObject(js, "plays");
    for (size_t i = 0; i < np && i < 16; ++i) {
        cJSON* p = cJSON_CreateArray();
        cJSON_AddItemToArray(p, cJSON_CreateNumber(plays[i].scene));
        cJSON_AddItemToArray(p, cJSON_CreateNumber(plays[i].group));
        cJSON_AddItemToArray(jpl, p);
    }
    cJSON_AddItemToObject(js, "live", build_rides_json());
    if (const dmx::Outline o = dmx::outline(); o.count)
        list("within", o.count * 2u, [&o](size_t i) { return o.corner[i / 2][i % 2] * 0.25; });
    return js;
}

// ── What it is told ──────────────────────────────────────────────────────────
// A scene, an effect or a group goes by its place in its list, or by its name.
// {"outputs":3,"groups":1}      where: bit masks, or a list of groups;
//                               neither = everywhere
//  "within": [x0,y0,x1,y1,…]    the stage the looks on the outputs cross, when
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
//                               left as it is
//  "clear": true                nothing ridden there any more
//  "now": true                  at once: no crossfade (a colour being dragged)
//  "hold": id                   the scene, "set", "blackout" and "strobe_hz" of
//                               this command only while it is held; said again
//                               within dmx::kHoldMs, or let go
//  "release": id
//  "master": 0..100, "blackout": true|false|"toggle", "strobe_hz": 0..25
//                               there; "master" everywhere = the grand master
//  "bpm": 0..480, "beat": true, "freeze": true|false|"toggle", "fade_ms": n|null
//                               of the whole box
//  "clock": [show, flash]       the clocks of the box it goes along with, ms
//  "boxes": [{"ip":"…","show":{…}}, …]
//                               the boxes that go along with this one, below
// All of them optional, in that order, all or nothing.

namespace {

struct ShowCommand {
    dmx::Targets on;
    bool nowhere = false;  // it names places this box does not have
    bool scene = false, clear = false, now = false, beat = false;
    int scene_index = -1;  // -1 = stop
    int stop        = -1;
    bool within     = false;
    dmx::Outline outline;
    dmx::OverrideEdit set;
    int hold = -1, release = -1;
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
        v = number_in(it, -1, -1) ? config::kSteadyEffect : listed_effect(it);
        if (v < 0) return "set effect: one of the effect bank, or -1 (the colours alone)";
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
    int outputs = 0;
    int groups  = 0;
    number("outputs", 0, dmx::kAllOutputs, 1, outputs, "outputs: 0..255");
    if (const cJSON* list = field("groups"); cJSON_IsArray(list)) {
        for (const cJSON* it = list->child; it; it = it->next)
            if (const int g = listed_group(it); g >= 0)
                groups |= 1 << g;
            else
                refuse("groups: no such group");
    } else {
        number("groups", 0, (1u << config::kMaxGroups) - 1, 1, groups, "groups: 0..65535");
    }
    c.nowhere = (field("outputs") || field("groups")) && !outputs && !groups;
    if (c.nowhere) refuse("outputs, groups: one at least, or neither for everywhere");
    c.on = dmx::Targets{ static_cast<uint8_t>(outputs), static_cast<uint32_t>(groups) };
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
    number("hold", 1, 65535, 1, c.hold, "hold: 1..65535");  // 0: dmx::kHoldBox
    number("release", 1, 65535, 1, c.release, "release: 1..65535");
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

void run_hold(const ShowCommand& c) {
    dmx::Hold h;
    h.id          = static_cast<uint16_t>(c.hold);
    h.on          = c.on;
    h.scene       = static_cast<int8_t>(c.scene_index);
    h.edit        = c.set;
    h.strobe_hz10 = static_cast<uint8_t>(c.strobe_hz10 > 0 ? c.strobe_hz10 : 0);
    h.dark        = c.blackout == ShowCommand::kOn;
    dmx::hold(h);
}

void run_levels(const ShowCommand& c) {
    const bool all     = c.on.everywhere();
    const uint8_t outs = all ? dmx::kAllOutputs : c.on.outputs;
    if (c.master >= 0) {
        const auto level = static_cast<uint16_t>(c.master);
        if (all)
            dmx::grand_set(level);
        else
            dmx::master_set(outs, level);
        dmx::group_master_set(c.on.groups, level);
    }
    if (c.blackout == ShowCommand::kToggle) {
        // Dark when anything there is lit.
        const bool dark = (dmx::blackout_local() & outs) != outs ||
                          (dmx::group_blackout_local() & c.on.groups) != c.on.groups;
        dmx::blackout_set(outs, dark);
        dmx::group_blackout_set(c.on.groups, dark);
    } else if (c.blackout != ShowCommand::kLeave) {
        dmx::blackout_set(outs, c.blackout == ShowCommand::kOn);
        dmx::group_blackout_set(c.on.groups, c.blackout == ShowCommand::kOn);
    }
    if (c.strobe_hz10 >= 0) {
        dmx::strobe_set(outs, static_cast<uint8_t>(c.strobe_hz10));
        dmx::group_strobe_set(c.on.groups, static_cast<uint8_t>(c.strobe_hz10));
    }
}

// What it does at the places it names.
void run_there(const ShowCommand& c) {
    const int32_t fade = c.now ? 0 : dmx::kDefaultFade;
    if (c.clear) dmx::live_clear(c.on);
    if (c.hold >= 0) return run_hold(c);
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
    if (c.release >= 0) dmx::hold_release(static_cast<uint16_t>(c.release));
    if (c.within) dmx::outline_set(c.outline);
    if (!c.nowhere) run_there(c);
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
