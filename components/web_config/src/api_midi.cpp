// The MIDI map: what a controller's pads and faders, and the computer's keys,
// do on the Live screen (config::MidiMap).

#include "web_internal.h"

namespace pixfrog::web::impl {

// A list of "<control> <action>[ held]", one JSON node each. The control, with
// the MIDI channel from 0:
//   note:<channel>:<n>  cc:<channel>:<n>  bend:<channel>  apc:<n>  key:<usage>
// The action is its name on the Live screen, and what it acts on if anything:
//   scene:3  palette:own  effect:-1  level:all  pick:o2  dark:g0  bump:white
//   wave:sin  mode:chain  across:sweep  speed  beat  none ...

static constexpr const char* kFrom[] = { "note", "cc", "bend", "apc", "key" };
static_assert(sizeof(kFrom) / sizeof(kFrom[0]) == static_cast<size_t>(config::MidiFrom::Count),
              "one name per kind of control");
static constexpr const char* kDo[] = {
    "none",   "scene", "palette", "effect", "level",  "pick",    "dark",   "bump",  "wave",
    "mode",   "speed", "param",   "rate",   "spread", "width",   "attack", "decay", "block",
    "groups", "wings", "bpm",     "strobe", "fade",   "reverse", "beat",   "half",  "double",
    "freeze", "clear", "stop",    "flash",  "across", "turn",    "x",      "y",     "phaser_only",
};
static_assert(sizeof(kDo) / sizeof(kDo[0]) == static_cast<size_t>(config::MidiDo::Count),
              "one name per action");
static constexpr const char* kBumps[config::kMidiBumps] = { "white", "strobe", "dark" };

static const char* action_text(config::MidiDo d, uint8_t arg, char* out, size_t cap) {
    const char* id = kDo[static_cast<size_t>(d)];
    switch (d) {
    case config::MidiDo::Scene:
    case config::MidiDo::Palette:
    case config::MidiDo::Effect:
        if (arg == config::kMidiAll)
            std::snprintf(out, cap, "%s:own", id);
        else
            std::snprintf(out, cap, "%s:%d", id, arg == config::kSteadyEffect ? -1 : arg);
        return out;
    case config::MidiDo::Level:
    case config::MidiDo::Pick:
    case config::MidiDo::Dark:
        if (arg == config::kMidiAll)
            std::snprintf(out, cap, "%s:all", id);
        else if (arg < config::kNumChannels)
            std::snprintf(out, cap, "%s:o%d", id, arg);
        else
            std::snprintf(out, cap, "%s:g%d", id, arg - static_cast<int>(config::kNumChannels));
        return out;
    case config::MidiDo::Bump: std::snprintf(out, cap, "%s:%s", id, kBumps[arg]); return out;
    case config::MidiDo::Wave:
        std::snprintf(out, cap, "%s:%s", id, config::phaser_wave_id(arg));
        return out;
    case config::MidiDo::Mode:
        std::snprintf(out, cap, "%s:%s", id, config::fixture_mode_id(arg));
        return out;
    case config::MidiDo::Across:
        std::snprintf(out, cap, "%s:%s", id, config::across_id(arg));
        return out;
    default: return id;
    }
}

cJSON* build_midi_json() {
    cJSON* arr = cJSON_CreateArray();
    config::ScopedLock lock;
    const config::MidiMap& m = config::get_midi();
    for (size_t i = 0; i < m.count; ++i) {
        const config::MidiLink& l = m.links[i];
        const uint8_t from        = l.from >> 4;
        char on[16], act[24], text[48];
        if (from == static_cast<uint8_t>(config::MidiFrom::Bend))
            std::snprintf(on, sizeof(on), "%d", l.from & 0x0F);
        else if (from < static_cast<uint8_t>(config::MidiFrom::Bend))
            std::snprintf(on, sizeof(on), "%d:%d", l.from & 0x0F, l.number);
        else
            std::snprintf(on, sizeof(on), "%d", l.number);
        const auto d = static_cast<config::MidiDo>(l.does & ~config::kMidiHeld);
        std::snprintf(text, sizeof(text), "%s:%s %s%s", kFrom[from], on,
                      action_text(d, l.arg, act, sizeof(act)),
                      l.does & config::kMidiHeld ? " held" : "");
        cJSON_AddItemToArray(arr, cJSON_CreateString(text));
    }
    return arr;
}

// ":<number>" at `p`, moved past it.
static bool take_number(const char*& p, unsigned max, uint8_t& out) {
    if (*p != ':' || !std::isdigit(static_cast<unsigned char>(p[1]))) return false;
    unsigned v = 0;
    for (++p; std::isdigit(static_cast<unsigned char>(*p)) && v <= max; ++p)
        v = v * 10 + static_cast<unsigned>(*p - '0');
    out = static_cast<uint8_t>(v);
    return v <= max;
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

// The action whose text it is: at most a few dozen to compare with.
static bool parse_action(const char*& p, config::MidiLink& l) {
    const size_t n = std::strcspn(p, " "), name = std::strcspn(p, ": ");
    for (uint8_t d = 0; d < static_cast<uint8_t>(config::MidiDo::Count); ++d) {
        if (std::strlen(kDo[d]) != name || std::strncmp(p, kDo[d], name) != 0) continue;
        l.does = d;
        for (unsigned arg = 0; arg <= 0xFF; ++arg) {
            l.arg = static_cast<uint8_t>(arg);
            if (!config::midi_link_valid(l)) continue;
            char text[24];
            const char* t = action_text(static_cast<config::MidiDo>(d), l.arg, text, sizeof(text));
            if (std::strlen(t) != n || std::strncmp(p, t, n) != 0) continue;
            p += n;
            return true;
        }
        return false;
    }
    return false;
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
        bool ok       = parse_control(p, l) && *p == ' ' && parse_action(++p, l);
        if (ok && std::strcmp(p, " held") == 0)
            l.does |= config::kMidiHeld;
        else
            ok = ok && *p == '\0';
        if (!ok) {
            *why = "midi: like 'note:0:36 scene:3' or 'cc:0:7 level:all'";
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
