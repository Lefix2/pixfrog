// The MIDI map: what a controller's pads and faders, and the computer's keys,
// do on the Live screen (config::MidiMap).

#include "web_internal.h"

namespace pixfrog::web::impl {

// A list of "<control> <action>", one JSON node each. The control, with the MIDI
// channel from 0:
//   note:<channel>:<n>  cc:<channel>:<n>  bend:<channel>  apc:<n>  key:<usage>
// The action is its name on the Live screen, what it acts on if anything, and where
// if it is not where the screen points — @all, or @g<n> for a group:
//   scene:3  palette:own  palette:4@g0  effect:-1  trigger:2  level@all  pick@g1
//   wave:sin  mode:chain  across:sweep  layer_level:1  speed  beat  none ...

static constexpr const char* kFrom[] = { "note", "cc", "bend", "apc", "key" };
static_assert(sizeof(kFrom) / sizeof(kFrom[0]) == static_cast<size_t>(config::MidiFrom::Count),
              "one name per kind of control");
static constexpr const char* kDo[] = {
    "none",   "scene",  "palette", "effect", "trigger",     "level",   "pick",        "dark",
    "wave",   "mode",   "across",  "layer",  "layer_level", "speed",   "param",       "rate",
    "spread", "width",  "attack",  "decay",  "block",       "groups",  "wings",       "turn",
    "x",      "y",      "bpm",     "strobe", "fade",        "reverse", "phaser_only", "beat",
    "half",   "double", "freeze",  "clear",  "stop",
};
static_assert(sizeof(kDo) / sizeof(kDo[0]) == static_cast<size_t>(config::MidiDo::Count),
              "one name per action");

// The names of what one of a few acts on; nullptr when it goes by a number.
static const char* arg_id(config::MidiDo d, uint8_t arg) {
    switch (d) {
    case config::MidiDo::Wave: return config::phaser_wave_id(arg);
    case config::MidiDo::Mode: return config::fixture_mode_id(arg);
    case config::MidiDo::Across: return config::across_id(arg);
    default: return nullptr;
    }
}

static void action_text(const config::MidiLink& l, char* out, size_t cap) {
    const auto d = static_cast<config::MidiDo>(l.does);
    char arg[16] = "", at[8] = "";
    if (l.arg == config::kMidiOwn)
        std::snprintf(arg, sizeof(arg), ":own");
    else if (const char* id = config::midi_args(d) ? arg_id(d, l.arg) : nullptr)
        std::snprintf(arg, sizeof(arg), ":%s", id);
    else if (config::midi_args(d))
        std::snprintf(arg, sizeof(arg), ":%d",
                      d == config::MidiDo::Effect ? config::effect_number(l.arg) : l.arg);
    if (l.at == 1)
        std::snprintf(at, sizeof(at), "@all");
    else if (l.at)
        std::snprintf(at, sizeof(at), "@g%d", l.at - 2);
    std::snprintf(out, cap, "%s%s%s", kDo[l.does], arg, at);
}

cJSON* build_midi_json() {
    cJSON* arr = cJSON_CreateArray();
    config::ScopedLock lock;
    const config::MidiMap& m = config::get_midi();
    for (size_t i = 0; i < m.count; ++i) {
        const config::MidiLink& l = m.links[i];
        const uint8_t from        = l.from >> 4;
        char on[16], act[40], text[64];
        if (from == static_cast<uint8_t>(config::MidiFrom::Bend))
            std::snprintf(on, sizeof(on), "%d", l.from & 0x0F);
        else if (from < static_cast<uint8_t>(config::MidiFrom::Bend))
            std::snprintf(on, sizeof(on), "%d:%d", l.from & 0x0F, l.number);
        else
            std::snprintf(on, sizeof(on), "%d", l.number);
        action_text(l, act, sizeof(act));
        std::snprintf(text, sizeof(text), "%s:%s %s", kFrom[from], on, act);
        cJSON_AddItemToArray(arr, cJSON_CreateString(text));
    }
    return arr;
}

// A number at `p`, moved past it.
static bool take_digits(const char*& p, unsigned max, uint8_t& out) {
    if (!std::isdigit(static_cast<unsigned char>(*p))) return false;
    unsigned v = 0;
    for (; std::isdigit(static_cast<unsigned char>(*p)) && v <= max; ++p)
        v = v * 10 + static_cast<unsigned>(*p - '0');
    out = static_cast<uint8_t>(v);
    return v <= max;
}
static bool take_number(const char*& p, unsigned max, uint8_t& out) {  // ":<number>"
    return *p == ':' && take_digits(++p, max, out);
}

static bool parse_control(const char*& p, config::MidiLink& l) {
    for (uint8_t f = 0; f < static_cast<uint8_t>(config::MidiFrom::Count); ++f) {
        const size_t n = std::strlen(kFrom[f]);
        if (std::strncmp(p, kFrom[f], n) != 0 || p[n] != ':') continue;
        p               += n;
        const auto bend  = static_cast<uint8_t>(config::MidiFrom::Bend);
        uint8_t channel  = 0;
        if (f <= bend && !take_number(p, 15, channel)) return false;
        if (f != bend && !take_number(p, 127, l.number)) return false;
        l.from = static_cast<uint8_t>(f << 4 | channel);
        return true;
    }
    return false;
}

// The action `p` is, all of it.
static bool parse_action(const char* p, config::MidiLink& l) {
    const size_t name = std::strcspn(p, ":@");
    uint8_t does      = 0;
    while (does < static_cast<uint8_t>(config::MidiDo::Count) &&
           (std::strlen(kDo[does]) != name || std::strncmp(p, kDo[does], name) != 0))
        ++does;
    if (does == static_cast<uint8_t>(config::MidiDo::Count)) return false;
    l.does        = does;
    const auto d  = static_cast<config::MidiDo>(does);
    p            += name;
    if (*p == ':') {
        const size_t n = std::strcspn(++p, "@");
        const auto is  = [&](const char* id) {
            return id && std::strlen(id) == n && std::strncmp(p, id, n) == 0;
        };
        const uint8_t args = config::midi_args(d);
        char* end          = nullptr;
        const long v       = std::strtol(p, &end, 10);
        uint8_t k          = 0;
        while (k < args && !is(arg_id(d, k)))
            ++k;
        if (k < args)
            l.arg = k;
        else if (is("own"))
            l.arg = config::kMidiOwn;
        else if (n && end == p + n && v >= (d == config::MidiDo::Effect ? -3 : 0) && v < args &&
                 !arg_id(d, 0))
            l.arg = config::effect_of_number(static_cast<int>(v));
        else
            return false;
        p += n;
    } else if (config::midi_args(d)) {
        return false;
    }
    if (*p == '@') {
        uint8_t group = 0;
        if (std::strcmp(p, "@all") == 0) {
            l.at = 1;
            return config::midi_link_valid(l);
        }
        if (p[1] != 'g' || !take_digits(p += 2, config::kMaxGroups - 1, group)) return false;
        l.at = static_cast<uint8_t>(group + 2);
    }
    return *p == '\0' && config::midi_link_valid(l);
}

// Shared by POST /api/midi and the restore. All or nothing.
bool set_midi_json(const cJSON* j, const char** why) {
    config::MidiMap m{};
    if (!cJSON_IsArray(j)) {
        *why = "midi: a list of '<control> <action>'";
        return false;
    }
    for (const cJSON* ji = j->child; ji; ji = ji->next) {
        config::MidiLink l{};
        const char* p = cJSON_IsString(ji) ? ji->valuestring : "";
        if (!parse_control(p, l) || *p != ' ' || !parse_action(p + 1, l)) {
            *why = "midi: like 'note:0:36 trigger:0' or 'cc:0:7 level@all'";
            return false;
        }
        if (!config::midi_add(m, l)) {
            *why = "midi: at most 128, each control once";
            return false;
        }
    }
    config::set_midi(m);
    return true;
}

// ── POST /api/midi ──────────────────────────────────────────────────────────
// {"midi": [...]} replaces the whole map.
esp_err_t handle_post_midi(httpd_req_t* req) {
    return post_list(req, "midi", set_midi_json, build_midi_json);
}

}  // namespace pixfrog::web::impl
