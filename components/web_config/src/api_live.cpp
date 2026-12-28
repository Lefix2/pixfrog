// /api/show: what plays, the masters and the live controls — the one command
// behind the Live screen, a MIDI controller's pads and the dashboard's faders.

#include "web_internal.h"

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
    cJSON_AddStringToObject(js, "control",
                            !config::get_control().enabled ? "off"
                            : dmx::control_live()          ? "live"
                                                           : "idle");

    // What plays: per output, and on groups ([[scene, group], …], the bars they
    // own). -1 = the live input, -2 = a look of the live controls'.
    list("scenes", kOuts, [](size_t o) { return dmx::scene_on_output(o); });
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
    return js;
}

// ── What it is told ──────────────────────────────────────────────────────────
// {"outputs":3,"groups":1}      where: bit masks; neither = everywhere
//  "scene": n | null            play it there | stop what plays there
//  "set": {"palette":2,…}       ride the look there: the fields of
//                               dmx::kOverrideFields and "colors" (1 to 4),
//                               null = back to the scene's own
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
// All of them optional, in that order, all or nothing.

namespace {

struct ShowCommand {
    dmx::Targets on;
    bool scene = false, clear = false, now = false, beat = false;
    int scene_index = -1;  // -1 = stop
    dmx::OverrideEdit set;
    int hold = -1, release = -1;
    int master                                                    = -1;
    enum Switch : uint8_t { kLeave, kOff, kOn, kToggle } blackout = kLeave, freeze = kLeave;
    int strobe_hz10 = -1;
    int bpm10       = -1;
    bool fade       = false;
    int fade_ms     = -1;
};

bool number_in(const cJSON* j, double lo, double hi) {
    return cJSON_IsNumber(j) && j->valuedouble >= lo && j->valuedouble <= hi;
}

const char* parse_set(const cJSON* js, dmx::OverrideEdit& e) {
    if (!cJSON_IsObject(js)) return "set: an object";
    for (const cJSON* it = js->child; it; it = it->next) {
        if (std::strcmp(it->string, "colors") == 0) {
            e.colors = true;
            if (cJSON_IsNull(it)) continue;
            uint8_t rgb[config::kSceneColorsMax][3];
            const int n = parse_colors_json(js, rgb);
            if (!n) return "set colors: 1 to 4 \"#rrggbb\", or null";
            e.to.num_colors = static_cast<int16_t>(n);
            for (size_t k = 0; k < config::kSceneColorsMax; ++k)
                for (size_t j = 0; j < 3; ++j)
                    e.to.color[k][j] = rgb[k % static_cast<size_t>(n)][j];
            continue;
        }
        size_t n = 0;
        while (n < dmx::kNumOverrideFields &&
               std::strcmp(it->string, dmx::kOverrideFields[n].id) != 0)
            ++n;
        if (n == dmx::kNumOverrideFields) return "set: no such field";
        const auto& f = dmx::kOverrideFields[n];
        int v         = -1;
        if (cJSON_IsNull(it)) {
        } else if (f.name) {
            for (int k = 0; cJSON_IsString(it) && k <= f.max && v < 0; ++k)
                if (std::strcmp(it->valuestring, f.name(static_cast<uint8_t>(k))) == 0) v = k;
            if (v < 0) return "set: no such wave or mode";
        } else if (f.max == 1 && cJSON_IsBool(it)) {
            v = cJSON_IsTrue(it);
        } else if (f.at == &dmx::EffectOverride::bank) {
            if (!number_in(it, -1, static_cast<double>(config::num_effects()) - 1))
                return "set effect: an index in the effect bank, or -1 (the colours alone)";
            v = it->valueint < 0 ? config::kSteadyEffect : it->valueint;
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
    }
    return nullptr;
}

const char* parse_show(const cJSON* j, ShowCommand& c) {
    using Switch      = ShowCommand::Switch;
    const char* why   = nullptr;
    const auto field  = [&](const char* key) { return cJSON_GetObjectItemCaseSensitive(j, key); };
    const auto number = [&](const char* key, double lo, double hi, double unit, int& out,
                            const char* refused) {
        const cJSON* it = field(key);
        if (!it) return;
        if (number_in(it, lo, hi))
            out = static_cast<int>(it->valuedouble * unit + 0.5);
        else if (!why)
            why = refused;
    };
    const auto onoff = [&](const char* key, Switch& out, const char* refused) {
        const cJSON* it = field(key);
        if (!it) return;
        if (cJSON_IsBool(it))
            out = cJSON_IsTrue(it) ? ShowCommand::kOn : ShowCommand::kOff;
        else if (cJSON_IsString(it) && std::strcmp(it->valuestring, "toggle") == 0)
            out = ShowCommand::kToggle;
        else if (!why)
            why = refused;
    };
    int outputs = 0;
    int groups  = 0;
    number("outputs", 0, dmx::kAllOutputs, 1, outputs, "outputs: 0..255");
    number("groups", 0, (1u << config::kMaxGroups) - 1, 1, groups, "groups: 0..65535");
    if ((field("outputs") || field("groups")) && !outputs && !groups && !why)
        why = "outputs, groups: one at least, or neither for everywhere";
    c.on = dmx::Targets{ static_cast<uint8_t>(outputs), static_cast<uint32_t>(groups) };
    if (const cJSON* it = field("scene")) {
        c.scene = true;
        if (!cJSON_IsNull(it))
            number("scene", 0, static_cast<double>(config::num_scenes()) - 1, 1, c.scene_index,
                   "scene: an index in the scene list, or null");
    }
    if (const cJSON* it = field("set"); it && !why) why = parse_set(it, c.set);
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
    if (const cJSON* it = field("fade_ms")) {
        c.fade = true;
        if (!cJSON_IsNull(it))
            number("fade_ms", 0, config::kMaxSceneFadeMs, 1, c.fade_ms, "fade_ms: 0..60000");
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

}  // namespace

const char* apply_show_json(const cJSON* j) {
    ShowCommand c;
    if (!cJSON_IsObject(j)) return "an object";
    if (const char* why = parse_show(j, c)) return why;

    // The time first: what follows fades over it.
    if (c.fade) dmx::fade_set(c.fade_ms);
    const int32_t fade = c.now ? 0 : dmx::kDefaultFade;
    if (c.release >= 0) dmx::hold_release(static_cast<uint16_t>(c.release));
    if (c.clear) dmx::live_clear(c.on);
    if (c.hold >= 0) {
        run_hold(c);
    } else {
        if (c.scene && c.scene_index >= 0)
            dmx::scene_start_at(static_cast<uint8_t>(c.scene_index), c.on, fade);
        else if (c.scene)
            dmx::scene_stop_at(c.on, fade);
        if (c.set.any()) dmx::live_ride(c.on, c.set, fade);
        run_levels(c);
    }
    if (c.bpm10 >= 0) dmx::tempo_set(static_cast<uint16_t>(c.bpm10));
    if (c.beat) dmx::tempo_beat();
    if (c.freeze != ShowCommand::kLeave)
        dmx::freeze_set(c.freeze == ShowCommand::kToggle ? !dmx::frozen()
                                                         : c.freeze == ShowCommand::kOn);
    return nullptr;
}

esp_err_t handle_post_show(httpd_req_t* req) {
    if (!require_auth(req)) return ESP_OK;
    char* buf = big_body_buffer();
    if (!buf) return send_err(req, 500, "out of memory");
    if (!read_body(req, buf, kBigBodyMax - 1)) return send_err(req, 400, "body too large or empty");
    cJSON* j = cJSON_Parse(buf);
    if (!j) return send_err(req, 400, "invalid JSON");
    const char* why = apply_show_json(j);
    cJSON_Delete(j);
    return why ? send_err(req, 400, why) : send_json(req, build_show_json());
}

}  // namespace pixfrog::web::impl
