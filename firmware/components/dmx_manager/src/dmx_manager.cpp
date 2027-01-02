#include "dmx_manager.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <new>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"

#include "across_logic.h"
#include "board_logic.h"
#include "dmx_logic.h"
#include "led_protocols.h"
#include "store_logic.h"

namespace pixfrog::dmx {

namespace {

constexpr const char* TAG = "DMX";

// dmx_logic.h is deliberately standalone (the host suite includes it alone),
// so it carries its own copies of these. Pin them together here.
static_assert(logic::kUniverseSize == kUniverseSize);
static_assert(logic::kMaxUniverseNumber == kMaxUniverseNumber);

// Two universe banks, each `kNumUniverses * kUniverseSize` bytes, in PSRAM.
// Both pointers are set once in init() and never move afterwards, so "the back
// bank" is just the one `g_uni_front` is not currently on. Deriving it that way
// (rather than keeping a second `g_uni_back` pointer that the render task
// rewrites on every swap) means there is no non-atomic shared pointer for the
// receiver task to catch mid-swap.
uint8_t* g_uni_bank_a = nullptr;
uint8_t* g_uni_bank_b = nullptr;
std::atomic<uint8_t*> g_uni_front{ nullptr };

// Serialises the front/back flip in swap_universes() (render task) against a
// receiver-task write. Without it the receiver can resolve the back bank, get
// pre-empted by a swap, and finish its write into the bank the decode is now
// reading — a torn frame, and a dirty bit the swap has already consumed. Held
// across one universe-sized memcpy by a writer, so the render task's worst-case
// wait here is microseconds.
SemaphoreHandle_t g_uni_swap_mux = nullptr;

// One bit per pool slot, set once the receiver has written that slot into the
// CURRENT back bank and cleared by swap_universes(). It does two jobs:
//   - `mask == 0` means nothing arrived since the last swap, so swap_universes()
//     must NOT swap. Swapping unconditionally re-presents the bank that is one
//     source frame behind, so any source slower than the refresh rate alternates
//     between its last two frames instead of holding the newest — a 10 Hz source
//     against a 61 Hz refresh flickers at ~30 Hz.
//   - the first write to a slot after a swap seeds that slot from the front bank,
//     so a packet shorter than the universe cannot leave a tail from two source
//     frames ago.
// Both run with g_uni_swap_mux held, so a seed cannot race the swap.
// 32-bit words: read-modify-write atomics on the ESP32-P4 must be 32-bit.
constexpr size_t kDirtyWords = (kNumUniverses + 31) / 32;
std::atomic<uint32_t> g_uni_dirty[kDirtyWords]{};

bool any_dirty() {
    for (const auto& w : g_uni_dirty)
        if (w.load(std::memory_order_acquire)) return true;
    return false;
}

void clear_dirty() {
    for (auto& w : g_uni_dirty)
        w.store(0, std::memory_order_relaxed);
}

// One bit per pool slot: written before the last swap, so the back bank holds
// its value from one source frame earlier. A slot nobody writes again would
// come back with that older value at the next swap — two senders at different
// rates, or a universe sent on change only, flickered between their last two
// frames. swap_universes() brings such a slot level before presenting the
// bank: one copy per slot after its last write, none while every universe
// arrives every frame. Only touched with g_uni_swap_mux held.
uint32_t g_uni_behind[kDirtyWords]{};

// Call with g_uni_swap_mux held, before the flip.
void level_back_bank(uint8_t* back, const uint8_t* front) {
    for (size_t w = 0; w < kDirtyWords; ++w) {
        const uint32_t dirty = g_uni_dirty[w].load(std::memory_order_acquire);
        uint32_t stale       = g_uni_behind[w] & ~dirty;
        g_uni_behind[w]      = dirty;
        for (; stale; stale &= stale - 1) {
            const size_t base = (w * 32 + static_cast<size_t>(__builtin_ctz(stale))) *
                                kUniverseSize;
            memcpy(back + base, front + base, kUniverseSize);
        }
    }
}

// Per-channel pixel buffers in internal SRAM, double-buffered.
struct ChanBufs {
    uint8_t* a;
    uint8_t* b;
    std::atomic<uint8_t*> front;
    uint8_t* back;
};
ChanBufs g_chan_bufs[config::kNumChannels]{};

Stats g_stats{};
// Sync mode (see dmx_manager.h). 32-bit: exchange() is a read-modify-write,
// and sub-word RMW atomics clobber their neighbours on the P4.
std::atomic<uint32_t> g_sync_pending{ 0 };
std::atomic<uint32_t> g_sync_until_ms{ 0 };  // sync mode while now is before this
std::atomic<uint32_t> g_sync_force{ 0 };     // E1.31 Force_Synchronization: hold for good
std::atomic<uint32_t> g_sync_seen{ 0 };      // a sync or a sync hold ever arrived

// Pixel-count preview state: channel (high 16 bits) + count (low 16 bits)
// packed into one atomic so render_task always reads a consistent pair.
// 0xFFFF in the channel half = preview inactive.
constexpr uint32_t kPreviewOff = 0xFFFF0000u;
std::atomic<uint32_t> g_pixel_preview{ kPreviewOff };

// Pixel-count shrink erase: when the previewed count drops, the LEDs it just
// dropped hold their last value until overwritten. `g_preview_erase` is the
// extent the UI owes a black tail down to; the render task consumes it on the
// next decode so exactly one frame carries the erase. `g_preview_emit` is the
// physical LED count that frame emits (= max(count, erase)): decode writes it
// into `g_preview_emit_next`, and swapping the channel's pixels hands it to the
// output stage with the frame it belongs to (decode runs a frame ahead of the
// encode, on the other core).
std::atomic<uint32_t> g_preview_erase{ 0 };  // RMW: 32-bit (see g_local_blackout)
// Gap-edit override for the ruler (set from ui_task, read by render_task; a
// torn copy costs one oddly-marked preview frame).
led::PixelGap g_preview_gaps[led::kMaxPixelGaps]{};
std::atomic<bool> g_preview_gaps_on{ false };
std::atomic<uint16_t> g_preview_emit{ 0 };
std::atomic<uint16_t> g_preview_emit_next{ 0 };

// ── What plays where ──
// The board (board_logic.h): the scene or the live look on each output, the
// plays on groups, the live controls' rides, the holds. Any task changes it,
// under g_play_mux. The render task takes a copy once a frame (frame_begin),
// with the holds on it, draws each play once along its group and lays the
// slices over the outputs. Both in PSRAM.
constexpr size_t kMaxPlays   = logic::kMaxPlays;
constexpr size_t kMaxStripPx = 4096;  // a group's virtual strip
SemaphoreHandle_t g_play_mux = nullptr;
logic::Board* g_board        = nullptr;
logic::ShowClock g_clock;         // under it too
logic::Board* g_frame = nullptr;  // render task only, like all below
// Crossfade source render target, internal SRAM.
uint8_t* g_scratch = nullptr;
config::FixtureGroup g_group_r[kMaxPlays];
logic::Span g_spans_r[config::kNumChannels][config::kMaxFixtures];
uint8_t* g_play_strip[kMaxPlays]{};  // PSRAM, kMaxStripPx RGB each
uint32_t g_play_offs[kMaxPlays][config::kMaxGroupMembers];
uint16_t g_play_lens[kMaxPlays][config::kMaxGroupMembers];
bool g_play_ok[kMaxPlays];
uint8_t* g_fix_snap[config::kNumChannels]{};  // PSRAM: what a fading fixture showed
uint32_t g_fix_fade_start[config::kNumChannels][config::kMaxFixtures];
uint16_t g_fix_fade_len[config::kNumChannels][config::kMaxFixtures];
// The stage plan as the effects that cross it need it (across_logic.h), worked
// out again when the plan or an output changed, and the lines they are drawn on.
// PSRAM.
stage::Stage* g_stage = nullptr;
bool g_stage_due      = true;
Outline g_within;  // the larger one it stands in
stage::Lines* g_lines = nullptr;

// ── Effect clocks and look transitions (render task only) ──
// Where each look is, kept from frame to frame so a speed change bends the
// motion instead of jumping it (logic::FxClock): four an output and a group
// play — the look it shows and the one it fades from, each maybe between two
// looks of the desk — and two a fixture under fixture control (PSRAM,
// kMaxFixtures an output). The desk's Effect / Generator pick on an output or
// a group, and a fixture's Effect channel, crossfade between looks
// (logic::LookFade): the outputs' and groups' over the scene fade time, a
// fixture's over its FX fade channel.
logic::FxClock g_out_clock[config::kNumChannels][4];
logic::FxClock g_play_clock[kMaxPlays][4];
logic::FixtureFx* g_fix_fx[config::kNumChannels]{};
logic::LookFade g_out_look[config::kNumChannels];
logic::LookFade g_play_look[kMaxPlays];
logic::Play g_play_was[kMaxPlays];  // what each slot drew last frame: another play starts afresh
uint8_t* g_fx_scratch   = nullptr;  // PSRAM, kMaxBytesPerChan: the look a desk's fade leaves
uint8_t* g_play_scratch = nullptr;  // PSRAM, kMaxStripPx RGB: the same for a group,
uint8_t* g_play_from    = nullptr;  // and what a live control's fade leaves
// A change in the middle of a crossfade fades from the picture as it was, not
// from a look that never fully showed: the picture of each output's last frame
// before the masters and the strobe, kept when they dimmed it (else it is the
// front buffer), and a copy for the fade under way. PSRAM.
uint8_t* g_undimmed[config::kNumChannels]{};
uint8_t g_dimmed = 0;  // bit n: output n has one
uint8_t* g_out_snap[config::kNumChannels]{};
uint32_t g_snap_turn[config::kNumChannels]{};  // logic::Board::Output::turns it is of
uint32_t g_out_turn[config::kNumChannels]{};   // and the last one drawn
// A frame starts with the first output drawn after a swap, or drawn again. Its
// time is taken there, once: every output ticks its clocks at the same
// instant, so outputs whose speed a desk rides together stay in step.
bool g_frame_due   = true;
uint8_t g_drawn    = 0;  // bit n = output n, in this frame
uint64_t g_wall_ms = 0;
// The show clock at that time: the effects move on it, the strobes flash on
// theirs. The fades and the shutters stay on the wall clock.
uint64_t g_show_ms  = 0;
uint64_t g_flash_ms = 0;

// Any change of the show, for who shows it (show_revision).
std::atomic<uint32_t> g_show_rev{ 0 };

// Local show values (web/TFT/UART/ArtTrigger).
std::atomic<uint16_t> g_grand{ kMasterFull };
std::atomic<uint16_t> g_local_master[config::kNumChannels];
std::atomic<uint16_t> g_local_gmaster[config::kMaxGroups];
std::atomic<uint32_t> g_local_gblackout{ 0 };
std::atomic<uint8_t> g_local_gstrobe[config::kMaxGroups]{};
// The crossfade time set by hand, with the configured one it stands in for in
// the upper half: once that is changed, by whoever, it holds again.
constexpr uint32_t kNoFadeSet = 0xFFFFFFFF;
std::atomic<uint32_t> g_local_fade{ kNoFadeSet };
std::atomic<uint32_t> g_tempo{ kTempoAsStored };
std::atomic<uint32_t> g_frozen{ 0 };
// What the holds add (hold / hold_release).
std::atomic<uint32_t> g_hold_blackout{ 0 };
std::atomic<uint32_t> g_hold_gblackout{ 0 };
std::atomic<uint8_t> g_hold_strobe[config::kNumChannels]{};
std::atomic<uint8_t> g_hold_gstrobe[config::kMaxGroups]{};
// Read-modify-write atomics (exchange, fetch_*) must be 32-bit on the P4: a
// sub-word RMW is an LR/SC on the whole word, and a concurrent store from the
// other core to a neighbour in that word was lost (the control universe slot
// kept reverting next to a 16-bit exchange). tools/lint_atomics.py enforces it.
std::atomic<uint32_t> g_local_blackout{ 0 };
std::atomic<uint8_t> g_local_strobe[config::kNumChannels];
// Control-universe values, published by update_show_control (render task).
std::atomic<uint16_t> g_dmx_master[config::kNumChannels];
std::atomic<uint8_t> g_dmx_blackout{ 0 };
std::atomic<uint8_t> g_dmx_strobe[config::kNumChannels];
std::atomic<int32_t> g_dmx_fade_ms{ -1 };
// Render-task-only control state.
EffectOverride g_ovr[config::kNumChannels];
// The same for group-targeted control slots (render task only): overrides for
// the scenes playing on each group, and a master / blackout over its bars.
EffectOverride g_govr[config::kMaxGroups];
uint16_t g_gmaster[config::kMaxGroups];
uint32_t g_gblackout = 0;
uint8_t g_ctrl_prev_band[config::kMaxControlSlots];
int16_t g_ctrl_prev_fseq = -1;
bool g_ctrl_was_live     = false;
uint8_t g_ctrl_order     = 0;  // the priorities the bands were last read under
uint32_t g_ctrl_ends     = 0;  // and logic::Board::live_ends
// Pool slot of the control universe (kNoSlot = disabled/unmapped) and the
// last time a packet reached it.
uint16_t g_ctrl_slot = 0xFFFF;
std::atomic<int64_t> g_ctrl_last_us{ 0 };
std::atomic<int32_t> g_fseq_request{ kFseqNoRequest };  // 32-bit: see g_local_blackout
constexpr uint8_t kNoChannel = 0xFF;                    // a pool slot that feeds no output

// FSEQ playback active flag.
std::atomic<bool> g_fseq_active{ false };

// Identify sequence: the outputs left to blink (bit n = output n, 32-bit for
// the P4 RMW rule), its start and the blinks per output. Relaxed: tearing
// across them costs at most one oddly-timed frame.
std::atomic<uint32_t> g_identify_mask{ 0 };
std::atomic<uint32_t> g_identify_t0_ms{ 0 };
std::atomic<uint32_t> g_identify_blinks{ kIdentifyBlinks };
// And identify_fixtures': the fixtures blinking on each output, their start.
std::atomic<uint32_t> g_identify_fix[config::kNumChannels]{};
std::atomic<uint32_t> g_identify_fix_t0_ms{ 0 };

// Universe → slot lookup, indexed by the flat 15-bit Art-Net Port-Address.
// Sized for the whole addressable range so routing is a single load; every
// read goes through slot_for_universe(), which rejects the out-of-range
// numbers sACN and FSEQ can produce. 64 kB, for one load a packet: in the PSRAM.
EXT_RAM_BSS_ATTR uint16_t g_universe_to_slot[logic::kMaxUniverseNumber + 1]{};
bool g_universe_to_slot_valid = false;

// Reverse mapping slot → the channels it feeds (bit n = channel n; two with
// compact patching sharing a universe), populated alongside g_universe_to_slot.
uint8_t g_slot_chans[kNumUniverses]{};
uint16_t g_slots_used = 0;

// 2-source merge: per-slot source tracking + per-source staging frames
// (2 × kUniverseSize per slot, PSRAM). Receiver tasks (artnet + sacn, same
// priority, core 0) may interleave here at tick boundaries; like the bank
// writes, a torn merge costs at most one oddly-blended frame.
logic::MergeState g_merge[kNumUniverses]{};
uint8_t* g_merge_staging = nullptr;

// Per-channel last-activity timestamp (µs). 0 = never seen; kTerminatedUs =
// the source announced its end (sACN stream_terminated).
constexpr int64_t kTerminatedUs = INT64_MIN / 2;
// Per-channel last-activity timestamp (µs). 0 = never seen. Written by the
// receivers (core 0), read by render_task (core 1): a plain int64 is two
// 32-bit accesses on the P4, so a reader could see mixed halves at a 2³² µs
// rollover — one spurious failsafe frame. Load/store only (no RMW), so the
// P4's word-sized RMW rule does not apply; IDF makes them indivisible.
std::atomic<int64_t> g_last_activity_us[config::kNumChannels]{};
// "Active" if last_activity within this window:
constexpr int64_t kActivityWindowUs = 1'000'000;  // 1 second

// Per-channel capacity flag. True if the channel's encoded frame
// fits within one refresh period. Defaults to true (assumed OK until
// proven otherwise by validate_capacity).
bool g_channel_capacity_ok[config::kNumChannels]{};

// Event group for config change propagation.
EventGroupHandle_t g_remap_eg = nullptr;

// Binary semaphore for the ArtSync → render_task fast path.
SemaphoreHandle_t g_sync_sem = nullptr;

// Rebuild the universe → slot LUT (+ reverse slot → channel) from the
// current contents of config_store. Called from init() and from
// handle_pending_remaps() when the UI signals a config change.
void rebuild_universe_lut() {
    // Static: 8 channel configs (fixtures included) are ~3.4 kB, too much for
    // app_main's stack at boot. init() and the render task never overlap.
    EXT_RAM_BSS_ATTR static config::ChannelConfig chans[config::kNumChannels];
    for (size_t ch = 0; ch < config::kNumChannels; ++ch)
        chans[ch] = config::get_channel(ch);

    size_t unmapped = 0;
    g_slots_used    = logic::build_universe_map(chans, config::kNumChannels, g_universe_to_slot,
                                                g_slot_chans, kNumUniverses, &unmapped,
                                                &config::get_profiles());
    // Silent truncation used to look exactly like a patching mistake on the
    // console side, so say it out loud.
    if (unmapped) {
        ESP_LOGE(TAG,
                 "%u universe(s) could not be mapped (pool %u slots, max universe %u) — "
                 "those channels will receive nothing",
                 static_cast<unsigned>(unmapped), static_cast<unsigned>(kNumUniverses),
                 static_cast<unsigned>(logic::kMaxUniverseNumber));
    }
    // The control universe: its own slot unless an output already patched
    // it (then both read the same data — the UI warns about the overlap).
    g_ctrl_slot      = logic::kNoSlot;
    const auto& ctrl = config::get_control();
    if (ctrl.enabled && logic::universe_routable(ctrl.universe)) {
        const uint16_t have = g_universe_to_slot[ctrl.universe];
        if (have != logic::kNoSlot && have < g_slots_used) {
            g_ctrl_slot = have;
        } else if (g_slots_used < kNumUniverses) {
            g_ctrl_slot                       = g_slots_used;
            g_universe_to_slot[ctrl.universe] = g_slots_used;
            g_slot_chans[g_slots_used]        = 0;  // feeds no output
            ++g_slots_used;
        } else {
            ESP_LOGE(TAG, "no pool slot left for the control universe %u",
                     static_cast<unsigned>(ctrl.universe));
        }
    }
    if (ctrl.enabled)
        ESP_LOGI(TAG, "control universe %u -> pool slot %d", static_cast<unsigned>(ctrl.universe),
                 g_ctrl_slot == logic::kNoSlot ? -1 : static_cast<int>(g_ctrl_slot));
    // Slots may now mean different universes — tracked sources are stale.
    std::memset(g_merge, 0, sizeof(g_merge));
}

// Every universe number reaching the pool is caller-supplied: Art-Net masks it
// to 15 bits, but sACN carries 1..63999 and FSEQ sparse ranges a 32-bit channel
// offset. Bounds-check once, here, so no caller can index past the table.
uint16_t slot_for_universe(uint16_t universe_number) {
    if (!g_universe_to_slot_valid || !logic::universe_routable(universe_number))
        return logic::kNoSlot;
    const uint16_t slot = g_universe_to_slot[universe_number];
    return slot < g_slots_used ? slot : logic::kNoSlot;
}

}  // namespace

bool init() {
    const size_t bank_bytes = kNumUniverses * kUniverseSize;
    g_uni_bank_a = static_cast<uint8_t*>(heap_caps_calloc(1, bank_bytes, MALLOC_CAP_SPIRAM));
    g_uni_bank_b = static_cast<uint8_t*>(heap_caps_calloc(1, bank_bytes, MALLOC_CAP_SPIRAM));
    if (!g_uni_bank_a || !g_uni_bank_b) {
        ESP_LOGE(TAG, "PSRAM alloc for universe banks failed");
        return false;
    }
    g_uni_front.store(g_uni_bank_a, std::memory_order_release);
    clear_dirty();

    g_uni_swap_mux = xSemaphoreCreateMutex();
    if (!g_uni_swap_mux) {
        ESP_LOGE(TAG, "universe swap mutex alloc failed");
        return false;
    }

    g_merge_staging = static_cast<uint8_t*>(
        heap_caps_calloc(1, kNumUniverses * 2 * kUniverseSize, MALLOC_CAP_SPIRAM));
    if (!g_merge_staging) {
        ESP_LOGE(TAG, "PSRAM alloc for merge staging failed");
        return false;
    }

    g_scratch = static_cast<uint8_t*>(
        heap_caps_calloc(1, kMaxBytesPerChan, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (!g_scratch) {
        ESP_LOGE(TAG, "SRAM alloc for the crossfade buffer failed");
        return false;
    }
    for (auto& m : g_local_gmaster)
        m.store(kMasterFull, std::memory_order_relaxed);
    for (size_t i = 0; i < config::kNumChannels; ++i) {
        g_local_master[i].store(kMasterFull, std::memory_order_relaxed);
        g_local_strobe[i].store(0, std::memory_order_relaxed);
        g_dmx_master[i].store(kMasterFull, std::memory_order_relaxed);
        g_dmx_strobe[i].store(0, std::memory_order_relaxed);
    }
    for (size_t i = 0; i < config::kNumChannels; ++i) {
        // In PSRAM: a frame touches ~12 kB of them against the encoder's
        // ~0.5 MB of frame buffer, and the 64 kB they took in internal RAM is
        // what the output's DMA lists need, in one block, at every
        // frame-length change (a live resize failed for want of it).
        g_chan_bufs[i].a = static_cast<uint8_t*>(
            heap_caps_calloc(1, kMaxBytesPerChan, MALLOC_CAP_SPIRAM));
        g_chan_bufs[i].b = static_cast<uint8_t*>(
            heap_caps_calloc(1, kMaxBytesPerChan, MALLOC_CAP_SPIRAM));
        if (!g_chan_bufs[i].a || !g_chan_bufs[i].b) {
            ESP_LOGE(TAG, "PSRAM alloc for channel %u failed", static_cast<unsigned>(i));
            return false;
        }
        g_chan_bufs[i].front.store(g_chan_bufs[i].a, std::memory_order_release);
        g_chan_bufs[i].back = g_chan_bufs[i].b;
    }

    rebuild_universe_lut();
    g_universe_to_slot_valid = true;

    g_remap_eg = xEventGroupCreate();
    if (!g_remap_eg) {
        ESP_LOGE(TAG, "event group alloc failed");
        return false;
    }

    g_sync_sem = xSemaphoreCreateBinary();
    if (!g_sync_sem) {
        ESP_LOGE(TAG, "sync semaphore alloc failed");
        return false;
    }

    // The board and its copy, a strip per play and a snapshot per output, in
    // PSRAM (allocated once: init() may run again).
    for (auto& m : g_gmaster)
        m = kMasterFull;
    if (!g_play_mux) g_play_mux = xSemaphoreCreateMutex();
    if (!g_play_mux) {
        ESP_LOGE(TAG, "board mutex alloc failed");
        return false;
    }
    const auto new_board = [](logic::Board*& b) {
        if (!b)
            b = static_cast<logic::Board*>(
                heap_caps_malloc(sizeof(logic::Board), MALLOC_CAP_SPIRAM));
        if (b) new (b) logic::Board;
        return b != nullptr;
    };
    if (!new_board(g_frame) || !new_board(g_board)) {
        ESP_LOGE(TAG, "PSRAM alloc for the board failed");
        return false;
    }
    for (size_t i = 0; i < kMaxPlays; ++i)
        if (!g_play_strip[i])
            g_play_strip[i] = static_cast<uint8_t*>(
                heap_caps_calloc(1, kMaxStripPx * 3, MALLOC_CAP_SPIRAM));
    for (auto* per_output : { &g_fix_snap, &g_out_snap, &g_undimmed })
        for (auto& b : *per_output)
            if (!b)
                b = static_cast<uint8_t*>(heap_caps_calloc(1, kMaxBytesPerChan, MALLOC_CAP_SPIRAM));
    for (size_t o = 0; o < config::kNumChannels; ++o)
        if (!g_fix_fx[o])
            g_fix_fx[o] = static_cast<logic::FixtureFx*>(heap_caps_calloc(
                config::kMaxFixtures, sizeof(logic::FixtureFx), MALLOC_CAP_SPIRAM));
    if (!g_fx_scratch)
        g_fx_scratch = static_cast<uint8_t*>(
            heap_caps_calloc(1, kMaxBytesPerChan, MALLOC_CAP_SPIRAM));
    for (auto** strip : { &g_play_scratch, &g_play_from })
        if (!*strip)
            *strip = static_cast<uint8_t*>(heap_caps_calloc(1, kMaxStripPx * 3, MALLOC_CAP_SPIRAM));
    if (!g_stage) {
        void* at = heap_caps_calloc(1, sizeof(stage::Stage), MALLOC_CAP_SPIRAM);
        if (at) g_stage = new (at) stage::Stage;
    }
    if (!g_lines) {
        void* at = heap_caps_calloc(1, sizeof(stage::Lines), MALLOC_CAP_SPIRAM);
        if (at) g_lines = new (at) stage::Lines;
    }
    g_stage_due = true;
    bool all    = g_fx_scratch && g_play_scratch && g_play_from && g_stage && g_lines;
    for (auto* p : g_play_strip)
        all = all && p;
    for (size_t o = 0; o < config::kNumChannels; ++o)
        all = all && g_fix_snap[o] && g_out_snap[o] && g_undimmed[o] && g_fix_fx[o];
    if (!all) {
        ESP_LOGE(TAG, "alloc for the group scenes failed");
        return false;
    }

    for (size_t i = 0; i < config::kNumChannels; ++i)
        g_channel_capacity_ok[i] = true;
    validate_capacity();

    ESP_LOGI(TAG, "init OK, universe LUT built");
    return true;
}

void mark_channel_dirty(size_t channel_index) {
    if (channel_index >= config::kNumChannels || !g_remap_eg) return;
    xEventGroupSetBits(g_remap_eg, 1u << channel_index);
}

void mark_global_dirty() {
    if (!g_remap_eg) return;
    xEventGroupSetBits(g_remap_eg, kRemapGlobalBit);
}

void mark_stage_dirty() {
    if (!g_remap_eg) return;
    xEventGroupSetBits(g_remap_eg, kRemapStageBit);
}

namespace {
// The stage after a change. Here, before anything is drawn: it takes 2 kB of stack,
// and a look that needs it is as deep as this task goes. The plan is read without the
// config's lock, held for as long as a flash write: one being replaced right now reads
// as a mix of both for a moment, until its change is signalled.
[[gnu::noinline]] void lay_stage() {
    stage::build(*g_stage, effective_channel, config::get_stage());
    stage::stand_within(*g_stage, g_within.corner, g_within.count);
    g_stage_due = false;
}
}  // namespace

void handle_pending_remaps() {
    if (!g_remap_eg) return;
    // Only bits 0..9 are ever set (channels, global, stage plan). Clearing the
    // reserved top byte (0xFF000000) trips a FreeRTOS assert in
    // xEventGroupClearBits.
    const EventBits_t bits = xEventGroupClearBits(g_remap_eg, kRemapAllChannelsMask |
                                                                  kRemapGlobalBit | kRemapStageBit);
    if (bits || g_stage_due) lay_stage();
    if (!bits) return;
    // Any channel bit (or global) currently triggers a full LUT rebuild: 64 kB, once
    // per UI commit, not per frame.
    if (bits & (kRemapAllChannelsMask | kRemapGlobalBit)) {
        rebuild_universe_lut();
        validate_capacity();
    }
    ESP_LOGI(TAG, "remap applied, bits=0x%lx", static_cast<unsigned long>(bits));
}

bool auto_patch_universes(uint16_t base, uint16_t* next_free) {
    AutoPatch o;
    o.base = base;
    return auto_patch(o, next_free);
}

bool auto_patch(const AutoPatch& opt, uint16_t* next_free, size_t* universes) {
    // On the heap: ~1.7 kB of channel configs on the ui task's 4 kB stack (the
    // menu's Auto-patch) is asking for an overflow. A one-off config action.
    auto* chans = static_cast<config::ChannelConfig*>(
        heap_caps_malloc(sizeof(config::ChannelConfig) * config::kNumChannels, MALLOC_CAP_DEFAULT));
    if (!chans) return false;
    for (size_t i = 0; i < config::kNumChannels; ++i)
        chans[i] = config::get_channel(i);

    logic::AutoPatchOptions o;
    o.base     = opt.base;
    o.compact  = opt.compact;
    o.packing  = opt.packing;
    o.fix_base = opt.fix_base;
    // The DMX control universe, when used, is the first block: one universe
    // at the base, which nothing added later moves.
    auto ctl         = config::get_control();
    o.control        = ctl.enabled;
    uint16_t ctl_uni = ctl.universe;
    uint16_t starts[config::kNumChannels], dmx[config::kNumChannels];
    size_t used   = 0;
    uint16_t next = logic::compute_auto_patch(o, chans, config::kNumChannels, starts, dmx, nullptr,
                                              &config::get_profiles(), &used, &ctl_uni);

    bool all_persisted = true;
    if (ctl.enabled) {
        ctl.universe   = ctl_uni;
        ctl.address    = 1;
        all_persisted &= config::set_control(ctl);
        mark_global_dirty();
    }
    if (next_free) *next_free = next;
    if (universes) *universes = used;

    for (size_t i = 0; i < config::kNumChannels; ++i) {
        all_persisted &= config::set_channel(i, chans[i]);
        mark_channel_dirty(i);
    }
    heap_caps_free(chans);
    return all_persisted;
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

size_t listened_universes(uint16_t* out, size_t cap) {
    size_t n  = 0;
    auto want = [&](uint32_t first, size_t count) {
        for (size_t u = 0; u < count && n < cap; ++u) {
            const uint32_t uni = first + u;
            if (!universe_routable(uni)) continue;
            bool dup = false;
            for (size_t i = 0; i < n; ++i)
                if (out[i] == uni) dup = true;
            if (!dup) out[n++] = static_cast<uint16_t>(uni);
        }
    };
    for (size_t ch = 0; ch < config::kNumChannels; ++ch) {
        const auto& cc = config::get_channel(ch);
        if (led::is_off(cc.protocol)) continue;
        want(cc.universe_start, channel_pixel_span(cc));
        want(config::fix_universe(cc), channel_fixture_span(cc));
    }
    const int ctrl = control_universe();
    if (ctrl >= 0) want(static_cast<uint32_t>(ctrl), 1);
    return n;
}

bool fixtures_clear_of_pixels(size_t ch, config::ChannelConfig& cc) {
    return logic::fixtures_clear_of_pixels(
        cc, ch, config::kNumChannels,
        [](size_t i) -> const config::ChannelConfig& { return config::get_channel(i); },
        &config::get_profiles());
}

size_t fixture_patch(const config::ChannelConfig& cc, FixtureAddress* out, size_t cap) {
    if (!config::fixture_controlled(cc)) return 0;
    size_t n = 0;
    logic::for_each_fixture_patch(cc, config::get_profiles(), [&](const logic::FixturePatch& f) {
        if (n < cap)
            out[n] = FixtureAddress{ static_cast<uint16_t>(config::fix_universe(cc) + f.uni_off),
                                     static_cast<uint16_t>(f.slot + 1), f.footprint, f.profile };
        ++n;
    });
    return n < cap ? n : cap;
}

static_assert(kPatchControl == logic::kPatchControl && kMaxPatchClashes == logic::kMaxPatchClashes,
              "the patch owners are numbered the same on both sides");

size_t patch_clashes(PatchClash* out, size_t cap) {
    if (!out || cap == 0) return 0;
    // ~15 kB of ranges and the pairs: off the caller's stack (an HTTP handler,
    // the console).
    struct Work {
        logic::PatchRange ranges[logic::kMaxPatchRanges];
        logic::PatchClash pairs[logic::kMaxPatchClashes];
    };
    auto* w = static_cast<Work*>(heap_caps_malloc(sizeof(Work), MALLOC_CAP_SPIRAM));
    if (!w) return 0;
    const size_t nr = logic::collect_patch_ranges(
        [](size_t o) -> const config::ChannelConfig& { return config::get_channel(o); },
        config::kNumChannels, config::get_profiles(), config::get_control(), w->ranges,
        logic::kMaxPatchRanges);
    const size_t np = logic::find_patch_clashes(w->ranges, nr, w->pairs, logic::kMaxPatchClashes);
    const size_t n  = np < cap ? np : cap;
    for (size_t i = 0; i < n; ++i) {
        const logic::PatchClash& p = w->pairs[i];
        out[i] = PatchClash{ p.a, p.b, p.universe, static_cast<uint16_t>(p.slot + 1), p.channels };
    }
    heap_caps_free(w);
    return n;
}

uint8_t patch_clash_outputs(const PatchClash* c, size_t n) {
    uint8_t mask = 0;
    for (size_t i = 0; i < n; ++i)
        for (const uint8_t owner : { c[i].a, c[i].b })
            if (owner < kPatchControl) mask |= 1u << (owner % config::kNumChannels);
    return mask;
}

void set_pixel_preview(size_t channel_index, uint16_t pixel_count) {
    if (channel_index >= config::kNumChannels) return;
    const uint32_t prev = g_pixel_preview.load(std::memory_order_relaxed);
    // A shrink on the same channel owes a one-frame black tail down from the
    // previously shown count. Accumulate the largest extent so several fast
    // detents collapse into a single erase before the next decode flushes it.
    if ((prev >> 16) == channel_index) {
        const uint16_t prev_count = static_cast<uint16_t>(prev & 0xFFFFu);
        if (pixel_count < prev_count &&
            prev_count > g_preview_erase.load(std::memory_order_relaxed))
            g_preview_erase.store(prev_count, std::memory_order_relaxed);
    }
    g_pixel_preview.store((static_cast<uint32_t>(channel_index) << 16) | pixel_count,
                          std::memory_order_relaxed);
}

void set_preview_gaps(const led::PixelGap* gaps, size_t n) {
    led::PixelGap tmp[led::kMaxPixelGaps]{};
    for (size_t k = 0; k < n && k < led::kMaxPixelGaps; ++k)
        tmp[k] = gaps[k];
    led::normalize_gaps(tmp, led::kMaxPixelGaps);
    std::memcpy(g_preview_gaps, tmp, sizeof(tmp));
    g_preview_gaps_on.store(true, std::memory_order_release);
}

void clear_pixel_preview() {
    g_preview_gaps_on.store(false, std::memory_order_relaxed);
    g_pixel_preview.store(kPreviewOff, std::memory_order_relaxed);
    g_preview_erase.store(0, std::memory_order_relaxed);
}

int pixel_preview_channel() {
    const uint32_t v  = g_pixel_preview.load(std::memory_order_relaxed);
    const uint32_t ch = v >> 16;
    return ch == 0xFFFFu ? -1 : static_cast<int>(ch);
}

uint16_t pixel_preview_count() {
    return static_cast<uint16_t>(g_pixel_preview.load(std::memory_order_relaxed) & 0xFFFFu);
}

// Physical LED count for the frame currently being built (decode publishes it;
// the output stage reads it back to size the emission incl. any erase tail).
uint16_t preview_emit_count() {
    return g_preview_emit.load(std::memory_order_relaxed);
}

void identify_outputs(uint8_t outputs, uint8_t blinks) {
    const uint32_t mask = outputs & ((1u << config::kNumChannels) - 1u);
    g_identify_blinks.store(blinks ? blinks : 1, std::memory_order_relaxed);
    g_identify_t0_ms.store(static_cast<uint32_t>(esp_timer_get_time() / 1000),
                           std::memory_order_relaxed);
    g_identify_mask.store(mask, std::memory_order_release);
}

void identify_start(size_t channel_index, uint8_t blinks) {
    if (channel_index >= config::kNumChannels) return;
    identify_outputs(static_cast<uint8_t>(1u << channel_index), blinks);
}

uint8_t identify_configured_outputs() {
    uint8_t mask = 0;
    for (size_t ch = 0; ch < config::kNumChannels; ++ch)
        if (led::has_leds(config::get_channel(ch).protocol)) mask |= 1u << ch;
    return mask;
}

void identify_stop() {
    g_identify_mask.store(0, std::memory_order_relaxed);
    for (auto& f : g_identify_fix)
        f.store(0, std::memory_order_relaxed);
}

void identify_fixtures(const uint32_t (&fixtures)[config::kNumChannels]) {
    g_identify_fix_t0_ms.store(static_cast<uint32_t>(esp_timer_get_time() / 1000),
                               std::memory_order_relaxed);
    for (size_t ch = 0; ch < config::kNumChannels; ++ch)
        g_identify_fix[ch].store(fixtures[ch], std::memory_order_release);
}

namespace {
// Time into the sequence, and which output that falls on (-1 once done).
int identify_at(uint32_t* phase_ms) {
    const uint32_t mask = g_identify_mask.load(std::memory_order_acquire);
    if (!mask) return -1;
    const uint32_t slot = g_identify_blinks.load(std::memory_order_relaxed) * kIdentifyPeriodMs;
    const uint32_t now  = static_cast<uint32_t>(esp_timer_get_time() / 1000);
    const uint32_t t    = now - g_identify_t0_ms.load(std::memory_order_relaxed);
    uint32_t idx        = t / slot;
    for (size_t ch = 0; ch < config::kNumChannels; ++ch) {
        if (!(mask & (1u << ch))) continue;
        if (idx-- == 0) {
            if (phase_ms) *phase_ms = t % slot;
            return static_cast<int>(ch);
        }
    }
    g_identify_mask.store(0, std::memory_order_relaxed);  // the last one is done
    return -1;
}
}  // namespace

int identify_channel() {
    return identify_at(nullptr);
}

bool identify_lit() {
    uint32_t phase = 0;
    return identify_at(&phase) >= 0 && phase % kIdentifyPeriodMs < kIdentifyPeriodMs / 2;
}

void fseq_set_active(bool active) {
    g_fseq_active.store(active, std::memory_order_relaxed);
}

bool fseq_is_active() {
    return g_fseq_active.load(std::memory_order_relaxed);
}

namespace {

uint32_t now_ms() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

logic::Fade fade_of(int32_t fade_ms) {
    const uint32_t len = fade_ms < 0 ? scene_fade_ms() : static_cast<uint32_t>(fade_ms);
    return { now_ms(),
             static_cast<uint16_t>(len > config::kMaxSceneFadeMs ? config::kMaxSceneFadeMs : len) };
}

// The board under its lock; false before init().
struct OnBoard {
    OnBoard() {
        if (g_play_mux) xSemaphoreTake(g_play_mux, portMAX_DELAY);
    }
    ~OnBoard() {
        if (g_play_mux) xSemaphoreGive(g_play_mux);
    }
    OnBoard(const OnBoard&)            = delete;
    OnBoard& operator=(const OnBoard&) = delete;
    explicit operator bool() const { return g_board != nullptr; }
    logic::Board* operator->() const { return g_board; }
    logic::Board& operator*() const { return *g_board; }
};

void note_show_change() {
    g_show_rev.fetch_add(1, std::memory_order_relaxed);
}

void warn_no_slot(bool ok) {
    if (!ok) ESP_LOGW(TAG, "%u plays at once: no slot left", static_cast<unsigned>(kMaxPlays));
}

bool live_over_desk() {
    return config::outranks(config::priority_order(config::get_global()), config::Source::Live,
                            config::Source::Desk);
}

}  // namespace

uint32_t show_revision() {
    return g_show_rev.load(std::memory_order_relaxed);
}

uint32_t scene_fade_ms() {
    const int32_t desk    = g_dmx_fade_ms.load(std::memory_order_relaxed);
    const uint32_t stored = config::get_global().scene_fade_ms;
    const uint32_t live   = g_local_fade.load(std::memory_order_relaxed);
    const bool set        = live != kNoFadeSet && live >> 16 == stored;
    if (desk >= 0 && !(set && live_over_desk())) return static_cast<uint32_t>(desk);
    return set ? live & 0xFFFF : stored;
}

void fade_set(int32_t ms) {
    if (ms > config::kMaxSceneFadeMs) ms = config::kMaxSceneFadeMs;
    const uint32_t stored = config::get_global().scene_fade_ms;
    g_local_fade.store(ms < 0 ? kNoFadeSet : stored << 16 | static_cast<uint32_t>(ms),
                       std::memory_order_relaxed);
    note_show_change();
}

void scene_start(uint8_t scene_index) {
    scene_start_at(scene_index, Targets{});
}

void scene_start_on(uint8_t scene_index, uint8_t outputs, int32_t fade_ms) {
    if (!outputs) return;
    scene_start_at(scene_index, outputs == kAllOutputs ? Targets{} : Targets{ outputs, 0 },
                   fade_ms);
}

void scene_start_at(uint8_t scene_index, Targets on, int32_t fade_ms, const Outline& within,
                    By by) {
    if (scene_index >= config::num_scenes()) return;
    const logic::Fade f = fade_of(fade_ms);
    if (OnBoard b; b) warn_no_slot(b->start_scene(scene_index, on, f, &within, by));
    note_show_change();
}

void outline_set(const Outline& within) {
    if (OnBoard b; b) b->within = within;
    note_show_change();
}

Outline outline() {
    OnBoard b;
    return b ? b->within : Outline{};
}

void scene_stop() {
    const logic::Fade f = fade_of(kDefaultFade);
    if (OnBoard b; b) {
        b->stop(Targets{}, f);
        b->clear_ride(Targets{}, f);
    }
    note_show_change();
}

void scene_stop_on(uint8_t outputs, int32_t fade_ms) {
    if (outputs) scene_stop_at(Targets{ outputs, 0 }, fade_ms);
}

void scene_stop_at(Targets on, int32_t fade_ms, By by) {
    const logic::Fade f = fade_of(fade_ms);
    if (OnBoard b; b) b->stop(on, f, by);
    note_show_change();
}

void scene_stop_scene(uint8_t scene_index, Targets on, int32_t fade_ms, By by) {
    const logic::Fade f = fade_of(fade_ms);
    if (OnBoard b; b) b->stop_scene(scene_index, on, f, by);
    note_show_change();
}

void group_play(uint8_t scene_index, uint8_t group, int32_t fade_ms) {
    if (group < config::get_groups().count)
        scene_start_at(scene_index, Targets{ 0, 1u << group }, fade_ms);
}

void group_stop(uint8_t group, int32_t fade_ms) {
    if (group < config::kMaxGroups) scene_stop_at(Targets{ 0, 1u << group }, fade_ms);
}

int fixture_scene(size_t ch, size_t fixture) {
    if (ch >= config::kNumChannels || fixture >= config::kMaxFixtures) return -1;
    OnBoard b;
    if (!b) return -1;
    const int8_t p = b->owner[ch][fixture];
    return p < 0 ? -1 : b->plays[p].scene;
}

size_t active_plays(PlayInfo* out, size_t cap) {
    OnBoard b;
    if (!b) return 0;
    size_t n = 0;
    for (const auto& p : b->plays)
        if (p.scene != logic::kNoScene) {
            if (n < cap) out[n] = PlayInfo{ p.scene, p.group };
            ++n;
        }
    return n;
}

void scene_list_edited(config::SceneEdit op, size_t a, size_t b) {
    if (OnBoard board; board) board->scenes_edited(op, a, b);
    note_show_change();
}

void effect_list_edited(config::SceneEdit op, size_t a, size_t b) {
    const logic::Fade f = fade_of(kDefaultFade);
    if (OnBoard board; board) board->effects_edited(op, a, b, f);
    note_show_change();
}

void palette_list_edited(config::SceneEdit op, size_t a, size_t b) {
    const logic::Fade f = fade_of(kDefaultFade);
    if (OnBoard board; board) board->palettes_edited(op, a, b, f);
    note_show_change();
}

int scene_on_output(size_t ch) {
    if (ch >= config::kNumChannels) return -1;
    OnBoard b;
    return b ? b->outputs[ch].now.scene : -1;
}

uint8_t scene_outputs(uint8_t index) {
    uint8_t mask = 0;
    for (size_t o = 0; o < config::kNumChannels; ++o)
        if (scene_on_output(o) == index) mask |= static_cast<uint8_t>(1u << o);
    return mask;
}

bool scene_plays(uint8_t index) {
    PlayInfo on[logic::kMaxPlays];
    const size_t n = active_plays(on, logic::kMaxPlays);
    for (size_t i = 0; i < n; ++i)
        if (on[i].scene == static_cast<int8_t>(index)) return true;
    return scene_outputs(index) != 0;
}

int active_scene() {
    OnBoard b;
    if (!b) return -1;
    for (const auto& out : b->outputs)
        if (out.now.scene >= 0 && !out.now.covered) return out.now.scene;
    for (size_t o = 0; o < config::kNumChannels; ++o)
        for (const int8_t p : b->owner[o])
            if (p >= 0 && b->plays[p].scene >= 0 && !b->covered(o, b->plays[p].desk))
                return b->plays[p].scene;
    return -1;
}

namespace {
// The outputs with a look, or a play on one of their fixtures, that the pixels
// cover — or do not.
uint8_t outputs_with(bool covered) {
    OnBoard b;
    uint8_t mask = 0;
    for (size_t o = 0; b && o < config::kNumChannels; ++o) {
        const logic::Look& now = b->outputs[o].now;
        bool has               = now.scene != logic::kNoScene && now.covered == covered;
        for (const int8_t p : b->owner[o])
            has |= p >= 0 && b->covered(o, b->plays[p].desk) == covered;
        if (has) mask |= static_cast<uint8_t>(1u << o);
    }
    return mask;
}
}  // namespace

uint8_t covered_outputs() {
    return outputs_with(true);
}

uint8_t hiding_outputs() {
    return outputs_with(false);
}

// ── Live controls ────────────────────────────────────────────────────────────

void live_ride(Targets on, const OverrideEdit& e, int32_t fade_ms, By by) {
    const logic::Fade f = fade_of(fade_ms);
    if (OnBoard b; b) b->ride(on, e, f, by);
    note_show_change();
}

void live_clear(Targets on) {
    const logic::Fade f = fade_of(kDefaultFade);
    if (OnBoard b; b) b->clear_ride(on, f);
    note_show_change();
}

// Field by field: a blank LiveView to copy from is 1.4 kB of the caller's stack.
void live_view(LiveView& out) {
    OnBoard b;
    for (size_t o = 0; o < config::kNumChannels; ++o)
        out.outputs[o] = b ? b->outputs[o].now.ride : EffectOverride{};
    for (size_t g = 0; g < config::kMaxGroups; ++g)
        out.groups[g] = b ? b->groups[g].now : EffectOverride{};
    out.holds = b ? b->num_holds : 0;
}

int live_store(const char* name, const char** why, bool* wider) {
    *why   = nullptr;
    *wider = false;
    config::ScopedLock lock;  // the places in the banks stay what they are
    logic::Stored st;
    if (OnBoard b; b)
        *why = logic::store_board(*b, name, st);
    else
        *why = "nothing plays";
    if (*why) return -1;
    if (config::num_scenes() >= config::kMaxScenes)
        *why = "scene list full";
    else if (config::num_effects() + st.num_effects > config::kMaxEffects)
        *why = "effect bank full";
    else if (config::num_palettes() + st.num_palettes > config::kMaxPalettes)
        *why = "palette bank full";
    if (*why) return -1;
    for (size_t j = 0; j < st.num_effects; ++j)
        config::add_effect(st.effects[j]);
    for (size_t j = 0; j < st.num_palettes; ++j)
        config::add_palette(st.palettes[j]);
    *wider = st.wider;
    return config::add_scene(st.scene);
}

namespace {

// With the board locked: what its holds add to the blackouts and the strobes.
void publish_holds(const logic::Board& b) {
    uint32_t dark                      = 0;
    uint32_t gdark                     = 0;
    uint8_t hz10[config::kNumChannels] = {};
    uint8_t ghz10[config::kMaxGroups]  = {};
    const auto fastest                 = [](uint8_t& at, uint8_t v) { at = v > at ? v : at; };
    for (size_t i = 0; i < b.num_holds; ++i) {
        const Hold& h      = b.holds[i];
        const uint8_t outs = h.on.everywhere() ? kAllOutputs : h.on.outputs;
        if (h.dark) {
            dark  |= outs;
            gdark |= h.on.groups;
        }
        for (size_t o = 0; o < config::kNumChannels; ++o)
            if ((outs >> o) & 1) fastest(hz10[o], h.strobe_hz10);
        for (size_t g = 0; g < config::kMaxGroups; ++g)
            if ((h.on.groups >> g) & 1) fastest(ghz10[g], h.strobe_hz10);
    }
    g_hold_blackout.store(dark, std::memory_order_relaxed);
    g_hold_gblackout.store(gdark, std::memory_order_relaxed);
    for (size_t o = 0; o < config::kNumChannels; ++o)
        g_hold_strobe[o].store(hz10[o], std::memory_order_relaxed);
    for (size_t g = 0; g < config::kMaxGroups; ++g)
        g_hold_gstrobe[g].store(ghz10[g], std::memory_order_relaxed);
}

}  // namespace

void hold(const Hold& h) {
    const uint32_t now = now_ms();
    if (OnBoard b; b) {
        b->hold(h, now);
        publish_holds(*b);
    }
    note_show_change();
}

void hold_release(uint16_t id) {
    if (OnBoard b; b && b->release_hold(id)) publish_holds(*b);
    note_show_change();
}

namespace {

uint64_t wall_ms() {
    return static_cast<uint64_t>(esp_timer_get_time() / 1000);
}

// The clock at its new pace, from this very moment.
void set_pace() {
    OnBoard b;
    g_clock.run_to(wall_ms());
    g_clock.pace = frozen() ? 0 : (static_cast<uint32_t>(tempo()) << 16) / kTempoAsStored;
}

}  // namespace

void tempo_set(uint16_t bpm10) {
    g_tempo.store(bpm10 > kTempoMax ? kTempoMax : bpm10, std::memory_order_relaxed);
    set_pace();
    note_show_change();
}

uint16_t tempo() {
    return static_cast<uint16_t>(g_tempo.load(std::memory_order_relaxed));
}

void tempo_beat() {
    OnBoard b;
    g_clock.run_to(wall_ms());
    g_clock.beat();
}

void freeze_set(bool on) {
    g_frozen.store(on ? 1 : 0, std::memory_order_relaxed);
    set_pace();
    note_show_change();
}

Clocks clocks() {
    OnBoard b;
    g_clock.run_to(wall_ms());
    return { g_clock.ms(), g_clock.wall + static_cast<uint64_t>(g_clock.flash) };
}

void clocks_keep(const Clocks& lead) {
    OnBoard b;
    g_clock.run_to(wall_ms());
    g_clock.keep(lead.show, lead.flash);
}

bool frozen() {
    return g_frozen.load(std::memory_order_relaxed) != 0;
}

// ── Show control ─────────────────────────────────────────────────────────────

void grand_set(uint16_t level) {
    g_grand.store(level, std::memory_order_relaxed);
    note_show_change();
}

uint16_t grand_master() {
    return g_grand.load(std::memory_order_relaxed);
}

void master_set(uint8_t outputs, uint16_t level) {
    for (size_t o = 0; o < config::kNumChannels; ++o)
        if ((outputs >> o) & 1) g_local_master[o].store(level, std::memory_order_relaxed);
    note_show_change();
}

uint16_t master_local(size_t ch) {
    return ch < config::kNumChannels ? g_local_master[ch].load(std::memory_order_relaxed)
                                     : kMasterFull;
}

uint16_t master_effective(size_t ch) {
    if (ch >= config::kNumChannels) return kMasterFull;
    const uint32_t l = g_local_master[ch].load(std::memory_order_relaxed);
    const uint32_t d = g_dmx_master[ch].load(std::memory_order_relaxed);
    return static_cast<uint16_t>(l * d / kMasterFull * grand_master() / kMasterFull);
}

void group_master_set(uint32_t groups, uint16_t level) {
    for (size_t g = 0; g < config::kMaxGroups; ++g)
        if ((groups >> g) & 1) g_local_gmaster[g].store(level, std::memory_order_relaxed);
    note_show_change();
}

uint16_t group_master_local(size_t group) {
    return group < config::kMaxGroups ? g_local_gmaster[group].load(std::memory_order_relaxed)
                                      : kMasterFull;
}

void blackout_set(uint8_t outputs, bool on) {
    if (on)
        g_local_blackout.fetch_or(outputs, std::memory_order_relaxed);
    else
        g_local_blackout.fetch_and(~static_cast<uint32_t>(outputs), std::memory_order_relaxed);
    note_show_change();
}

void blackout_toggle(uint8_t outputs) {
    const bool any_lit = (g_local_blackout.load(std::memory_order_relaxed) & outputs) != outputs;
    blackout_set(outputs, any_lit);
}

uint8_t blackout_local() {
    return static_cast<uint8_t>(g_local_blackout.load(std::memory_order_relaxed));
}

uint8_t blackout_effective() {
    return static_cast<uint8_t>(g_local_blackout.load(std::memory_order_relaxed) |
                                g_hold_blackout.load(std::memory_order_relaxed) |
                                g_dmx_blackout.load(std::memory_order_relaxed));
}

void group_blackout_set(uint32_t groups, bool on) {
    if (on)
        g_local_gblackout.fetch_or(groups, std::memory_order_relaxed);
    else
        g_local_gblackout.fetch_and(~groups, std::memory_order_relaxed);
    note_show_change();
}

uint32_t group_blackout_local() {
    return g_local_gblackout.load(std::memory_order_relaxed);
}

void strobe_set(uint8_t outputs, uint8_t hz10) {
    if (hz10 > logic::kStrobeMaxHz10) hz10 = logic::kStrobeMaxHz10;
    for (size_t o = 0; o < config::kNumChannels; ++o)
        if ((outputs >> o) & 1) g_local_strobe[o].store(hz10, std::memory_order_relaxed);
    note_show_change();
}

void group_strobe_set(uint32_t groups, uint8_t hz10) {
    if (hz10 > logic::kStrobeMaxHz10) hz10 = logic::kStrobeMaxHz10;
    for (size_t g = 0; g < config::kMaxGroups; ++g)
        if ((groups >> g) & 1) g_local_gstrobe[g].store(hz10, std::memory_order_relaxed);
    note_show_change();
}

uint8_t group_strobe_local(size_t group) {
    return group < config::kMaxGroups ? g_local_gstrobe[group].load(std::memory_order_relaxed) : 0;
}

uint8_t strobe_local(size_t ch) {
    return ch < config::kNumChannels ? g_local_strobe[ch].load(std::memory_order_relaxed) : 0;
}

uint8_t strobe_effective(size_t ch) {
    if (ch >= config::kNumChannels) return 0;
    uint8_t hz10 = 0;  // the fastest wins
    for (const uint8_t v : { g_local_strobe[ch].load(std::memory_order_relaxed),
                             g_dmx_strobe[ch].load(std::memory_order_relaxed),
                             g_hold_strobe[ch].load(std::memory_order_relaxed) })
        if (v > hz10) hz10 = v;
    return hz10;
}

// ── Control universe ─────────────────────────────────────────────────────────

bool control_live() {
    if (g_ctrl_slot == logic::kNoSlot || !config::get_control().enabled) return false;
    const int64_t last = g_ctrl_last_us.load(std::memory_order_relaxed);
    return last != 0 && esp_timer_get_time() - last < kControlTimeoutUs;
}

int control_universe() {
    const auto& c = config::get_control();
    return c.enabled ? static_cast<int>(c.universe) : -1;
}

int control_pool_slot() {
    return g_ctrl_slot == logic::kNoSlot ? -1 : static_cast<int>(g_ctrl_slot);
}

int64_t control_last_rx_ms_ago() {
    const int64_t last = g_ctrl_last_us.load(std::memory_order_relaxed);
    return last == 0 ? -1 : (esp_timer_get_time() - last) / 1000;
}

int effect_for_dmx_value(uint8_t v) {
    return logic::effect_from_dmx(v);
}

int16_t take_fseq_request() {
    return static_cast<int16_t>(g_fseq_request.exchange(kFseqNoRequest, std::memory_order_acq_rel));
}

namespace {
// Tells the board who wins, and which outputs receive pixels; its count of
// live looks that ended.
uint32_t rank_sources() {
    logic::Ranks r;
    const auto& g  = config::get_global();
    r.order        = config::priority_order(g);
    r.desk         = control_live();
    const auto now = static_cast<int64_t>(esp_timer_get_time());
    for (size_t o = 0; o < config::kNumChannels; ++o) {
        const int64_t last = g_last_activity_us[o].load(std::memory_order_relaxed);
        if (last > 0 && now - last < kPixelsHoldUs &&
            !logic::failsafe_due(last, now, g.failsafe_timeout_s))
            r.pixels |= static_cast<uint8_t>(1u << o);
    }
    const logic::Fade f = fade_of(kDefaultFade);
    OnBoard b;
    if (!b) return 0;
    b->rank(r, f);
    return b->live_ends;
}
}  // namespace

void update_show_control() {
    const uint32_t live_ends = rank_sources();
    const bool live          = control_live();
    if (!live) {
        if (g_ctrl_was_live) {
            // Never leave the rig dark or strobing because a cable came out;
            // the fade time goes back to the configured one.
            for (size_t o = 0; o < config::kNumChannels; ++o) {
                g_dmx_master[o].store(kMasterFull, std::memory_order_relaxed);
                g_dmx_strobe[o].store(0, std::memory_order_relaxed);
            }
            g_dmx_blackout.store(0, std::memory_order_relaxed);
            g_dmx_fade_ms.store(-1, std::memory_order_relaxed);
            for (auto& m : g_gmaster)
                m = kMasterFull;
            g_gblackout     = 0;
            g_ctrl_was_live = false;
            ESP_LOGW(TAG, "control universe lost: master/blackout/strobe released");
        }
        // Scene overrides survive a lost signal (the look holds), but not the
        // control universe being switched off.
        if (!config::get_control().enabled) {
            for (auto& o : g_ovr)
                o = EffectOverride{};
            for (auto& o : g_govr)
                o = EffectOverride{};
        }
        return;
    }
    const auto& c        = config::get_control();
    const uint8_t* front = g_uni_front.load(std::memory_order_acquire) +
                           static_cast<size_t>(g_ctrl_slot) * kUniverseSize;
    static logic::ControlEval ev;
    logic::evaluate_control(c, front, kUniverseSize, ev);

    for (size_t o = 0; o < config::kNumChannels; ++o) {
        g_dmx_master[o].store(ev.master[o], std::memory_order_relaxed);
        g_dmx_strobe[o].store(ev.strobe_hz10[o], std::memory_order_relaxed);
        g_ovr[o] = ev.ovr[o];
    }
    g_dmx_blackout.store(ev.blackout, std::memory_order_relaxed);
    g_dmx_fade_ms.store(ev.fade_ms, std::memory_order_relaxed);
    for (size_t gi = 0; gi < config::kMaxGroups; ++gi) {
        g_govr[gi]    = ev.govr[gi];
        g_gmaster[gi] = ev.gmaster[gi];
    }
    g_gblackout = ev.gblackout;

    // Another order of priorities reads them afresh, as when the desk appears.
    const uint8_t order = config::priority_order(config::get_global());
    const bool first    = !g_ctrl_was_live || order != g_ctrl_order;
    const bool vacated  = live_ends != g_ctrl_ends && live_over_desk();
    g_ctrl_order        = order;
    g_ctrl_ends         = live_ends;
    for (uint8_t i = 0; i < ev.n_scene; ++i) {
        const uint8_t band = ev.scene_band[i];
        const bool moved   = first || band != g_ctrl_prev_band[i];
        if (!moved && !vacated) continue;
        g_ctrl_prev_band[i] = band;
        const int group     = ev.scene_group[i];
        if (group >= static_cast<int>(config::get_groups().count)) continue;
        Targets on;
        if (group >= 0)
            on.groups = 1u << group;
        else if (ev.scene_mask[i] != kAllOutputs)
            on.outputs = ev.scene_mask[i];
        if (band == 0) {
            if (moved && !first) scene_stop_at(on, kDefaultFade, By::Desk);
        } else if (band - 1u < config::num_scenes()) {
            const logic::Fade f = fade_of(kDefaultFade);
            const Outline alone;
            if (OnBoard b; b)
                warn_no_slot(b->start_scene(band - 1u, on, f, &alone, By::Desk, !moved));
            note_show_change();
        }
    }
    if (ev.fseq_band >= 0 && (first || ev.fseq_band != g_ctrl_prev_fseq)) {
        if (ev.fseq_band > 0)
            g_fseq_request.store(static_cast<int16_t>(ev.fseq_band - 1), std::memory_order_release);
        else if (!first)
            g_fseq_request.store(kFseqStopRequest, std::memory_order_release);
        g_ctrl_prev_fseq = ev.fseq_band;
    }
    g_ctrl_was_live = true;
}

namespace {

// The network's view of the output into `buf`: its pixels decoded from the
// universes, or — in DMX control mode — its fixtures drawn from their channels.
void decode_live(size_t ch, const config::ChannelConfig& cc, uint8_t* buf) {
    auto universe = [](uint16_t u) { return universe_front_buffer_for(u); };
    // Its pixels, then its fixtures over them — or alone on a dark strip. An
    // output driven neither way shows nothing of its own (scenes still play).
    const bool pixels = config::pixel_mapped(cc);
    if (pixels)
        logic::decode_pixels(buf, kMaxBytesPerChan, cc, universe);
    else if (!config::fixture_controlled(cc))
        std::memset(buf, 0, logic::channel_total_bytes(cc));
    if (config::fixture_controlled(cc))
        logic::render_fixtures(
            buf, kMaxBytesPerChan, cc, config::get_profiles(),
            logic::FrameTime{ g_wall_ms, g_show_ms }, universe,
            [](size_t index, config::Effect& e) { return config::copy_effect(index, e); }, pixels,
            g_fix_fx[ch], g_fx_scratch);
}

// The desk's pick of a look on an output or a group — its Effect (bank),
// Generator and Palette channels — as a LookFade id, and back.
int32_t desk_look(const EffectOverride& o) {
    return static_cast<uint8_t>(o.bank + 1) | (static_cast<uint8_t>(o.generator + 1) << 8) |
           (static_cast<uint8_t>(o.palette + 1) << 16);
}
EffectOverride with_look(EffectOverride o, int32_t look) {
    o.bank      = static_cast<int16_t>((look & 0xFF) - 1);
    o.generator = static_cast<int16_t>(((look >> 8) & 0xFF) - 1);
    o.palette   = static_cast<int16_t>(((look >> 16) & 0xFF) - 1);
    return o;
}
uint16_t look_fade_ms() {
    const uint32_t ms = scene_fade_ms();
    return static_cast<uint16_t>(ms < 0xFFFF ? ms : 0xFFFF);
}

// Where the motion `key` is in the place whose clocks are `own`. A place that
// `joins` it with a new look, or left it a while ago, falls in step with the
// first one already on it: speeds ridden before then did not take them apart.
logic::FxTime place_time(logic::FxClock (&own)[4], uint32_t key, bool joins,
                         const config::Effect& e) {
    logic::FxClock& c = logic::clock_slot(own, 4, key);
    const auto on_it  = [&](const logic::FxClock& at) {
        return at.live && at.key == key && g_show_ms - at.at <= logic::kFxClockIdleMs;
    };
    const auto lead_of = [&](const auto& places) {
        for (const auto& place : places)
            for (const auto& at : place)
                if (on_it(at)) return &at;
        return static_cast<const logic::FxClock*>(nullptr);
    };
    if (joins || !on_it(c)) {
        const logic::FxClock* lead = lead_of(g_out_clock);
        if (!lead) lead = lead_of(g_play_clock);
        if (lead) c = *lead;
    }
    return logic::clock_tick(c, key, e, g_show_ms);
}

// The stage, for a look that crosses it.
const stage::Stage* stage_now() {
    if (std::memcmp(&g_within, &g_frame->within, sizeof(g_within)) != 0) {
        g_within = g_frame->within;
        stage::stand_within(*g_stage, g_within.corner, g_within.count);
    }
    return g_stage;
}

// What the desk and the live controls ask of a place together, value by value.
EffectOverride asked(const EffectOverride& desk, const EffectOverride& live) {
    return config::outranks(g_frame->ranks.order, config::Source::Live, config::Source::Desk)
             ? layered(live, desk)
             : layered(desk, live);
}

// `d` on output `ch`, into `buf`.
void fill_output(size_t ch, const config::ChannelConfig& cc, const logic::Drawn& d, bool joins,
                 uint8_t* buf) {
    stage::fill_output(buf, kMaxBytesPerChan, cc, led::bytes_per_pixel(cc.protocol), ch, d.effect,
                       d.mode, d.across, place_time(g_out_clock[ch], d.motion, joins, d.effect),
                       stage::crosses(d.across, d.effect) ? stage_now() : nullptr, g_lines);
}

// Output `ch` playing `look` into `buf`, in the desk's pick `desk` with its
// other overrides and the live controls'; false when that is nothing.
bool draw_look(size_t ch, const config::ChannelConfig& cc, const logic::Look& look, int32_t desk,
               bool joins, uint8_t* buf) {
    logic::Drawn d;
    if (!logic::resolve(look.scene, look.part, ch, -1, asked(with_look(g_ovr[ch], desk), look.ride),
                        d))
        return false;
    fill_output(ch, cc, d, joins, buf);
    return true;
}

// One source into `buf`: the scene or the live look of `look` when it has
// something for the output, else the live path — FSEQ, failsafe or the decoded
// universes.
void render_source(size_t ch, const config::ChannelConfig& cc, const logic::Look& look, bool joins,
                   uint8_t* buf) {
    const uint8_t bpp         = led::bytes_per_pixel(cc.protocol);
    const auto now            = static_cast<uint32_t>(g_wall_ms);
    const logic::LookFade& lf = g_out_look[ch];
    if (!look.covered && draw_look(ch, cc, look, lf.shown, joins, buf)) {
        if (logic::look_fading(lf, now) && draw_look(ch, cc, look, lf.from, joins, g_fx_scratch))
            logic::blend_into(buf, g_fx_scratch, static_cast<size_t>(cc.pixel_count) * bpp,
                              logic::fade_weight(now - lf.start, lf.len));
        return;
    }

    // FSEQ playback: data is already in the universe banks via inject_universe().
    // Suppress the failsafe check while FSEQ is active so a seek/block-load
    // pause doesn't momentarily blackout channels that are being played back.
    if (g_fseq_active.load(std::memory_order_relaxed)) {
        decode_live(ch, cc, buf);
        return;
    }

    // Signal-loss failsafe: a channel silent past the timeout stops decoding
    // (stale) universes and emits the fallback instead. Hold mode never gets
    // here — stale decode IS the hold.
    const auto& g = config::get_global();
    if (g.failsafe_mode != config::kFailsafeHold &&
        logic::failsafe_due(g_last_activity_us[ch].load(std::memory_order_relaxed),
                            esp_timer_get_time(), g.failsafe_timeout_s)) {
        // Mode "scene": play the configured scene's effect on the lost channel —
        // only on the channels the scene targets; the others black out.
        logic::Drawn d;
        if (g.failsafe_mode == config::kFailsafeScene &&
            logic::resolve(g.failsafe_scene, logic::kSteadyPart, ch, -1, EffectOverride{}, d)) {
            fill_output(ch, cc, d, joins, buf);
            return;
        }
        const uint8_t mode = g.failsafe_mode == config::kFailsafeScene ? config::kFailsafeBlackout
                                                                       : g.failsafe_mode;
        logic::fill_failsafe_pattern(buf, kMaxBytesPerChan, cc.pixel_count, bpp, mode, g.failsafe_r,
                                     g.failsafe_g, g.failsafe_b);
        logic::white_of_fixtures(buf, cc, bpp);
        return;
    }

    decode_live(ch, cc, buf);
}

// Play `p` along its group's strip into `strip`, ridden by `ride` and the
// desk's overrides on that group, in its pick `desk`; false when the scene has
// no part there.
bool draw_play(size_t p, const EffectOverride& ride, int32_t desk, bool joins, uint8_t* strip) {
    const logic::Play& pl = g_frame->plays[p];
    logic::Drawn d;
    if (!logic::resolve(pl.scene, pl.part, 0, pl.group,
                        asked(with_look(g_govr[pl.group], desk), ride), d))
        return false;
    const config::FixtureGroup& g = g_group_r[p];
    const auto span               = [&](size_t m) {
        return g_spans_r[g.members[m].output][g.members[m].fixture];
    };
    return stage::fill_group(strip, kMaxStripPx * 3, g, g_play_lens[p], span, d.effect, d.mode,
                             d.across, place_time(g_play_clock[p], d.motion, joins, d.effect),
                             stage::crosses(d.across, d.effect) ? stage_now() : nullptr,
                             g_lines) > 0;
}

// The same with the desk's last pick fading out of it.
bool render_play(size_t p, const EffectOverride& ride, bool joins, size_t bytes, uint8_t* strip) {
    const logic::LookFade& lf = g_play_look[p];
    const auto now            = static_cast<uint32_t>(g_wall_ms);
    if (!draw_play(p, ride, lf.shown, joins, strip)) return false;
    if (logic::look_fading(lf, now) && draw_play(p, ride, lf.from, joins, g_play_scratch))
        logic::blend_into(strip, g_play_scratch, bytes, logic::fade_weight(now - lf.start, lf.len));
    return true;
}

// The frame's time, with the board locked; after a jump of the show clock, every
// place in step with it.
void tick_clocks() {
    g_clock.run_to(wall_ms());
    if (g_clock.jumped) {
        g_clock.jumped = false;
        for (auto& place : g_out_clock)
            for (auto& c : place)
                c.live = false;
        for (auto& place : g_play_clock)
            for (auto& c : place)
                c.live = false;
        for (auto* fixtures : g_fix_fx)
            for (size_t f = 0; f < config::kMaxFixtures; ++f)
                for (auto& c : fixtures[f].clock)
                    c.live = false;
    }
    g_wall_ms  = g_clock.wall;
    g_show_ms  = g_clock.ms();
    g_flash_ms = g_clock.wall + static_cast<uint64_t>(g_clock.flash);
}

// Apart from frame_begin: an output is 0.4 kB, off the stack before a play is drawn.
[[gnu::noinline]] void measure_outputs() {
    for (size_t o = 0; o < config::kNumChannels; ++o)
        logic::fixture_spans(effective_channel(o), g_spans_r[o]);
}

// Render task, at the first output a frame draws: its time, its copy of the
// board with what is held down on it, the fixture spans of every output, and
// each play's strip drawn once.
void frame_begin() {
    g_frame_due = false;
    g_drawn     = 0;
    {
        OnBoard b;
        tick_clocks();  // with the board locked: nothing on it is of later
        if (b->drop_stale_holds(static_cast<uint32_t>(g_wall_ms))) {
            publish_holds(*b);
            note_show_change();
        }
        *g_frame = *b;
        b->frame_taken(static_cast<uint32_t>(g_wall_ms));
    }
    const auto now = static_cast<uint32_t>(g_wall_ms);
    g_frame->apply_holds(now);

    measure_outputs();
    const auto& groups = config::get_groups();
    for (size_t p = 0; p < kMaxPlays; ++p) {
        const logic::Play& pl = g_frame->plays[p];
        const bool joins      = pl.group != g_play_was[p].group ||
                           !logic::same_source(pl, g_play_was[p]);
        if (joins) g_play_look[p] = logic::LookFade{};  // no fade from the last play's
        g_play_was[p] = pl;
        g_play_ok[p]  = false;
        if (pl.scene == logic::kNoScene || pl.group < 0 || pl.group >= groups.count) continue;
        g_group_r[p]  = groups.groups[pl.group];
        const auto& g = g_group_r[p];
        uint32_t at   = 0;
        for (size_t m = 0; m < g.count; ++m) {
            const auto& r      = g.members[m];
            g_play_offs[p][m]  = at;
            g_play_lens[p][m]  = g_spans_r[r.output][r.fixture].count;
            at                += g_play_lens[p][m];
        }
        // The desk's look on this group, faded from the last over the scene
        // fade time, and the live controls'.
        logic::look_tick(g_play_look[p], desk_look(g_govr[pl.group]), look_fade_ms(), now);
        const auto& ride     = g_frame->groups[pl.group];
        const size_t bytes   = static_cast<size_t>(at) * 3;
        const uint32_t since = now - ride.since;
        g_play_ok[p]         = render_play(p, ride.now, joins, bytes, g_play_strip[p]);
        if (g_play_ok[p] && since < ride.fade &&
            render_play(p, ride.from, joins, bytes, g_play_from))
            logic::blend_into(g_play_strip[p], g_play_from, bytes,
                              logic::fade_weight(since, ride.fade));
    }
}

// The plays' slices over output `ch`, then the per-fixture crossfades from
// what each changed fixture showed (`last`: the output's last picture).
void overlay_plays(size_t ch, uint8_t* dst, const uint8_t* last, uint8_t bpp) {
    const auto now = static_cast<uint32_t>(g_wall_ms);
    for (size_t f = 0; f < config::kMaxFixtures; ++f) {
        const logic::Span& sp = g_spans_r[ch][f];
        if (sp.count == 0) continue;
        const size_t at     = static_cast<size_t>(sp.first) * bpp;
        const size_t bytes  = static_cast<size_t>(sp.count) * bpp;
        const uint16_t fade = g_frame->fix_fade[ch][f];
        if (fade != logic::kNoFadeReq) {  // its owner changed: fade from what it shows
            g_fix_fade_len[ch][f]   = fade;
            g_fix_fade_start[ch][f] = now;
            std::memcpy(g_fix_snap[ch] + at, last + at, bytes);
        }
        const int8_t p = g_frame->owner[ch][f];
        if (p >= 0 && g_play_ok[p] && !g_frame->covered(ch, g_frame->plays[p].desk)) {
            const auto& g = g_group_r[p];
            for (size_t m = 0; m < g.count; ++m)
                if (g.members[m].output == ch && g.members[m].fixture == f) {
                    logic::put_member(dst, bpp, sp, g_play_strip[p] + g_play_offs[p][m] * 3,
                                      g_play_lens[p][m]);
                    const uint32_t put = g_play_lens[p][m] < sp.count ? g_play_lens[p][m]
                                                                      : sp.count;
                    logic::white_from_rgb(dst + at, put, bpp, sp.white);
                    break;
                }
        }
        const uint16_t len = g_fix_fade_len[ch][f];
        if (len) {
            const uint32_t elapsed = now - g_fix_fade_start[ch][f];
            if (elapsed < len)
                logic::blend_into(dst + at, g_fix_snap[ch] + at, bytes,
                                  logic::fade_weight(elapsed, len));
            else
                g_fix_fade_len[ch][f] = 0;
        }
    }
}

// identify_fixtures' blink on output `ch`, over whatever it shows.
void overlay_identify(size_t ch, const config::ChannelConfig& cc, uint8_t* dst) {
    const uint32_t which = g_identify_fix[ch].load(std::memory_order_acquire);
    if (!which) return;
    const uint32_t since = static_cast<uint32_t>(esp_timer_get_time() / 1000) -
                           g_identify_fix_t0_ms.load(std::memory_order_relaxed);
    if (since >= kIdentifyBlinks * kIdentifyPeriodMs) {
        g_identify_fix[ch].store(0, std::memory_order_relaxed);
        return;
    }
    const uint8_t level = since % kIdentifyPeriodMs < kIdentifyPeriodMs / 2 ? 255 : 0;
    const uint8_t bpp   = led::bytes_per_pixel(cc.protocol);
    for (size_t f = 0; f < config::kMaxFixtures; ++f) {
        if (which != kWholeOutput && !((which >> f) & 1)) continue;
        const logic::Span& sp = g_spans_r[ch][f];
        uint8_t* at           = dst + static_cast<size_t>(sp.first) * bpp;
        std::memset(at, level, static_cast<size_t>(sp.count) * bpp);
        logic::white_from_rgb(at, sp.count, bpp, sp.white);
    }
}

// Dims `n` bytes at `at` of output `ch`, whose picture `dst` of `bytes` is kept
// first: a crossfade starts from it, and a master over it would count twice.
void dim(size_t ch, const uint8_t* dst, size_t bytes, uint8_t* at, size_t n, uint16_t level) {
    if (level == kMasterFull) return;
    if (!((g_dimmed >> ch) & 1)) {
        std::memcpy(g_undimmed[ch], dst, bytes);
        g_dimmed |= static_cast<uint8_t>(1u << ch);
    }
    logic::apply_master(at, n, level);
}

// The groups' levels, blackouts and strobes over their bars on output `ch`.
void dim_groups(size_t ch, uint8_t* dst, size_t bytes, uint8_t bpp) {
    const auto& groups  = config::get_groups();
    const uint32_t dark = g_gblackout | g_local_gblackout.load(std::memory_order_relaxed) |
                          g_hold_gblackout.load(std::memory_order_relaxed);
    for (size_t gi = 0; gi < groups.count; ++gi) {
        const uint8_t live = g_local_gstrobe[gi].load(std::memory_order_relaxed);
        const uint8_t held = g_hold_gstrobe[gi].load(std::memory_order_relaxed);
        uint32_t level     = g_gmaster[gi];
        level              = level * group_master_local(gi) / kMasterFull;
        if (((dark >> gi) & 1) || !logic::strobe_lit(g_flash_ms, live > held ? live : held))
            level = 0;
        const auto& g = groups.groups[gi];
        for (size_t m = 0; m < g.count; ++m) {
            if (g.members[m].output != ch) continue;
            const logic::Span& sp = g_spans_r[ch][g.members[m].fixture];
            dim(ch, dst, bytes, dst + static_cast<size_t>(sp.first) * bpp,
                static_cast<size_t>(sp.count) * bpp, static_cast<uint16_t>(level));
        }
    }
}

// Output `ch`, into its back buffer `dst`.
[[gnu::noinline]] void draw_output(size_t ch, uint8_t* dst) {
    const config::ChannelConfig cc = effective_channel(ch);

    // A DMX512 port is the copy of a universe, whatever the show does: the last
    // values when nobody sends it any more.
    if (led::is_dmx(cc.protocol)) {
        static_assert(kUniverseSize <= kMaxBytesPerChan);
        logic::port_slots(dst, cc, universe_front_buffer_for(cc.universe_start));
        return;
    }

    // Identify blink: top priority — it answers "which strip is this?".
    if (identify_channel() == static_cast<int>(ch)) {
        const uint8_t bpp = led::bytes_per_pixel(cc.protocol);
        const uint8_t lvl = identify_lit() ? 255 : 0;  // 2 Hz blink, starting lit
        logic::fill_failsafe_pattern(dst, kMaxBytesPerChan, cc.pixel_count, bpp,
                                     config::kFailsafeColor, lvl, lvl, lvl);
        logic::white_of_fixtures(dst, cc, bpp);
        return;
    }

    const uint32_t preview = g_pixel_preview.load(std::memory_order_relaxed);
    if ((preview >> 16) == ch) {
        const uint16_t count = static_cast<uint16_t>(preview & 0xFFFFu);
        // Consume any owed shrink-erase here so exactly this frame carries the
        // black tail; the emit count is published for the output stage to size
        // the emission so the dropped LEDs are actually clocked out once.
        const auto erase = static_cast<uint16_t>(
            g_preview_erase.exchange(0, std::memory_order_relaxed));
        const uint16_t emit      = erase > count ? erase : count;
        const bool edit          = g_preview_gaps_on.load(std::memory_order_acquire);
        const led::PixelGap* gps = edit ? g_preview_gaps : cc.gaps;
        const size_t ngaps       = led::gap_count(gps, led::kMaxPixelGaps);
        // The ruler is written in physical order (gaps painted in place), so
        // the output stage emits the physical count with no gap mapping.
        const uint32_t phys = led::physical_count(emit, gps, ngaps);
        g_preview_emit_next.store(
            static_cast<uint16_t>(phys < kMaxPixelsPerChan ? phys : kMaxPixelsPerChan),
            std::memory_order_relaxed);
        logic::fill_preview_pattern(dst, kMaxBytesPerChan, count, emit,
                                    led::bytes_per_pixel(cc.protocol), gps, ngaps);
        return;
    }

    // The crossfades keep a 32-bit stamp — a difference, so its wrap is harmless.
    const logic::Board::Output& out = g_frame->outputs[ch];
    const auto now                  = static_cast<uint32_t>(g_wall_ms);
    const uint8_t bpp               = led::bytes_per_pixel(cc.protocol);
    const size_t bytes              = static_cast<size_t>(cc.pixel_count) * bpp;
    const uint8_t* last  = (g_dimmed >> ch) & 1 ? g_undimmed[ch] : pixel_front_buffer(ch);
    const uint32_t since = now - out.since;
    const bool turned    = g_out_turn[ch] != out.turns;
    g_out_turn[ch]       = out.turns;
    if (since < out.fade && out.halfway && g_snap_turn[ch] != out.turns) {
        std::memcpy(g_out_snap[ch], last, bytes);
        g_snap_turn[ch] = out.turns;
    }
    // The desk's look on this output, faded from the last over the scene fade.
    logic::look_tick(g_out_look[ch], desk_look(g_ovr[ch]), look_fade_ms(), now);
    render_source(ch, cc, out.now, turned, dst);
    // Crossfade from what the output showed before.
    if (since < out.fade) {
        if (!out.halfway) render_source(ch, cc, out.from, false, g_scratch);
        logic::blend_into(dst, out.halfway ? g_out_snap[ch] : g_scratch, bytes,
                          logic::fade_weight(since, out.fade));
    }

    // Scenes on groups: their fixtures, over whatever the output shows.
    overlay_plays(ch, dst, last, bpp);

    // Show control last: it dims whatever the output renders.
    g_dimmed &= static_cast<uint8_t>(~(1u << ch));
    dim_groups(ch, dst, bytes, bpp);
    const bool dark = ((blackout_effective() >> ch) & 1) ||
                      !logic::strobe_lit(g_flash_ms, strobe_effective(ch));
    dim(ch, dst, bytes, dst, bytes, dark ? 0 : master_effective(ch));
    overlay_identify(ch, cc, dst);
}

}  // namespace

bool decode_pixels_for_channel(size_t ch) {
    if (ch >= config::kNumChannels) return false;
    uint8_t* dst = pixel_back_buffer(ch);
    if (!dst) return false;
    if (g_frame_due || ((g_drawn >> ch) & 1)) frame_begin();
    g_drawn |= static_cast<uint8_t>(1u << ch);
    draw_output(ch, dst);
    return true;
}

namespace {
uint16_t emitted_leds(const config::ChannelConfig& cc) {
    return logic::emitted_leds(cc, led::kPclkHz, config::get_global().refresh_rate_hz,
                               led::kMaxSamplesPerFrame);
}
}  // namespace

bool is_channel_capacity_ok(size_t ch) {
    if (ch >= config::kNumChannels) return false;
    return g_channel_capacity_ok[ch];
}

void validate_capacity() {
    const uint8_t refresh = config::get_global().refresh_rate_hz;
    if (refresh == 0) return;

    for (size_t ch = 0; ch < config::kNumChannels; ++ch) {
        const auto& cc            = config::get_channel(ch);
        const uint32_t leds       = config::fixtures_end(cc);
        const uint16_t emitted    = emitted_leds(cc);
        const bool ok             = emitted >= leds;
        g_channel_capacity_ok[ch] = ok;
        if (!ok) {
            ESP_LOGW(TAG, "ch %zu: %u LEDs requested, %u sent at %u Hz (proto=%d)", ch,
                     static_cast<unsigned>(leds), static_cast<unsigned>(emitted),
                     static_cast<unsigned>(refresh), static_cast<int>(cc.protocol));
        }
    }
}

uint16_t channel_max_pixels(size_t ch) {
    if (ch >= config::kNumChannels) return 0;
    const uint8_t refresh = config::get_global().refresh_rate_hz;
    return logic::max_live_pixels_for(config::get_channel(ch), led::kPclkHz, refresh,
                                      led::kMaxSamplesPerFrame);
}

config::ChannelConfig effective_channel(size_t ch) {
    config::ChannelConfig cc = config::get_channel(ch < config::kNumChannels ? ch : 0);
    config::cut_wire(cc, emitted_leds(cc));
    return cc;
}

namespace {
// The V2 shield has one clock for its eight outputs: that of the slowest strip.
uint32_t clock_on_the_wire(const config::ChannelConfig& cc) {
    uint32_t hz = cc.clock_hz;
    if (!config::shield_v2_wired() || !led::is_clocked(cc.protocol)) return hz;
    for (size_t i = 0; i < config::kNumChannels; ++i) {
        const config::ChannelConfig& other = config::get_channel(i);
        if (led::is_clocked(other.protocol) && other.clock_hz < hz) hz = other.clock_hz;
    }
    return hz;
}
}  // namespace

led::ChannelDesc wire_desc(size_t ch) {
    // The stored record, not a copy: the description points into it.
    const config::ChannelConfig& cc = config::get_channel(ch);
    led::ChannelDesc d              = logic::desc_of(cc);
    d.pixel_count                   = emitted_leds(cc);
    d.clock_hz                      = clock_on_the_wire(cc);
    if (led::is_line(cc.protocol)) d.line = &config::get_line(ch);

    // Pixel-count preview: emit the physical LED count decode published — the
    // lit count, or larger on the one frame a shrink blanks the dropped tail.
    // Neutralize per-channel transforms (color_order stays so the ruler's
    // colours land right) so LED N on the wire is LED N on the screen.
    if (pixel_preview_channel() == static_cast<int>(ch)) {
        d.pixel_count = preview_emit_count();
        d.fixtures    = nullptr;
        d.gaps        = nullptr;  // the ruler already paints the gaps in place
        d.gap_count   = 0;
    }
    return d;
}

uint64_t frame_emit_us() {
    uint64_t longest = 0;
    for (size_t ch = 0; ch < config::kNumChannels; ++ch) {
        led::ChannelDesc d = logic::desc_of(config::get_channel(ch));
        d.pixel_count      = emitted_leds(config::get_channel(ch));
        const uint64_t t   = logic::wire_time_us(d, led::kPclkHz);
        if (t > longest) longest = t;
    }
    return longest;
}

namespace {
// Every output a pool slot feeds received data now.
void note_slot_activity(uint16_t slot) {
    const int64_t now = esp_timer_get_time();
    for (size_t ch = 0; ch < config::kNumChannels; ++ch)
        if (g_slot_chans[slot] & (1u << ch))
            g_last_activity_us[ch].store(now, std::memory_order_relaxed);
}
}  // namespace

int channel_for_universe(uint16_t universe_number) {
    const uint16_t slot = slot_for_universe(universe_number);
    if (slot == logic::kNoSlot || g_slot_chans[slot] == 0) return -1;
    for (int ch = 0; ch < static_cast<int>(config::kNumChannels); ++ch)  // the lowest
        if (g_slot_chans[slot] & (1u << ch)) return ch;
    return -1;
}

void note_universe_activity(uint16_t universe_number) {
    const uint16_t slot = slot_for_universe(universe_number);
    if (slot == logic::kNoSlot) return;
    note_slot_activity(slot);
}

void note_channel_activity(size_t channel_index) {
    if (channel_index >= config::kNumChannels) return;
    g_last_activity_us[channel_index].store(esp_timer_get_time(), std::memory_order_relaxed);
}

bool is_channel_active(size_t channel_index) {
    if (channel_index >= config::kNumChannels) return false;
    const int64_t last = g_last_activity_us[channel_index].load(std::memory_order_relaxed);
    if (last == 0) return false;
    return (esp_timer_get_time() - last) < kActivityWindowUs;
}

bool is_channel_failsafe(size_t channel_index) {
    if (channel_index >= config::kNumChannels) return false;
    const auto& g = config::get_global();
    if (g.failsafe_mode == config::kFailsafeHold) return false;
    if (led::is_dmx(config::get_channel(channel_index).protocol)) return false;  // it holds
    return logic::failsafe_due(g_last_activity_us[channel_index].load(std::memory_order_relaxed),
                               esp_timer_get_time(), g.failsafe_timeout_s);
}

void note_universe_terminated(uint16_t universe_number) {
    const uint16_t slot = slot_for_universe(universe_number);
    if (slot == logic::kNoSlot) return;
    // Age the timestamp far into the past: still "was active once" (non-zero),
    // but past any timeout whatever the uptime — ageing it to boot+1 µs left a
    // stream terminated within the first failsafe_timeout_s of uptime ignored.
    // Every output the universe feeds (compact patching can share one).
    for (size_t ch = 0; ch < config::kNumChannels; ++ch)
        if ((g_slot_chans[slot] & (1u << ch)) &&
            g_last_activity_us[ch].load(std::memory_order_relaxed) != 0)
            g_last_activity_us[ch].store(kTerminatedUs, std::memory_order_relaxed);
}

// Seed a pool slot in the back bank from the front bank the first time it is
// written after a swap, and mark it dirty so the next swap actually happens.
// The back bank is whichever one the front pointer is not on. Call with
// g_uni_swap_mux held, so the answer cannot go stale before it is used.
uint8_t* back_bank_locked() {
    return g_uni_front.load(std::memory_order_relaxed) == g_uni_bank_a ? g_uni_bank_b
                                                                       : g_uni_bank_a;
}

// Seed a pool slot in the back bank from the front bank the first time it is
// written after a swap, and mark it dirty so the next swap actually happens.
// Call with g_uni_swap_mux held.
void prepare_back_slot(uint16_t slot, uint8_t* back) {
    const uint32_t bit = 1u << (slot % 32);
    if (g_uni_dirty[slot / 32].fetch_or(bit, std::memory_order_acq_rel) & bit) return;
    const uint8_t* front = g_uni_front.load(std::memory_order_relaxed);
    const size_t base    = static_cast<size_t>(slot) * kUniverseSize;
    memcpy(back + base, front + base, kUniverseSize);
}

bool write_universe_from_source(uint16_t universe_number, const uint8_t* data, size_t len,
                                uint32_t source_id, int64_t timeout_us) {
    if (!data || !g_merge_staging || !g_uni_swap_mux) return false;
    const uint16_t slot = slot_for_universe(universe_number);
    if (slot == logic::kNoSlot) return false;
    const bool ltp = config::get_global().merge_mode == config::kMergeLtp;

    // Seed + ingest under the swap lock: a swap landing between resolving the
    // back bank and finishing the write would put this frame into the bank the
    // decode is reading.
    xSemaphoreTake(g_uni_swap_mux, portMAX_DELAY);
    uint8_t* back = back_bank_locked();
    prepare_back_slot(slot, back);
    const bool ok = logic::merge_ingest(
        g_merge[slot], g_merge_staging + static_cast<size_t>(slot) * 2 * kUniverseSize,
        back + static_cast<size_t>(slot) * kUniverseSize, data, len, source_id, ltp,
        esp_timer_get_time(), timeout_us);
    xSemaphoreGive(g_uni_swap_mux);
    if (ok && slot == g_ctrl_slot)
        g_ctrl_last_us.store(esp_timer_get_time(), std::memory_order_relaxed);
    return ok;
}

void merge_drop_source(uint16_t universe_number, uint32_t source_id) {
    const uint16_t slot = slot_for_universe(universe_number);
    if (slot == logic::kNoSlot) return;
    logic::merge_drop(g_merge[slot], source_id);
}

void merge_reset_universe(uint16_t universe_number) {
    const uint16_t slot = slot_for_universe(universe_number);
    if (slot == logic::kNoSlot) return;
    std::memset(&g_merge[slot], 0, sizeof(g_merge[slot]));
}

void merge_cancel_all() {
    std::memset(g_merge, 0, sizeof(g_merge));
}

bool is_channel_merging(size_t channel_index) {
    if (channel_index >= config::kNumChannels) return false;
    const int64_t now = esp_timer_get_time();
    for (uint16_t slot = 0; slot < g_slots_used; ++slot) {
        if (!(g_slot_chans[slot] & (1u << channel_index))) continue;
        logic::MergeState m = g_merge[slot];
        logic::merge_expire(m, now, kArtnetMergeTimeoutUs);
        if (logic::merge_active_count(m) == 2) return true;
    }
    return false;
}

bool is_universe_merging(uint16_t universe_number) {
    const uint16_t slot = slot_for_universe(universe_number);
    if (slot == logic::kNoSlot) return false;
    logic::MergeState m = g_merge[slot];
    logic::merge_expire(m, esp_timer_get_time(), kArtnetMergeTimeoutUs);
    return logic::merge_active_count(m) == 2;
}

const uint8_t* universe_front_buffer_for(uint16_t universe_number) {
    const uint16_t slot = slot_for_universe(universe_number);
    if (slot == logic::kNoSlot) return nullptr;
    return g_uni_front.load(std::memory_order_acquire) + slot * kUniverseSize;
}

bool inject_universe(uint16_t universe_number, size_t offset, const uint8_t* data, size_t len) {
    if (!data) return false;
    if (offset + len > kUniverseSize) return false;
    const uint16_t slot = slot_for_universe(universe_number);
    if (slot == logic::kNoSlot) return false;
    const size_t base = static_cast<size_t>(slot) * kUniverseSize + offset;
    // Byte-level tearing against a concurrent artnet write or render read is
    // acceptable here — this is a bench/test path, not a sync-critical one.
    memcpy(g_uni_bank_a + base, data, len);
    memcpy(g_uni_bank_b + base, data, len);
    note_slot_activity(slot);
    if (slot == g_ctrl_slot) g_ctrl_last_us.store(esp_timer_get_time(), std::memory_order_relaxed);
    return true;
}

namespace {
bool g_in_frame = false;  // inside inject_frame_begin()/end() (the FSEQ task's only)
}  // namespace

void inject_frame_begin() {
    if (!g_uni_swap_mux) return;
    xSemaphoreTake(g_uni_swap_mux, portMAX_DELAY);
    g_in_frame = true;
}

bool inject_frame_universe(uint16_t universe_number, size_t offset, const uint8_t* data,
                           size_t len) {
    if (!g_in_frame || !data || offset + len > kUniverseSize) return false;
    const uint16_t slot = slot_for_universe(universe_number);
    if (slot == logic::kNoSlot) return false;
    uint8_t* back = back_bank_locked();
    prepare_back_slot(slot, back);
    memcpy(back + static_cast<size_t>(slot) * kUniverseSize + offset, data, len);
    note_slot_activity(slot);
    if (slot == g_ctrl_slot) g_ctrl_last_us.store(esp_timer_get_time(), std::memory_order_relaxed);
    return true;
}

void inject_frame_end() {
    if (!g_in_frame) return;
    g_in_frame = false;
    xSemaphoreGive(g_uni_swap_mux);
}

void note_packet_rx() {
    __atomic_add_fetch(&g_stats.artnet_packets_rx, 1, __ATOMIC_RELAXED);
}
void note_packet_bad() {
    __atomic_add_fetch(&g_stats.artnet_bad_packets, 1, __ATOMIC_RELAXED);
}
void note_ctrl_rx() {
    __atomic_add_fetch(&g_stats.artnet_ctrl_rx, 1, __ATOMIC_RELAXED);
}
void note_sacn_rx() {
    __atomic_add_fetch(&g_stats.sacn_packets_rx, 1, __ATOMIC_RELAXED);
}
namespace {
uint32_t sync_now_ms() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}
void extend_sync(uint32_t timeout_ms) {
    const uint32_t until = sync_now_ms() + timeout_ms;
    const uint32_t cur   = g_sync_until_ms.load(std::memory_order_relaxed);
    if (!g_sync_seen.load(std::memory_order_relaxed) || static_cast<int32_t>(until - cur) > 0)
        g_sync_until_ms.store(until, std::memory_order_relaxed);
    g_sync_seen.store(1, std::memory_order_relaxed);
}
}  // namespace

void note_sync(uint32_t timeout_ms) {
    extend_sync(timeout_ms);
    g_sync_pending.store(1, std::memory_order_release);
    if (g_sync_sem) xSemaphoreGive(g_sync_sem);
}

void note_sync_hold(uint32_t timeout_ms, bool force) {
    extend_sync(timeout_ms);
    g_sync_force.store(force ? 1 : 0, std::memory_order_relaxed);
}

void note_sync_released() {
    g_sync_force.store(0, std::memory_order_relaxed);
}

void sync_reset() {
    g_sync_seen.store(0, std::memory_order_relaxed);
    g_sync_force.store(0, std::memory_order_relaxed);
    g_sync_pending.store(0, std::memory_order_relaxed);
}

bool sync_mode() {
    if (!g_sync_seen.load(std::memory_order_relaxed)) return false;
    if (g_sync_force.load(std::memory_order_relaxed)) return true;
    return static_cast<int32_t>(g_sync_until_ms.load(std::memory_order_relaxed) - sync_now_ms()) >
           0;
}

bool wait_for_sync_or_period(uint32_t period_ticks) {
    if (!g_sync_sem) {
        vTaskDelay(period_ticks);
        return false;
    }
    return xSemaphoreTake(g_sync_sem, period_ticks) == pdTRUE;
}

void swap_universes() {
    g_frame_due = true;
    // Nothing arrived since the last swap: keep presenting the current front.
    // Swapping here would re-present the other bank, one source frame behind,
    // which is what made a 10 Hz source flicker between its last two frames.
    // Hold-last-value is the stage-lighting convention, and now it really holds:
    // a channel that has not received an update keeps its previous value because
    // the front bank is left alone, not because the banks take turns.
    // A sync is consumed even with nothing new: the next data must wait for its
    // own sync, not ride this one.
    const bool synced = g_sync_pending.exchange(0, std::memory_order_acq_rel) != 0;
    if (!any_dirty() || !g_uni_swap_mux) return;
    // Sync mode: what arrived waits in the back bank for the controller's sync,
    // so every universe of a frame goes out together.
    if (sync_mode() && !synced) return;
    xSemaphoreTake(g_uni_swap_mux, portMAX_DELAY);
    uint8_t* back = back_bank_locked();
    level_back_bank(back, g_uni_front.load(std::memory_order_relaxed));
    g_uni_front.store(back, std::memory_order_release);
    clear_dirty();
    xSemaphoreGive(g_uni_swap_mux);
}

uint8_t* pixel_back_buffer(size_t ch) {
    if (ch >= config::kNumChannels) return nullptr;
    return g_chan_bufs[ch].back;
}

const uint8_t* pixel_front_buffer(size_t ch) {
    if (ch >= config::kNumChannels) return nullptr;
    return g_chan_bufs[ch].front.load(std::memory_order_acquire);
}

size_t output_preview(size_t ch, uint8_t* rgb, size_t max_samples) {
    if (ch >= config::kNumChannels) return 0;
    return logic::downsample_strip(wire_desc(ch), pixel_front_buffer(ch), rgb, max_samples);
}

size_t output_leds(size_t ch, uint8_t* out, size_t max_samples) {
    if (ch >= config::kNumChannels) return 0;
    return logic::put_leds(wire_desc(ch), pixel_front_buffer(ch), out, max_samples);
}

void swap_pixels(size_t ch) {
    if (ch >= config::kNumChannels) return;
    if (pixel_preview_channel() == static_cast<int>(ch))  // the ruler's length goes with its frame
        g_preview_emit.store(g_preview_emit_next.load(std::memory_order_relaxed),
                             std::memory_order_relaxed);
    uint8_t* new_front   = g_chan_bufs[ch].back;
    g_chan_bufs[ch].back = g_chan_bufs[ch].front.exchange(new_front, std::memory_order_acq_rel);
}

void publish_pixels() {
    for (size_t ch = 0; ch < config::kNumChannels; ++ch)
        swap_pixels(ch);
}

Stats get_stats() {
    Stats s = g_stats;
    return s;
}

void set_current_fps(uint32_t fps) {
    g_stats.current_fps = fps;
}
void set_decode_time(uint32_t last_us, uint32_t max_us) {
    g_stats.decode_us     = last_us;
    g_stats.decode_max_us = max_us;
}
void set_cpu_load(int core, uint8_t pct) {
    if (core == 0 || core == 1) g_stats.cpu_load[core] = pct;
}
uint8_t cpu_load_pct(uint32_t idle_us, uint32_t window_us) {
    if (window_us == 0) return kCpuLoadUnknown;
    if (idle_us >= window_us) return 0;
    return static_cast<uint8_t>(100u - static_cast<uint64_t>(idle_us) * 100u / window_us);
}
void note_frame_emitted() {
    __atomic_add_fetch(&g_stats.frames_emitted, 1, __ATOMIC_RELAXED);
}
void note_dma_underrun() {
    __atomic_add_fetch(&g_stats.dma_underruns, 1, __ATOMIC_RELAXED);
}

}  // namespace pixfrog::dmx
