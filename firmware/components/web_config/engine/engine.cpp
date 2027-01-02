// The firmware's drawing engine for the web UI, as WebAssembly: the page
// previews an effect, or a whole scene on the rig without touching the LEDs,
// with the very code the box runs (dmx_logic.h), so the preview is the look.
// The box serves it (GET /engine.wasm); the online demo draws its simulated
// outputs with it too.
//
//     components/web_config/engine/build.sh      # em++ → engine.wasm, committed
//
// A C ABI over static buffers (no allocator, no libc beyond memcpy/memset):
// the page describes the rig, then what plays on it, then asks for frames.
// Everything is bounds-checked here, nothing trusts the caller. The page's
// side is Engine() in web_ui.html.
#include <cstdint>
#include <cstring>

#include "across_logic.h"
#include "config_store.h"
#include "dmx_logic.h"
#include "line_logic.h"
#include "stage_logic.h"

namespace {
using namespace pixfrog;
using dmx::logic::FxTime;

constexpr int kOutputs  = config::kNumChannels;
constexpr int kGroups   = config::kMaxGroups;
constexpr int kRows     = config::kRows;  // everything, then the groups
constexpr int kLayers   = config::kLayers;
constexpr size_t kUnits = kOutputs * config::kMaxFixtures;
constexpr int kOutputPx = led::kMaxPixelsPerChannel;

config::Effect g_effect{};  // the one being described, and drawn by pf_render
config::Across g_across{};  // how it crosses the stage
config::ChannelConfig g_output[kOutputs]{};
config::FixtureGroup g_group[kGroups]{};

struct Play {
    config::Effect effect;
    config::Across across;
    uint8_t row, run, layer, mode;
    uint32_t key;
};
Play g_play[kLayers * kRows]{};
int g_plays = 0;
config::SceneLayer g_layer[kLayers]{};
dmx::logic::FxClock g_clock[kLayers][kRows]{};
dmx::logic::FxClock g_run_clock{};

config::StageConfig g_plan{};
int16_t g_point[config::kStagePointsMax][2];
dmx::stage::Stage g_stage{};
bool g_stage_due = true;  // the rig or the plan changed since it was laid out
dmx::stage::Lines g_lines{};

line::Line g_line{};
line::Limits g_limits{};
float g_load[3];

char g_str[32];
uint8_t g_px[kOutputs][kOutputPx * 3];
uint8_t g_strip[kOutputs * kOutputPx * 3];
alignas(4) uint8_t g_out[2 + kOutputs * (4 + kOutputPx * 3)];

const config::ChannelConfig& output_of(size_t o) {
    return g_output[o];
}

uint8_t u8(int v) {
    return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v);
}
uint16_t u16(int v) {
    return static_cast<uint16_t>(v < 0 ? 0 : v > 0xFFFF ? 0xFFFF : v);
}
uint64_t ms(double t) {
    return static_cast<uint64_t>(t < 0 ? 0 : t);
}

const dmx::stage::Stage& stage_now() {
    if (g_stage_due) dmx::stage::build(g_stage, output_of, g_plan);
    g_stage_due = false;
    return g_stage;
}

bool in_group(const config::FixtureGroup& g, const config::FixtureRef& at) {
    for (size_t m = 0; m < g.count; ++m)
        if (g.members[m].output == at.output && g.members[m].fixture == at.fixture) return true;
    return false;
}
bool on_row(int row, const config::FixtureRef& at) {
    return row == config::kRowEverything || in_group(g_group[row - 1], at);
}

// What g_play[k] shows, over what is drawn already: along the fixtures of its run, on
// those of its place no later one of its layer takes.
void draw(int k, uint64_t t) {
    const Play& p                = g_play[k];
    const config::SceneLayer how = g_layer[p.layer];
    static config::FixtureRef on[kUnits];
    static uint16_t lens[kUnits];
    static bool want[kUnits];
    dmx::logic::Span spans[kOutputs][config::kMaxFixtures]{};
    for (int o = 0; o < kOutputs; ++o)
        if (led::has_leds(g_output[o].protocol)) dmx::logic::fixture_spans(g_output[o], spans[o]);
    const auto span = [&](const config::FixtureRef& at) { return spans[at.output][at.fixture]; };
    const bool all  = p.run == config::kRowEverything;
    size_t n        = 0;
    if (all) {
        for (int o = 0; o < kOutputs; ++o)
            for (size_t f = 0; f < config::kMaxFixtures; ++f)
                if (spans[o][f].count)
                    on[n++] = config::FixtureRef{ u8(o), u8(static_cast<int>(f)) };
    } else {
        const config::FixtureGroup& g = g_group[p.run - 1];
        for (; n < g.count; ++n)
            on[n] = g.members[n];
    }
    for (size_t m = 0; m < n; ++m) {
        lens[m] = span(on[m]).count;
        want[m] = lens[m] && on_row(p.row, on[m]);
        for (int over = k + 1; want[m] && over < g_plays; ++over)
            want[m] = g_play[over].layer != p.layer || !on_row(g_play[over].row, on[m]);
    }
    const FxTime at = dmx::logic::clock_tick(g_clock[p.layer][p.row], p.key, p.effect, t);
    if (!dmx::stage::fill_along(g_strip, sizeof(g_strip), dmx::stage::Along{ on, lens, n, all },
                                span, p.effect, p.mode, p.across, at, &stage_now(), &g_lines, want))
        return;
    const uint8_t* slice = g_strip;
    for (size_t m = 0; m < n; slice += lens[m++] * size_t{ 3 }) {
        if (!want[m]) continue;
        static uint8_t px[kOutputPx * 3];
        const dmx::logic::Span& sp = span(on[m]);
        uint8_t* to                = g_px[on[m].output] + sp.first * size_t{ 3 };
        dmx::logic::Span here      = sp;
        here.first                 = 0;
        dmx::logic::put_member(px, 3, here, slice, sp.count);
        dmx::logic::lay_over(to, px, px, sp.count, 3, how.blend, 255u - how.dim);
    }
}
}  // namespace

extern "C" {

#define PF_EXPORT __attribute__((used, visibility("default")))

// Scratch strings go here (ids of a waveform or a fixture mode), NUL-ended.
PF_EXPORT char* pf_str() {
    return g_str;
}
PF_EXPORT int pf_wave_from_id() {
    g_str[sizeof(g_str) - 1] = 0;
    return config::phaser_wave_from_id(g_str);
}
PF_EXPORT int pf_fixture_mode_from_id() {
    g_str[sizeof(g_str) - 1] = 0;
    for (uint8_t m = 0; m < config::kFixtureModeCount; ++m)
        if (std::strcmp(g_str, config::fixture_mode_id(m)) == 0) return m;
    return -1;
}

// ── The rig ─────────────────────────────────────────────────────────────────

// Output `ch`, off or not, without dead runs nor fixtures until they are added,
// positions 0-based along the strip and in order.
PF_EXPORT void pf_output(int ch, int on) {
    if (ch < 0 || ch >= kOutputs) return;
    config::ChannelConfig& c = g_output[ch];
    c                        = config::ChannelConfig{};
    c.protocol               = on ? led::Protocol::WS2815 : led::Protocol::Off;
    g_stage_due              = true;
}
PF_EXPORT void pf_gap(int ch, int first, int count) {
    if (ch < 0 || ch >= kOutputs || count < 1) return;
    led::PixelGap* gaps = g_output[ch].gaps;
    const size_t n      = led::gap_count(gaps, led::kMaxPixelGaps);
    if (n >= led::kMaxPixelGaps) return;
    gaps[n].pos = u16(first);
    gaps[n].len = u16(count);
    led::normalize_gaps(gaps, led::kMaxPixelGaps);
    config::count_pixels(g_output[ch]);
    g_stage_due = true;
}
PF_EXPORT void pf_fixture(int ch, int first, int count, int reversed, int grouping) {
    if (ch < 0 || ch >= kOutputs || count < 1 || first < 0 || first >= kOutputPx) return;
    if (count > kOutputPx - first) count = kOutputPx - first;
    config::Fixture* fix = g_output[ch].fixtures;
    const size_t n       = config::fixture_count(fix, config::kMaxFixtures);
    if (n >= config::kMaxFixtures) return;
    fix[n]          = config::make_fixture(u16(first), u16(count), reversed != 0);
    fix[n].grouping = u8(grouping < 1                      ? 1
                         : grouping > config::kMaxGrouping ? config::kMaxGrouping
                                                           : grouping);
    config::normalize_fixtures(fix, config::kMaxFixtures);
    config::count_pixels(g_output[ch]);
    g_stage_due = true;
}
// Group `g`, empty until its members are added, in order.
PF_EXPORT void pf_group(int g) {
    if (g >= 0 && g < kGroups) g_group[g] = config::FixtureGroup{};
}
PF_EXPORT void pf_member(int g, int output, int fixture) {
    if (g < 0 || g >= kGroups || output < 0 || output >= kOutputs || fixture < 0 ||
        fixture >= static_cast<int>(config::kMaxFixtures))
        return;
    config::FixtureGroup& fg = g_group[g];
    if (fg.count < config::kMaxGroupMembers)
        fg.members[fg.count++] = config::FixtureRef{ u8(output), u8(fixture) };
}

// ── The stage plan ──────────────────────────────────────────────────────────

// Empties the plan. Then, item by item (config::StageItem),
// its points put at pf_points() first, in quarters of an
// LED pitch. Returns whether the plan took it.
PF_EXPORT void pf_plan() {
    g_plan      = config::StageConfig{};
    g_stage_due = true;
}
PF_EXPORT int16_t* pf_points() {
    return &g_point[0][0];
}
PF_EXPORT int pf_plan_item(int output, int fixture, int shape, int arg, int count) {
    if (fixture < 0 || fixture >= static_cast<int>(config::kMaxFixtures)) return 0;
    config::StageItem it{ u8(output), u8(fixture), u8(shape), u8(arg), u8(count), {} };
    std::memcpy(it.points, g_point, sizeof(it.points));
    g_stage_due = true;
    return config::stage_add(g_plan, it);
}

// Everything on the outputs, placed (dmx::stage::lay_out), at pf_out() as
// 16-bit numbers, kUnitFields each: output, fixture, shape, arg, points in
// use, placed by the plan, LEDs, then the points. Returns how many.
constexpr size_t kUnitFields = 7 + config::kStagePointsMax * 2;
static_assert(sizeof(g_out) >= dmx::stage::kMaxUnits * kUnitFields * sizeof(int16_t));
PF_EXPORT int pf_lay_out() {
    const dmx::stage::Stage& s = stage_now();
    auto* out                  = reinterpret_cast<int16_t*>(g_out);
    for (size_t k = 0; k < s.num_units; ++k, out += kUnitFields) {
        const dmx::stage::Unit& u = s.units[k];
        out[0]                    = u.at.output;
        out[1]                    = u.at.fixture;
        out[2]                    = u.at.shape;
        out[3]                    = u.at.arg;
        out[4]                    = u.at.count;
        out[5]                    = u.placed;
        out[6]                    = static_cast<int16_t>(u.leds);
        std::memcpy(out + 7, u.at.points, sizeof(u.at.points));
    }
    return static_cast<int>(s.num_units);
}
// Where each LED of output `ch` hangs after that, in strip order, into pf_out()
// as floats: x and y in LED pitches, and which of the things placed it is on —
// -1 for one that hangs nowhere (dead, between two fixtures). Returns the LEDs
// on the strip.
PF_EXPORT int pf_where(int ch) {
    if (ch < 0 || ch >= kOutputs || !led::has_leds(g_output[ch].protocol)) return 0;
    auto* out        = reinterpret_cast<float*>(g_out);
    const uint32_t n = dmx::logic::channel_physical_pixels(g_output[ch]);
    if (n * 3 * sizeof(float) > sizeof(g_out)) return 0;
    for (uint32_t i = 0; i < n * 3; ++i)
        out[i] = -1;
    const dmx::stage::Stage& s = stage_now();
    for (size_t k = 0; k < s.num_units; ++k) {
        const dmx::stage::Unit& u = s.units[k];
        if (u.at.output != ch) continue;
        const dmx::stage::Shape shape(u.at, u.leds);
        dmx::stage::each_led(g_output[ch], [&](uint8_t fixture, uint16_t i, uint32_t p) {
            if (fixture != u.at.fixture) return;
            const dmx::stage::Point at = shape.led(i);
            out[p * 3]                 = at.x;
            out[p * 3 + 1]             = at.y;
            out[p * 3 + 2]             = static_cast<float>(k);
        });
    }
    return static_cast<int>(n);
}

// ── What plays ──────────────────────────────────────────────────────────────

// An effect, field by field (the API's numbers; colours as 0xRRGGBB, up to
// kSceneColorsMax).
PF_EXPORT void pf_effect(int generator, int speed, int param) {
    g_across           = config::Across{};
    g_effect           = config::Effect{};
    g_effect.generator = u8(generator);
    g_effect.speed     = u8(speed);
    g_effect.param     = u8(param);
}
PF_EXPORT void pf_effect_color(int index, int rgb) {
    if (index < 0 || index >= static_cast<int>(config::kSceneColorsMax)) return;
    g_effect.colors[index][0] = static_cast<uint8_t>(rgb >> 16);
    g_effect.colors[index][1] = static_cast<uint8_t>(rgb >> 8);
    g_effect.colors[index][2] = static_cast<uint8_t>(rgb);
    if (index + 1 > g_effect.num_colors) g_effect.num_colors = u8(index + 1);
}
PF_EXPORT void pf_effect_phaser(int wave, int rate, int spread, int width, int low, int attack,
                                int decay, int reverse) {
    g_effect.ph_wave   = u8(wave);
    g_effect.ph_rate   = u8(rate);
    g_effect.ph_spread = u8(spread);
    g_effect.ph_width  = u8(width);
    g_effect.ph_low    = u8(low);
    g_effect.ph_attack = u8(attack);
    g_effect.ph_decay  = u8(decay);
    if (reverse) g_effect.flags |= config::kEffectPhaserReverse;
}
PF_EXPORT void pf_effect_matricks(int invert, int block, int groups, int wings) {
    if (invert) g_effect.flags |= config::kEffectDimmerInvert;
    g_effect.block  = u8(block);
    g_effect.groups = u8(groups);
    g_effect.wings  = u8(wings);
}

// Across the stage (config::Across), the shape as its number.
PF_EXPORT void pf_across(int shape, int turn, int x, int y, int phaser_only) {
    g_across = config::make_across(u8(shape), turn, u8(x), u8(y), phaser_only != 0);
}

// The box an effect on `row` — everything, or a group from 1 — crosses, x0 y0 x1 y1
// in LED pitches at pf_out(), as floats: where its point is a share of the way from
// one side to the other.
PF_EXPORT void pf_box(int row) {
    dmx::stage::Reach on = stage_now().whole;
    if (row > 0 && row < kRows)
        on = reach_of(stage_now(), g_group[row - 1].members, g_group[row - 1].count);
    const auto from = on.inside(0, 0), to = on.inside(1, 1);
    const float box[4] = { from.x, from.y, to.x, to.y };
    std::memcpy(g_out, box, sizeof(box));
}

// The corners of the rig, x and y in LED pitches at pf_out() as floats, clockwise
// from the right: those of a stage with others beside it are among theirs.
// Returns how many.
PF_EXPORT int pf_corners() {
    const dmx::stage::Reach& rig = stage_now().rig;
    std::memcpy(g_out, rig.corner, sizeof(rig.corner));
    return rig.some ? static_cast<int>(dmx::stage::Reach::kWays) : 0;
}

// Nothing plays, on four layers that cover each other. Then the layers that do
// something else, and — the lower ones first, and on a layer those that go over the
// others last — the effect just described on a row: everything (0) or a group (from
// 1), along the fixtures of `run`, itself or another row whose picture it has in its
// own colours. `mode`: how it spreads over them. `key` names the look there: while it
// stays the same, a change of speed carries on from where the motion is.
PF_EXPORT void pf_stop() {
    g_plays = 0;
    std::memset(g_layer, 0, sizeof(g_layer));
}
PF_EXPORT void pf_layer(int layer, int blend, int level) {
    if (layer < 0 || layer >= kLayers) return;
    g_layer[layer] = config::SceneLayer{ u8(blend), u8(255 - level) };
}
PF_EXPORT void pf_play(int layer, int row, int run, int mode, int reverse, int key) {
    if (layer < 0 || layer >= kLayers || row < 0 || row >= kRows || run < 0 || run >= kRows ||
        g_plays >= kLayers * kRows)
        return;
    Play& p  = g_play[g_plays++];
    p.effect = g_effect;
    p.across = g_across;
    p.row    = u8(row);
    p.run    = u8(run);
    p.layer  = u8(layer);
    p.mode   = config::pack_scene_mode(u8(mode), reverse != 0);
    p.key    = static_cast<uint32_t>(key);
}
PF_EXPORT int pf_blend_from_id() {
    g_str[sizeof(g_str) - 1] = 0;
    for (uint8_t b = 0; b < config::kBlendCount; ++b)
        if (std::strcmp(g_str, config::blend_id(b)) == 0) return b;
    return -1;
}

// ── Frames ──────────────────────────────────────────────────────────────────

PF_EXPORT uint8_t* pf_out() {
    return g_out;
}

// The rig at `t_ms`, into pf_out() as the box streams it (web_push.cpp): 'L',
// the output count, then each output as logic::put_leds writes it. Returns its
// length.
PF_EXPORT int pf_frame(double t_ms, int max_samples) {
    const uint64_t t = ms(t_ms);
    if (max_samples < 1 || max_samples > kOutputPx) max_samples = kOutputPx;
    std::memset(g_px, 0, sizeof(g_px));
    for (int k = 0; k < g_plays; ++k)
        draw(k, t);
    size_t len   = 0;
    g_out[len++] = 'L';
    g_out[len++] = kOutputs;
    for (int ch = 0; ch < kOutputs; ++ch) {
        const led::ChannelDesc d = dmx::logic::desc_of(g_output[ch]);
        len += dmx::logic::put_leds(d, g_px[ch], g_out + len, static_cast<size_t>(max_samples));
    }
    return static_cast<int>(len);
}

// The effect just described on a bare run of `pixels` LEDs, into pf_out() as
// RGB triplets. Returns the pixels drawn.
PF_EXPORT int pf_render(int pixels, double t_ms, int key) {
    if (pixels < 1) return 0;
    if (pixels > kOutputPx) pixels = kOutputPx;
    dmx::logic::fill_effect_run(
        g_out, sizeof(g_out), static_cast<uint16_t>(pixels), 3, g_effect,
        dmx::logic::clock_tick(g_run_clock, static_cast<uint32_t>(key), g_effect, ms(t_ms)));
    return pixels;
}

// ── The line calculator ─────────────────────────────────────────────────────

// The line the calls below are about. `ohm_km` and `cable_a`: of its copper.
PF_EXPORT void pf_line(float volts, float ohm_km, float cable_a, float feeder_m, float step_m,
                       int fixtures) {
    g_line.volts     = volts;
    g_line.ohm_km    = ohm_km;
    g_limits.cable_a = cable_a;
    g_line.feeder_m  = feeder_m;
    g_line.step_m    = step_m;
    g_line.fixtures  = fixtures;
}
PF_EXPORT void pf_line_fixture(float full_w, float dark_w, int converter) {
    g_line.full_w    = full_w;
    g_line.dark_w    = dark_w;
    g_line.converter = converter != 0;
}
PF_EXPORT void pf_line_limits(float supply_w, float drop, float fixture_w) {
    g_limits.supply_w  = supply_w;
    g_limits.drop      = drop;
    g_limits.fixture_w = fixture_w;
}
// What stops it at `level` (line::over). pf_line_load(): amps and watts out of
// the supply, volts at the last fixture.
PF_EXPORT int pf_line_solve(float level) {
    const line::Load at = line::solve(g_line, level);
    g_load[0]           = at.amps;
    g_load[1]           = at.source_w;
    g_load[2]           = line::last_volts(g_line, at);
    return static_cast<int>(line::over(g_line, g_limits, level, at));
}
PF_EXPORT float* pf_line_load() {
    return g_load;
}
PF_EXPORT float pf_line_ceiling() {
    return line::ceiling(g_line, g_limits);
}
PF_EXPORT int pf_line_most_fixtures() {
    return line::most_fixtures(g_line, g_limits);
}
PF_EXPORT float pf_line_feeder() {
    return line::longest_feeder(g_line, g_limits);
}

}  // extern "C"
