// Host stub for dmx_manager. The UI only reads telemetry (get_stats,
// is_channel_active, is_channel_capacity_ok) for the HOME dashboard and calls
// mark_*_dirty after edits. The emulator has no DMX engine, so stats default to
// zero and channels report idle/ok. emu_dmx_* lets the agent API inject fake
// telemetry to exercise the HOME screen.

#include <cstdio>

#include "dmx_emu.h"
#include "dmx_manager.h"

#include "../../../components/dmx_manager/src/dmx_logic.h"  // the real layout maths

namespace pixfrog::dmx {

namespace {
Stats g_stats{};
bool g_active[config::kNumChannels]      = {};
bool g_failsafe[config::kNumChannels]    = {};
bool g_capacity_ok[config::kNumChannels] = { true, true, true, true, true, true, true, true };
}  // namespace

Stats get_stats() {
    return g_stats;
}

size_t channel_pixel_span(const config::ChannelConfig& cc) {
    return logic::pixel_universes_used(cc);
}

size_t channel_fixture_span(const config::ChannelConfig& cc) {
    return logic::fixture_universes_used(cc, &config::get_profiles());
}

size_t channel_universe_span(const config::ChannelConfig& cc) {
    return logic::channel_universes_used(cc, &config::get_profiles());
}

bool fixtures_clear_of_pixels(size_t ch, config::ChannelConfig& cc) {
    return logic::fixtures_clear_of_pixels(
        cc, ch, config::kNumChannels,
        [](size_t i) -> const config::ChannelConfig& { return config::get_channel(i); },
        &config::get_profiles());
}

void set_current_fps(uint32_t fps) {
    g_stats.current_fps = fps;
}

bool is_channel_active(size_t channel_index) {
    return channel_index < config::kNumChannels && g_active[channel_index];
}

bool is_channel_capacity_ok(size_t ch) {
    return ch >= config::kNumChannels || g_capacity_ok[ch];
}

void mark_channel_dirty(size_t /*channel_index*/) {}
void mark_global_dirty() {}

// The emulator doesn't link the encoder, so it can't compute the real budget;
// report the absolute cap and never clamp (capacity is exercised on hardware).
config::ChannelConfig effective_channel(size_t ch) {
    return config::get_channel(ch);
}
uint16_t channel_max_pixels(size_t /*ch*/) {
    return static_cast<uint16_t>(led::kMaxPixelsPerChannel);
}
bool auto_patch_universes(uint16_t /*base*/, uint16_t* next_free) {
    if (next_free) *next_free = 0;
    return true;
}
bool is_channel_failsafe(size_t channel_index) {
    return channel_index < config::kNumChannels && g_failsafe[channel_index];
}
void emu_set_failsafe(size_t ch, bool on) {
    if (ch < config::kNumChannels) g_failsafe[ch] = on;
}
namespace {
int g_scene         = -1;
int g_identify      = -1;
bool g_blackout     = false;
uint8_t g_strobe    = 0;
uint16_t g_grand    = kMasterFull;
uint16_t g_tempo    = kTempoAsStored;
uint32_t g_triggers = 0;
EffectOverride g_ride;  // the live controls', everywhere
}  // namespace
void identify_start(size_t channel_index, uint8_t /*blinks*/) {
    g_identify = static_cast<int>(channel_index);
}
void identify_stop() {
    g_identify = -1;
}
int identify_channel() {
    return g_identify;
}
// One scene at a time and no crossfade: the emulator renders no pixels.
void scene_start(uint8_t scene_index) {
    if (scene_index < config::num_scenes()) g_scene = scene_index;
}
void scene_stop() {
    g_scene = -1;
    g_ride  = EffectOverride{};
}
void scene_stop_scene(uint8_t scene_index, Targets, int32_t, By) {
    if (g_scene == scene_index) g_scene = -1;
}
bool scene_plays(uint8_t index) {
    return g_scene == index;
}
uint8_t hiding_outputs() {
    return g_scene >= 0 || override_asks(g_ride, kRideShows) ? 0xFF : 0;
}
bool scene_edit(size_t scene_index, const config::Scene& scene) {
    return config::set_scene(scene_index, scene);
}
void scene_list_edited(config::SceneEdit op, size_t a, size_t b) {
    g_scene = config::remap_scene_index(g_scene, op, a, b);
}
int active_scene() {
    return g_scene;
}
uint32_t triggers_on() {
    return g_triggers;
}
void trigger_press(uint8_t index, bool) {
    g_triggers |= 1u << index;
}
void trigger_release(uint8_t index, bool) {
    g_triggers &= ~(1u << index);
}
uint32_t scene_fade_ms() {
    return config::get_global().scene_fade_ms;
}

uint16_t grand_effective() {
    return g_grand;
}
void grand_set(uint16_t level) {
    g_grand = level;
}
uint16_t grand_master() {
    return g_grand;
}
void tempo_set(uint16_t bpm10) {
    g_tempo = bpm10;
}
uint16_t tempo() {
    return g_tempo;
}
void live_ride(Targets, const OverrideEdit& e, int32_t, By) {
    apply_edit(g_ride, e);
}
PlaceView place_view(size_t layer, size_t row) {
    PlaceView v;
    if (layer == 0 && row == 0) v.ride = g_ride;
    return v;
}
void blackout_toggle() {
    g_blackout = !g_blackout;
}
bool blackout_local() {
    return g_blackout;
}
bool blackout_effective() {
    return g_blackout;
}
void strobe_set(uint8_t hz10) {
    g_strobe = hz10;
}
uint8_t strobe_local() {
    return g_strobe;
}
bool control_live() {
    return false;
}
void note_universe_terminated(uint16_t /*universe_number*/) {}

// Pixel-count preview: the emulator has no LED output, but the state is kept
// so the menu's set/clear/update logic can be exercised through the agent API.
namespace {
int g_preview_ch         = -1;
uint16_t g_preview_count = 0;
}  // namespace

void set_preview_gaps(const led::PixelGap*, size_t) {}
void set_pixel_preview(size_t channel_index, uint16_t pixel_count) {
    g_preview_ch    = static_cast<int>(channel_index);
    g_preview_count = pixel_count;
}
void clear_pixel_preview() {
    g_preview_ch    = -1;
    g_preview_count = 0;
}
int pixel_preview_channel() {
    return g_preview_ch;
}
uint16_t pixel_preview_count() {
    return g_preview_count;
}
uint16_t preview_emit_count() {
    return g_preview_count;
}

// FSEQ playback active flag.
namespace {
bool g_fseq_active = false;
}  // namespace

void fseq_set_active(bool active) {
    g_fseq_active = active;
}
bool fseq_is_active() {
    return g_fseq_active;
}

// Emulator setters (same TU, can reach the anonymous-namespace state).
void emu_set_stats(uint32_t fps, uint64_t pkts) {
    g_stats.current_fps       = fps;
    g_stats.artnet_packets_rx = pkts;
}
void emu_set_pkts(uint64_t pkts) {
    g_stats.artnet_packets_rx = pkts;
}
void emu_set_cpu(uint8_t core0, uint8_t core1) {
    g_stats.cpu_load[0] = core0;
    g_stats.cpu_load[1] = core1;
}
void emu_set_active(size_t ch, bool on) {
    if (ch < config::kNumChannels) g_active[ch] = on;
}

void emu_dump_show() {
    std::printf("{\"grand\":%u,\"bpm\":%u,\"strobe\":%u,\"look\":[%d,%d],\"scene\":%d,"
                "\"triggers\":%lu}\n",
                g_grand * 100u / kMasterFull, g_tempo / 10u, g_strobe / 10u,
                g_ride.bank == config::kSteadyEffect  ? -1
                : g_ride.bank == config::kBlackEffect ? -2
                : g_ride.bank < 0                     ? -3
                                                      : g_ride.bank,
                g_ride.palette, active_scene(), static_cast<unsigned long>(g_triggers));
    std::fflush(stdout);
}

}  // namespace pixfrog::dmx

// ── Emulator-facing telemetry injection (free functions) ─────────────────────
void emu_dmx_dump_show() {
    pixfrog::dmx::emu_dump_show();
}
void emu_dmx_set_stats(uint32_t fps, uint64_t pkts) {
    pixfrog::dmx::emu_set_stats(fps, pkts);
}
void emu_dmx_set_pkts(uint64_t pkts) {
    pixfrog::dmx::emu_set_pkts(pkts);
}
void emu_dmx_set_cpu(int core0, int core1) {
    pixfrog::dmx::emu_set_cpu(static_cast<uint8_t>(core0), static_cast<uint8_t>(core1));
}
void emu_dmx_set_active(int ch, bool on) {
    pixfrog::dmx::emu_set_active(static_cast<size_t>(ch), on);
}
void emu_dmx_set_failsafe(int ch, bool on) {
    pixfrog::dmx::emu_set_failsafe(static_cast<size_t>(ch), on);
}
