// What the OSC addresses do: each is one of the live controls of dmx_manager.h,
// asked for as By::Osc.
//
//   /pixfrog/<command> …                         everywhere
//   /pixfrog/group/<1..16 or name>/<command> …   a group, or several by a pattern
//   /pixfrog/all/<command> …                     what the groups have not of their own
//   /pixfrog/layer/<1..4>/…                      the same on a layer, the first otherwise
//   /pixfrog/trigger/<1..32 or name>             1 down, 0 up
//
// Lists count from 1 as the pages do, 0 being none; a name does as well as a
// number. An integer is the value itself, a float a share of its range (0 to 1)
// — except where the value has a unit: BPM, Hz, seconds. A command that needs no
// value is a button: without one it acts, on 0 — the release — it does not.

#include "osc.h"
#include "osc_parser.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "esp_log.h"
#include "esp_timer.h"

#include "config_store.h"
#include "dmx_manager.h"
#include "fseq_player.h"

namespace pixfrog::osc {

namespace {

constexpr const char* TAG = "OSC";

using parser::Arg;
using parser::Message;
using parser::same_name;
using std::string_view;

std::atomic<uint32_t> g_messages{ 0 };
std::atomic<uint32_t> g_refused{ 0 };

// ── Values ───────────────────────────────────────────────────────────────────

int round_to(float v, int lo, int hi) {
    if (!(v > static_cast<float>(lo))) return lo;
    return v >= static_cast<float>(hi) ? hi : static_cast<int>(std::lround(v));
}

// An integer as it is, a float as a share of `max`.
int scaled(const Arg& a, int max) {
    return round_to(a.kind == Arg::Int ? a.number : a.number * static_cast<float>(max), 0, max);
}

const Arg* first(const Message& m) {
    return m.num_args ? &m.args[0] : nullptr;
}
bool says(const Arg* a, const char* word) {
    return a && a->kind == Arg::Text && same_name(a->text, word);
}
// "off", or OSC's nil: back to the scene's own.
bool released(const Arg* a) {
    return a && (a->kind == Arg::Nil || says(a, "off"));
}
bool pressed(const Message& m) {
    const Arg* a = first(m);
    return !a || !a->is_number() || a->number != 0;
}

// The number a part of an address is, all of it; false when it is none.
bool number_of(string_view s, float& out) {
    char text[16];
    if (s.empty() || s.size() >= sizeof(text)) return false;
    std::memcpy(text, s.data(), s.size());
    text[s.size()] = '\0';
    char* end      = nullptr;
    out            = std::strtof(text, &end);
    return *end == '\0' && std::isfinite(out);
}

// ── Lists ────────────────────────────────────────────────────────────────────

constexpr int kNone    = -1;  // number 0
constexpr int kUnknown = -2;

// Where the item is that a number or a name asks for.
template <typename NameAt> int listed(string_view asked, size_t count, NameAt name_at) {
    if (float n = 0; number_of(asked, n))
        return n >= 0 && n <= static_cast<float>(count) ? static_cast<int>(n) - 1 : kUnknown;
    char name[32];
    for (size_t i = 0; i < count; ++i)
        if (name_at(i, name) && same_name(asked, name)) return static_cast<int>(i);
    return kUnknown;
}
template <typename NameAt> int listed(const Arg& a, size_t count, NameAt name_at) {
    if (released(&a)) return kNone;
    if (a.kind == Arg::Text) return listed(string_view(a.text), count, name_at);
    if (!a.is_number() || a.number < 0 || a.number > static_cast<float>(count)) return kUnknown;
    return static_cast<int>(std::lround(a.number)) - 1;
}

template <size_t N> bool copy_name(char (&to)[N], const char* name) {
    return std::snprintf(to, N, "%s", name) > 0;
}
using Name = char (&)[32];

template <typename Asked> int scene_of(const Asked& asked) {
    return listed(asked, config::num_scenes(), [](size_t i, Name to) {
        config::Scene s;
        return config::copy_scene(i, s) && copy_name(to, s.name);
    });
}
int effect_of(const Arg& a) {
    return listed(a, config::num_effects(), [](size_t i, Name to) {
        config::Effect e;
        return config::copy_effect(i, e) && copy_name(to, e.name);
    });
}
int trigger_of(string_view asked) {
    return listed(asked, config::num_triggers(), [](size_t i, Name to) {
        config::Trigger t;
        return config::copy_trigger(i, t) && copy_name(to, t.name);
    });
}
int palette_of(const Arg& a) {
    return listed(a, config::num_palettes(),
                  [](size_t i, Name to) { return copy_name(to, config::get_palette(i).name); });
}

// ── Commands ─────────────────────────────────────────────────────────────────
// Each: false when it does not know what it is asked.

struct Command {
    dmx::Targets on;
    string_view what, sub, last;  // the command, and up to two parts after it
    const Message& m;
};

bool run_scene(const Command& c) {
    const auto stop  = [&] { dmx::scene_stop_at(c.on, dmx::kDefaultFade, dmx::By::Osc); };
    const auto start = [&](int scene) {
        dmx::scene_start_at(static_cast<uint8_t>(scene), c.on, dmx::kDefaultFade, {}, dmx::By::Osc);
    };
    config::ScopedLock lock;  // the list stays what it is from the name to the scene
    if (same_name(c.sub, "stop")) {
        if (pressed(c.m)) stop();
        return true;
    }
    if (!c.sub.empty()) {
        const int scene = scene_of(c.sub);
        if (scene < 0) return false;
        if (pressed(c.m)) start(scene);
        return true;
    }
    const Arg* a = first(c.m);
    if (!a) return false;
    const int scene = scene_of(*a);
    if (scene == kUnknown) return false;
    if (scene == kNone)
        stop();
    else
        start(scene);
    return true;
}

bool hex_colour(string_view s, uint8_t (&rgb)[3]) {
    if (!s.empty() && s[0] == '#') s.remove_prefix(1);
    if (s.size() != 6) return false;
    uint32_t v = 0;
    for (const char c : s) {
        const int d = c >= '0' && c <= '9' ? c - '0'
                    : c >= 'a' && c <= 'f' ? c - 'a' + 10
                    : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                           : -1;
        if (d < 0) return false;
        v = v << 4 | static_cast<uint32_t>(d);
    }
    for (size_t j = 0; j < 3; ++j)
        rgb[j] = static_cast<uint8_t>(v >> (16 - 8 * j));
    return true;
}
// A colour in one argument.
bool whole_colour(const Arg& a, uint8_t (&rgb)[3]) {
    if (a.kind == Arg::Text) return hex_colour(a.text, rgb);
    if (a.kind != Arg::Colour) return false;
    std::memcpy(rgb, a.rgb, sizeof(rgb));
    return true;
}

// The component a part of an address names; -1 = none.
int component_of(string_view s) {
    static constexpr const char* kNames[][3] = { { "r", "g", "b" }, { "red", "green", "blue" } };
    for (const auto& names : kNames)
        for (int j = 0; j < 3; ++j)
            if (same_name(s, names[j])) return j;
    return -1;
}

// One colour of the look, or one component of it.
bool run_colour(const Command& c) {
    dmx::OverrideEdit e;
    for (size_t k = 0; k < config::kSceneColorsMax; ++k) {
        const char name = static_cast<char>('1' + k);
        if (parser::fits(c.sub, { &name, 1 })) e.slots |= static_cast<uint8_t>(1u << k);
    }
    const Arg* a = first(c.m);
    if (!e.slots || !a) return false;
    int16_t v[3] = { -1, -1, -1 };
    if (!c.last.empty()) {
        const int j = component_of(c.last);
        if (j < 0 || !a->is_number()) return false;
        v[0] = v[1] = v[2] = dmx::kKeepComponent;
        v[j]               = static_cast<int16_t>(scaled(*a, 255));
    } else if (uint8_t rgb[3]; whole_colour(*a, rgb)) {
        for (size_t j = 0; j < 3; ++j)
            v[j] = rgb[j];
    } else if (!released(a)) {
        if (c.m.num_args < 3) return false;
        for (size_t j = 0; j < 3; ++j) {
            if (!c.m.args[j].is_number()) return false;
            v[j] = static_cast<int16_t>(scaled(c.m.args[j], 255));
        }
    }
    for (auto& to : e.to.color)
        std::memcpy(to, v, sizeof(to));
    dmx::live_ride(c.on, e, 0, dmx::By::Osc);  // it follows the hand
    return true;
}

// The colours of the look, all of them.
bool run_colours(const Command& c) {
    dmx::OverrideEdit e;
    e.colors       = true;
    const size_t n = c.m.num_args;
    if (n == 0 || n > config::kSceneColorsMax) return false;
    if (!released(first(c.m))) {
        for (size_t k = 0; k < config::kSceneColorsMax; ++k) {
            uint8_t rgb[3];
            if (!whole_colour(c.m.args[k % n], rgb)) return false;
            for (size_t j = 0; j < 3; ++j)
                e.to.color[k][j] = rgb[j];
        }
        e.to.num_colors = static_cast<int16_t>(n);
    }
    dmx::live_ride(c.on, e, 0, dmx::By::Osc);
    return true;
}

// A field of the look, by the name the web API gives it.
bool run_field(const Command& c, size_t n) {
    const auto& f = dmx::kOverrideFields[n];
    const Arg* a  = first(c.m);
    if (!a || !c.sub.empty()) return false;
    const auto ride = [&](int v) {
        dmx::live_ride(c.on, dmx::edit_of(f.at, v), dmx::kDefaultFade, dmx::By::Osc);
        return true;
    };
    if (released(a)) return ride(-1);
    if (f.at == &dmx::EffectOverride::bank || f.at == &dmx::EffectOverride::palette) {
        config::ScopedLock lock;
        if (f.at == &dmx::EffectOverride::bank && says(a, "solid"))
            return ride(config::kSteadyEffect);
        if (f.at == &dmx::EffectOverride::bank && says(a, "black"))
            return ride(config::kBlackEffect);
        const int at = f.at == &dmx::EffectOverride::bank ? effect_of(*a) : palette_of(*a);
        return at != kUnknown && ride(at);
    }
    if (a->kind == Arg::Text) {
        for (int v = 0; f.name && v <= f.max; ++v)
            if (same_name(a->text, f.name(static_cast<uint8_t>(v)))) return ride(v);
        return false;
    }
    if (!a->is_number()) return false;
    int v = scaled(*a, f.max);
    // A tempo of 0 is "as stored": at the bottom of a fader, the slowest.
    if (f.at == &dmx::EffectOverride::speed && v == 0) v = a->kind == Arg::Int ? -1 : 1;
    return ride(v);
}

bool run_master(const Command& c) {
    const Arg* a = first(c.m);
    if (!a || !a->is_number()) return false;
    const float share = a->kind == Arg::Int ? a->number / 100.f : a->number;
    const auto level  = static_cast<uint16_t>(
        round_to(share * static_cast<float>(dmx::kMasterFull), 0, dmx::kMasterFull));
    if (c.on.everything()) dmx::grand_set(level);
    dmx::group_master_set(c.on.groups(), level);
    return true;
}

bool run_blackout(const Command& c) {
    const uint32_t groups = c.on.groups();
    bool dark             = pressed(c.m) && !released(first(c.m));
    if (says(first(c.m), "toggle"))  // dark when anything there is lit
        dark = (c.on.everything() && !dmx::blackout_local()) ||
               (dmx::group_blackout_local() & groups) != groups;
    if (c.on.everything()) dmx::blackout_set(dark);
    dmx::group_blackout_set(groups, dark);
    return true;
}

bool run_strobe(const Command& c) {
    const Arg* a = first(c.m);
    if (!a || !(a->is_number() || released(a))) return false;
    const auto hz10 = static_cast<uint8_t>(round_to(a->number * 10.f, 0, 250));
    if (c.on.everything()) dmx::strobe_set(hz10);
    dmx::group_strobe_set(c.on.groups(), hz10);
    return true;
}

// ── Of a layer ───────────────────────────────────────────────────────────────

bool run_level(const Command& c) {
    const Arg* a = first(c.m);
    if (!a || !a->is_number()) return false;
    const float share = a->kind == Arg::Int ? a->number / 100.f : a->number;
    dmx::layer_level_set(static_cast<size_t>(c.on.layer),
                         static_cast<uint8_t>(round_to(share * 255.f, 0, 255)));
    return true;
}

bool run_blend(const Command& c) {
    for (uint8_t b = 0; b < config::kBlendCount; ++b)
        if (says(first(c.m), config::blend_id(b)))
            return dmx::layer_blend_set(static_cast<size_t>(c.on.layer), b), true;
    return false;
}

bool run_release(const Command& c) {
    if (pressed(c.m)) dmx::live_clear(c.on);
    return true;
}

// ── Of the whole box ─────────────────────────────────────────────────────────

// Down on 1 until its 0, as a button of a control surface says both. A message
// without a value is a press of a button that says nothing when it comes up: on,
// then off.
bool run_trigger(const Command& c) {
    config::ScopedLock lock;
    const int i = trigger_of(c.sub);
    if (i < 0) return false;
    const auto at = static_cast<uint8_t>(i);
    if (!first(c.m) && ((dmx::triggers_on() >> i) & 1))
        dmx::trigger_release(at, true);
    else if (pressed(c.m))
        dmx::trigger_press(at, true);
    else
        dmx::trigger_release(at);
    return true;
}

void set_bpm(float bpm) {
    dmx::tempo_set(static_cast<uint16_t>(round_to(bpm * 10.f, 0, dmx::kTempoMax)));
}

// The BPM, or a share of a range the address names: "/bpm/20/500" 0.2.
bool run_bpm(const Command& c) {
    const Arg* a = first(c.m);
    if (!a || !a->is_number()) return false;
    if (c.sub.empty()) {
        set_bpm(a->number);
        return true;
    }
    float low = 0, high = 0;
    if (!number_of(c.sub, low) || !number_of(c.last, high)) return false;
    set_bpm(low + a->number * (high - low));
    return true;
}

bool run_beat(const Command& c) {
    if (pressed(c.m)) dmx::tempo_beat();
    return true;
}

// The mean of the last taps, from the second on; a pause starts over.
bool run_tap(const Command& c) {
    constexpr int64_t kPauseUs = 2'000'000;  // slower than 30 BPM is nobody's tempo
    constexpr int64_t kSameUs  = 100'000;    // the button bounces, or two boxes send it
    constexpr size_t kTaps     = 8;
    static int64_t at[kTaps];
    static size_t n = 0;
    if (!pressed(c.m)) return true;
    const int64_t now = esp_timer_get_time();
    if (n && now - at[n - 1] < kSameUs) return true;
    if (n && now - at[n - 1] > kPauseUs) n = 0;
    if (n == kTaps) std::memmove(at, at + 1, --n * sizeof(at[0]));
    at[n++] = now;
    if (n > 1) set_bpm(60e6f * static_cast<float>(n - 1) / static_cast<float>(now - at[0]));
    dmx::tempo_beat();
    return true;
}

bool run_freeze(const Command& c) {
    dmx::freeze_set(says(first(c.m), "toggle") ? !dmx::frozen()
                                               : pressed(c.m) && !released(first(c.m)));
    return true;
}

bool run_fade(const Command& c) {
    const Arg* a = first(c.m);
    if (!a || !(a->is_number() || released(a))) return false;
    dmx::fade_set(released(a) ? -1 : round_to(a->number * 1000.f, 0, config::kMaxSceneFadeMs));
    return true;
}

// "/fseq/play" "intro.fseq", or its name in the address of a button.
bool run_fseq(const Command& c) {
    const bool loop = same_name(c.sub, "loop");
    if (loop || same_name(c.sub, "play")) {
        char file[fseq::kMaxNameLen];
        const Arg* a = first(c.m);
        if (!c.last.empty() && !pressed(c.m)) return true;
        if (c.last.empty() && !(a && a->kind == Arg::Text)) return false;
        const string_view name = c.last.empty() ? string_view(a->text) : c.last;
        const bool bare        = name.find('.') == name.npos;
        const int n = std::snprintf(file, sizeof(file), "%.*s%s", static_cast<int>(name.size()),
                                    name.data(), bare ? ".fseq" : "");
        return n > 0 && static_cast<size_t>(n) < sizeof(file) && fseq::start(file, loop);
    }
    if (same_name(c.sub, "playlist")) return !pressed(c.m) || fseq::start_playlist();
    if (!same_name(c.sub, "stop")) return false;
    if (pressed(c.m)) fseq::stop();
    return true;
}

// Where a command can be asked.
enum Where : uint8_t {
    kBox,      // of the whole box
    kPlace,    // of everything or a group
    kLook,     // of a place, on a layer
    kOnLayer,  // of a layer as a whole
};
struct Verb {
    const char* name;
    bool (*run)(const Command&);
    Where where;
    size_t most;  // parts after its name
};
constexpr Verb kVerbs[] = {
    { "scene", run_scene, kLook, 1 },    { "color", run_colour, kLook, 2 },
    { "colors", run_colours, kLook, 0 }, { "release", run_release, kLook, 0 },
    { "master", run_master, kPlace, 0 }, { "blackout", run_blackout, kPlace, 0 },
    { "strobe", run_strobe, kPlace, 0 }, { "level", run_level, kOnLayer, 0 },
    { "blend", run_blend, kOnLayer, 0 }, { "trigger", run_trigger, kBox, 1 },
    { "bpm", run_bpm, kBox, 2 },         { "beat", run_beat, kBox, 0 },
    { "tap", run_tap, kBox, 0 },         { "freeze", run_freeze, kBox, 0 },
    { "fade", run_fade, kBox, 0 },       { "fseq", run_fseq, kBox, 2 },
};
bool fits(Where where, const dmx::Targets& on) {
    if (where == kOnLayer) return on.layer >= 0 && on.everywhere();
    return where == kLook || (on.layer < 0 && (where == kPlace || on.everywhere()));
}

// The groups `pattern` names, by number or by name.
uint32_t groups_of(string_view pattern) {
    uint32_t groups  = 0;
    const auto& bank = config::get_groups();
    for (size_t g = 0; g < bank.count; ++g) {
        char number[4];
        const int n = std::snprintf(number, sizeof(number), "%u", static_cast<unsigned>(g + 1));
        if (parser::fits(pattern, { number, static_cast<size_t>(n) }) ||
            parser::fits(pattern, bank.groups[g].name))
            groups |= 1u << g;
    }
    return groups;
}

bool run(const Message& m) {
    const parser::Path path = parser::split(m.address);
    size_t at               = 0;
    const auto next         = [&] { return at < path.count ? path.part[at++] : string_view{}; };
    if (path.count > parser::Path::kMost || !same_name(next(), "pixfrog")) return false;
    Command c{ {}, next(), {}, {}, m };
    if (same_name(c.what, "layer")) {
        float n = 0;
        if (!number_of(next(), n) || n < 1 || n > static_cast<float>(config::kLayers)) return false;
        c.on.layer = static_cast<int8_t>(n - 1);
        c.what     = next();
    }
    if (same_name(c.what, "all")) {
        c.on.rows = 1;
        c.what    = next();
    } else if (same_name(c.what, "group")) {
        c.on.rows = dmx::on_groups(groups_of(next())).rows;
        if (c.on.everywhere()) return false;
        c.what = next();
    }
    const size_t after = path.count - at;
    c.sub              = next();
    c.last             = next();
    for (const Verb& v : kVerbs)
        if (same_name(c.what, v.name)) return after <= v.most && fits(v.where, c.on) && v.run(c);
    for (size_t n = 0; n < dmx::kNumOverrideFields; ++n)
        if (same_name(c.what, dmx::kOverrideFields[n].id)) return after == 0 && run_field(c, n);
    return false;
}

}  // namespace

void receive(const uint8_t* packet, size_t len) {
    static int64_t told_at = 0;
    const char* unknown    = "no OSC";
    uint32_t done          = 0;
    const uint32_t refused = parser::each_message(packet, len, [&](const Message& m) {
        if (run(m)) return ++done, true;
        unknown = m.address;
        return false;
    });
    g_messages.fetch_add(done, std::memory_order_relaxed);
    if (!refused) return;
    g_refused.fetch_add(refused, std::memory_order_relaxed);
    // For whoever sets it up: once a second, as a fader sends a hundred.
    const int64_t now = esp_timer_get_time();
    if (told_at && now - told_at < 1'000'000) return;
    told_at = now;
    ESP_LOGW(TAG, "refused: %.80s", unknown);
}

Counts counts() {
    return { g_messages.load(std::memory_order_relaxed),
             g_refused.load(std::memory_order_relaxed) };
}

}  // namespace pixfrog::osc
