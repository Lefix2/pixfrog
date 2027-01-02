#include "dmx_manager.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <new>
#include <utility>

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
#include "picture_logic.h"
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
// The board (board_logic.h): what each place of each layer plays, the live controls'
// rides, the triggers. Any task changes it, under g_play_mux. The render task takes a
// copy once a frame (frame_begin), works out what each fixture shows (picture_logic.h)
// and draws it, for all the outputs at once. All in PSRAM.
SemaphoreHandle_t g_play_mux = nullptr;
logic::Board* g_board        = nullptr;
logic::ShowClock g_clock;         // under it too
logic::Board* g_frame = nullptr;  // render task only, like all below
EXT_RAM_BSS_ATTR config::GroupsConfig g_groups_r;
logic::Picture* g_now  = nullptr;  // this frame's picture,
logic::Picture* g_last = nullptr;  // the one before,
logic::Picture* g_from = nullptr;  // and one that fixtures are fading from
// What the failsafe plays on the outputs that lost their signal.
logic::Board* g_lost_board  = nullptr;
logic::Picture* g_lost_play = nullptr;

// The pixels of every output: what each showed in the last frame, before the triggers
// and the masters; the picture it fades from as it goes on moving; and as it stood,
// for a change in the middle of a crossfade.
uint8_t* g_shown[config::kNumChannels]{};
uint8_t* g_moving[config::kNumChannels]{};
uint8_t* g_frozen_px[config::kNumChannels]{};
// What a fixture showed (logic::Picture::sum), and its crossfade.
struct FixtureFade {
    uint32_t sum;
    uint32_t start;  // ms
    uint16_t len;    // ms, 0 = none
    bool moving;     // from g_from, else from g_frozen_px
};
EXT_RAM_BSS_ATTR FixtureFade g_fades[config::kNumChannels][config::kMaxFixtures];

logic::Span g_spans_r[config::kNumChannels][config::kMaxFixtures];
uint8_t g_bpp_r[config::kNumChannels];
// Every fixture of the box, one output after the other: the run of everything.
EXT_RAM_BSS_ATTR config::FixtureRef g_rig[logic::kMaxRun];
size_t g_rig_count = 0;
// A look along the run it plays on, RGB, and one fixture of it as its output has it.
constexpr size_t kStripBytes = config::kNumChannels * kMaxPixelsPerChan * 3;
uint8_t* g_strip             = nullptr;
uint8_t* g_scratch           = nullptr;  // internal SRAM, kMaxBytesPerChan

// The stage plan as the effects that cross it need it (across_logic.h), worked
// out again when the plan or an output changed, and the lines they are drawn on.
// PSRAM.
stage::Stage* g_stage = nullptr;
bool g_stage_due      = true;
Outline g_within;  // the larger one it stands in
stage::Lines* g_lines = nullptr;

// ── Effect clocks (render task only) ──
// Where each look is, kept from frame to frame so a speed change bends the
// motion instead of jumping it (logic::FxClock): three a place of a layer — the look it
// shows, the ones it fades from — and two a fixture under fixture control, which has
// its crossfades besides (logic::LookFade: its Effect channel's pick).
EXT_RAM_BSS_ATTR logic::FxClock g_clocks[logic::kLayers][logic::kRows][3];
logic::FixtureFx* g_fix_fx[config::kNumChannels]{};
uint8_t* g_fx_scratch = nullptr;  // PSRAM, kMaxBytesPerChan: the look such a fade leaves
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
std::atomic<uint16_t> g_local_gmaster[config::kMaxGroups];
std::atomic<uint32_t> g_local_gblackout{ 0 };
std::atomic<uint8_t> g_local_gstrobe[config::kMaxGroups]{};
// The crossfade time set by hand, with the configured one it stands in for in
// the upper half: once that is changed, by whoever, it holds again.
constexpr uint32_t kNoFadeSet = 0xFFFFFFFF;
std::atomic<uint32_t> g_local_fade{ kNoFadeSet };
std::atomic<uint32_t> g_tempo{ kTempoAsStored };
std::atomic<uint32_t> g_frozen{ 0 };
// Read-modify-write atomics (exchange, fetch_*) must be 32-bit on the P4: a
// sub-word RMW is an LR/SC on the whole word, and a concurrent store from the
// other core to a neighbour in that word was lost (the control universe slot
// kept reverting next to a 16-bit exchange). tools/lint_atomics.py enforces it.
std::atomic<uint32_t> g_local_blackout{ 0 };
std::atomic<uint8_t> g_local_strobe{ 0 };
// Control-universe values, published by update_show_control (render task).
std::atomic<uint16_t> g_dmx_grand{ kMasterFull };
std::atomic<bool> g_dmx_blackout{ false };
std::atomic<uint8_t> g_dmx_strobe{ 0 };
std::atomic<int32_t> g_dmx_fade_ms{ -1 };
// Render-task-only control state, PSRAM: all of what the last frame of the desk asks,
// and its overrides with the looks it picks settled (logic::LookFade): a fader ridden
// through the bands would otherwise start a fade at every band it crosses.
struct DeskLooks {
    EffectOverride asks[logic::kLayers][logic::kRows];
    logic::LookFade picks[logic::kLayers][logic::kRows];
};
logic::ControlEval* g_ctrl = nullptr;
DeskLooks* g_desk          = nullptr;
uint32_t g_ctrl_triggers   = 0;  // that it holds down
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

    // What the show is drawn with, in PSRAM (allocated once: init() may run again).
    if (!g_play_mux) g_play_mux = xSemaphoreCreateMutex();
    if (!g_play_mux) {
        ESP_LOGE(TAG, "board mutex alloc failed");
        return false;
    }
    bool all         = true;
    const auto fresh = [&](auto*& at) {
        using T = std::remove_reference_t<decltype(*at)>;
        if (!at) at = static_cast<T*>(heap_caps_malloc(sizeof(T), MALLOC_CAP_SPIRAM));
        if (at) new (at) T;
        all = all && at;
    };
    const auto bytes = [&](uint8_t*& at, size_t n) {
        if (!at) at = static_cast<uint8_t*>(heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM));
        all = all && at;
    };
    for (auto** b : { &g_board, &g_frame, &g_lost_board })
        fresh(*b);
    for (auto** pic : { &g_now, &g_last, &g_from, &g_lost_play })
        fresh(*pic);
    fresh(g_ctrl);
    fresh(g_desk);
    if (!g_stage) fresh(g_stage);
    if (!g_lines) fresh(g_lines);
    for (auto* per_output : { &g_shown, &g_moving, &g_frozen_px })
        for (auto& px : *per_output)
            bytes(px, kMaxBytesPerChan);
    for (auto& fx : g_fix_fx) {
        if (!fx)
            fx = static_cast<logic::FixtureFx*>(heap_caps_calloc(
                config::kMaxFixtures, sizeof(logic::FixtureFx), MALLOC_CAP_SPIRAM));
        all = all && fx;
    }
    bytes(g_fx_scratch, kMaxBytesPerChan);
    bytes(g_strip, kStripBytes);
    std::memset(g_fades, 0, sizeof(g_fades));
    g_stage_due = true;
    if (!all) {
        ESP_LOGE(TAG, "PSRAM alloc for the show failed");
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

uint16_t fade_of(int32_t fade_ms) {
    const uint32_t len = fade_ms < 0 ? scene_fade_ms() : static_cast<uint32_t>(fade_ms);
    return static_cast<uint16_t>(len > config::kMaxSceneFadeMs ? config::kMaxSceneFadeMs : len);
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

void scene_start_at(uint8_t scene_index, Targets on, int32_t fade_ms, const Outline& within,
                    By by) {
    const uint16_t ms = fade_of(fade_ms);
    if (OnBoard b; b) b->start_scene(scene_index, on, ms, &within, by);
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
    const uint16_t ms = fade_of(kDefaultFade);
    if (OnBoard b; b) {
        b->stop(Targets{}, ms);
        b->clear_ride(Targets{}, ms);
    }
    note_show_change();
}

void scene_stop_at(Targets on, int32_t fade_ms, By by) {
    const uint16_t ms = fade_of(fade_ms);
    if (OnBoard b; b) b->stop(on, ms, by);
    note_show_change();
}

void scene_stop_scene(uint8_t scene_index, Targets on, int32_t fade_ms, By by) {
    const uint16_t ms = fade_of(fade_ms);
    if (OnBoard b; b) b->stop_scene(scene_index, on, ms, by);
    note_show_change();
}

bool scene_edit(size_t scene_index, const config::Scene& scene) {
    const uint16_t ms = fade_of(kDefaultFade);
    config::ScopedLock lock;
    config::Scene was, now;
    if (!config::copy_scene(scene_index, was)) return false;
    const bool saved = config::set_scene(scene_index, scene);
    if (OnBoard board; board && config::copy_scene(scene_index, now))
        board->scene_edited(scene_index, was, now, ms);
    note_show_change();
    return saved;
}

void scene_list_edited(config::SceneEdit op, size_t a, size_t b) {
    if (OnBoard board; board) board->scenes_edited(op, a, b);
    note_show_change();
}

void effect_list_edited(config::SceneEdit op, size_t a, size_t b) {
    const uint16_t ms = fade_of(kDefaultFade);
    if (OnBoard board; board) board->effects_edited(op, a, b, ms);
    note_show_change();
}

void palette_list_edited(config::SceneEdit op, size_t a, size_t b) {
    const uint16_t ms = fade_of(kDefaultFade);
    if (OnBoard board; board) board->palettes_edited(op, a, b, ms);
    note_show_change();
}

void trigger_list_edited(config::SceneEdit op, size_t a, size_t b) {
    if (OnBoard board; board) board->triggers_edited(op, a, b);
    note_show_change();
}

bool scene_plays(uint8_t index) {
    OnBoard b;
    if (!b) return false;
    for (const auto& layer : b->rows)
        for (const auto& row : layer)
            if (row.scene == static_cast<int8_t>(index)) return true;
    return false;
}

namespace {
// The outputs a row has LEDs on.
uint8_t outputs_of_row(size_t row) {
    if (row == config::kRowEverything) return identify_configured_outputs();
    const auto& groups = config::get_groups();
    uint8_t mask       = 0;
    for (size_t m = 0; row <= groups.count && m < groups.groups[row - 1].count; ++m)
        mask |= static_cast<uint8_t>(1u << groups.groups[row - 1].members[m].output);
    return mask;
}
// With the board locked: those where the pixels cover its look, or do not.
uint8_t outputs_with(const logic::Board& b, size_t row, bool desk, bool covered) {
    const uint8_t on = outputs_of_row(row);
    uint8_t mask     = 0;
    for (size_t o = 0; o < config::kNumChannels; ++o)
        if (((on >> o) & 1) && b.covered(o, desk) == covered) mask |= static_cast<uint8_t>(1u << o);
    return mask;
}
uint8_t outputs_with(bool covered) {
    OnBoard b;
    uint8_t mask = 0;
    for (size_t l = 0; b && l < logic::kLayers; ++l)
        for (size_t r = 0; r < logic::kRows; ++r)
            if (b->rows[l][r].shows()) mask |= outputs_with(*b, r, b->rows[l][r].desk, covered);
    return mask;
}
}  // namespace

int active_scene() {
    OnBoard b;
    for (size_t l = 0; b && l < logic::kLayers; ++l)
        for (size_t r = 0; r < logic::kRows; ++r) {
            const logic::Row& row = b->rows[l][r];
            // Not while the pixels cover all of it. Without an output to show it on, it is.
            if (row.scene >= 0 && (!outputs_of_row(r) || outputs_with(*b, r, row.desk, false)))
                return row.scene;
        }
    return -1;
}

uint8_t covered_outputs() {
    return outputs_with(true);
}

uint8_t hiding_outputs() {
    return outputs_with(false);
}

// ── Layers ───────────────────────────────────────────────────────────────────

void layer_level_set(size_t at, uint8_t level) {
    if (at >= logic::kLayers) return;
    if (OnBoard b; b) b->layers[at].dim = static_cast<uint8_t>(255 - level);
    note_show_change();
}

void layer_blend_set(size_t at, uint8_t blend) {
    if (at >= logic::kLayers || blend >= config::kBlendCount) return;
    const uint16_t ms = fade_of(kDefaultFade);
    if (OnBoard b; b && b->layers[at].blend != blend) {
        b->layers[at].blend = blend;
        b->changed(ms);
    }
    note_show_change();
}

config::SceneLayer layer(size_t at) {
    OnBoard b;
    return b && at < logic::kLayers ? b->layers[at] : config::SceneLayer{};
}

// ── Live controls ────────────────────────────────────────────────────────────

void live_ride(Targets on, const OverrideEdit& e, int32_t fade_ms, By by) {
    const uint16_t ms = fade_of(fade_ms);
    if (OnBoard b; b) b->ride(on, e, ms, by);
    note_show_change();
}

void live_clear(Targets on) {
    const uint16_t ms = fade_of(kDefaultFade);
    if (OnBoard b; b) b->clear_ride(on, ms);
    note_show_change();
}

PlaceView place_view(size_t at, size_t row) {
    PlaceView v;
    OnBoard b;
    if (!b || at >= logic::kLayers || row >= logic::kRows) return v;
    const logic::Row& r = b->rows[at][row];
    v.scene             = r.scene;
    v.desk              = r.desk;
    v.ride              = r.ride;
    return v;
}

int live_store(const char* name, const char** why) {
    *why = nullptr;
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
    return config::add_scene(st.scene);
}

// ── Triggers ─────────────────────────────────────────────────────────────────

void trigger_press(uint8_t index, bool stays) {
    const uint32_t now = now_ms();
    if (OnBoard b; b) b->press(index, now, stays);
    note_show_change();
}

void trigger_keep(uint8_t index) {
    const uint32_t now = now_ms();
    if (OnBoard b; b) b->keep(index, now);
}

void trigger_release(uint8_t index, bool off) {
    const uint32_t now = now_ms();
    if (OnBoard b; b) b->release(index, now, off);
    note_show_change();
}

uint32_t triggers_on() {
    OnBoard b;
    uint32_t on = 0;
    for (size_t i = 0; b && i < b->num_presses; ++i)
        if (b->presses[i].down) on |= 1u << b->presses[i].trigger;
    return on;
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

uint16_t grand_effective() {
    const uint32_t desk = g_dmx_grand.load(std::memory_order_relaxed);
    return static_cast<uint16_t>(desk * grand_master() / kMasterFull);
}

void blackout_set(bool on) {
    g_local_blackout.store(on ? 1 : 0, std::memory_order_relaxed);
    note_show_change();
}

void blackout_toggle() {
    blackout_set(!blackout_local());
}

bool blackout_local() {
    return g_local_blackout.load(std::memory_order_relaxed) != 0;
}

bool blackout_effective() {
    return blackout_local() || g_dmx_blackout.load(std::memory_order_relaxed);
}

void strobe_set(uint8_t hz10) {
    g_local_strobe.store(hz10 > logic::kStrobeMaxHz10 ? logic::kStrobeMaxHz10 : hz10,
                         std::memory_order_relaxed);
    note_show_change();
}

uint8_t strobe_local() {
    return g_local_strobe.load(std::memory_order_relaxed);
}

uint8_t strobe_effective() {  // the faster wins
    const uint8_t desk = g_dmx_strobe.load(std::memory_order_relaxed);
    return desk > strobe_local() ? desk : strobe_local();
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

void group_strobe_set(uint32_t groups, uint8_t hz10) {
    if (hz10 > logic::kStrobeMaxHz10) hz10 = logic::kStrobeMaxHz10;
    for (size_t g = 0; g < config::kMaxGroups; ++g)
        if ((groups >> g) & 1) g_local_gstrobe[g].store(hz10, std::memory_order_relaxed);
    note_show_change();
}

uint8_t group_strobe_local(size_t group) {
    return group < config::kMaxGroups ? g_local_gstrobe[group].load(std::memory_order_relaxed) : 0;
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
    const uint16_t ms = fade_of(kDefaultFade);
    OnBoard b;
    if (!b) return 0;
    b->rank(r, ms);
    return b->live_ends;
}
}  // namespace

namespace {
// The triggers the desk holds down.
void hold_triggers(uint32_t held) {
    for (uint8_t i = 0; i < config::kMaxTriggers; ++i) {
        const uint32_t bit = 1u << i;
        if ((held & bit) == (g_ctrl_triggers & bit)) continue;
        if (held & bit)
            trigger_press(i, true);
        else
            trigger_release(i);
    }
    g_ctrl_triggers = held;
}

// Never leave the rig dark or strobing because a cable came out; the fade time goes
// back to the configured one.
void release_desk() {
    g_dmx_grand.store(kMasterFull, std::memory_order_relaxed);
    g_dmx_strobe.store(0, std::memory_order_relaxed);
    g_dmx_blackout.store(false, std::memory_order_relaxed);
    g_dmx_fade_ms.store(-1, std::memory_order_relaxed);
    for (auto& m : g_ctrl->gmaster)
        m = kMasterFull;
    for (auto& v : g_ctrl->gstrobe)
        v = 0;
    for (auto& v : g_ctrl->level)
        v = -1;
    g_ctrl->gblackout = 0;
    hold_triggers(0);
    ESP_LOGW(TAG, "control universe lost: master/blackout/strobe released");
}
}  // namespace

void update_show_control() {
    const uint32_t live_ends = rank_sources();
    const auto& c            = config::get_control();
    if (!control_live()) {
        if (g_ctrl_was_live) release_desk();
        g_ctrl_was_live = false;
        // The overrides survive a lost signal (the look holds), but not the
        // control universe being switched off: take_desk().
        return;
    }
    const uint8_t* front = g_uni_front.load(std::memory_order_acquire) +
                           static_cast<size_t>(g_ctrl_slot) * kUniverseSize;
    logic::ControlEval& ev = *g_ctrl;
    logic::evaluate_control(c, front, kUniverseSize, ev);
    g_dmx_grand.store(ev.grand, std::memory_order_relaxed);
    g_dmx_strobe.store(ev.strobe_hz10, std::memory_order_relaxed);
    g_dmx_blackout.store(ev.blackout, std::memory_order_relaxed);
    g_dmx_fade_ms.store(ev.fade_ms, std::memory_order_relaxed);
    hold_triggers(ev.triggers);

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
        const uint8_t row   = ev.scene_row[i];
        if (row > config::get_groups().count) continue;
        const Targets on{ row == config::kRowEverything ? 0 : 1u << row };
        if (band == 0) {
            if (moved && !first) scene_stop_at(on, kDefaultFade, By::Desk);
        } else if (band - 1u < config::num_scenes()) {
            const uint16_t ms = fade_of(kDefaultFade);
            const Outline alone;
            if (OnBoard b; b) b->start_scene(band - 1u, on, ms, &alone, By::Desk, !moved);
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

// The desk's pick of a look — its Effect (bank), Generator and Palette channels — as a
// LookFade id, and back.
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

// What the desk asks of each place, its picks settled: a new one is a change that fades.
void take_desk() {
    if (!config::get_control().enabled) {
        new (g_desk) DeskLooks;
        g_ctrl->reset();
        return;
    }
    const auto now    = static_cast<uint32_t>(g_wall_ms);
    const uint16_t ms = fade_of(kDefaultFade);
    for (size_t l = 0; l < logic::kLayers; ++l) {
        for (size_t r = 0; r < logic::kRows; ++r) {
            logic::LookFade& pick   = g_desk->picks[l][r];
            const EffectOverride& o = g_ctrl->ovr[l][r];
            const bool known        = pick.init;
            const int32_t was       = pick.shown;
            g_desk->asks[l][r]      = with_look(o, logic::look_tick(pick, desk_look(o), ms, now));
            if (known && pick.shown != was) g_frame->changed(ms);
        }
        if (g_ctrl->level[l] >= 0) {
            config::SceneLayer& at = g_frame->layers[l];
            at.dim = static_cast<uint8_t>(255 - (255 - at.dim) * g_ctrl->level[l] / 255);
        }
    }
}

// Where the motion of `look` is. A place that starts on it falls in step with the first
// one already there.
logic::FxTime place_time(const logic::Look& look) {
    logic::FxClock& c = logic::clock_slot(g_clocks[look.layer][look.clock], 3, look.motion);
    const auto on_it  = [&](const logic::FxClock& at) {
        return at.live && at.key == look.motion && g_show_ms - at.at <= logic::kFxClockIdleMs;
    };
    const auto lead = [&]() -> const logic::FxClock* {
        for (const auto& layer : g_clocks)
            for (const auto& place : layer)
                for (const auto& at : place)
                    if (on_it(at)) return &at;
        return nullptr;
    };
    if (!on_it(c))
        if (const logic::FxClock* l = lead()) c = *l;
    return logic::clock_tick(c, look.motion, look.effect, g_show_ms);
}

// The stage, for a look that crosses it.
const stage::Stage* stage_now() {
    if (std::memcmp(&g_within, &g_frame->within, sizeof(g_within)) != 0) {
        g_within = g_frame->within;
        stage::stand_within(*g_stage, g_within.corner, g_within.count);
    }
    return g_stage;
}

// The fixtures a look runs along.
struct Run {
    const config::FixtureRef* on;
    size_t count;
    bool everything;
};
Run run_of(size_t row) {
    if (row == config::kRowEverything) return Run{ g_rig, g_rig_count, true };
    const config::FixtureGroup& g = g_groups_r.groups[row - 1];
    return Run{ g.members, g.count, false };
}

// Draws `look` along `run` at `t`, and lays it over the fixtures `on(output, fixture)`
// picks, in the buffers `out`.
template <typename On>
void paint(const logic::Look& look, const Run& run, const logic::FxTime& t, config::SceneLayer how,
           uint8_t* const* out, On on) {
    static uint16_t lens[logic::kMaxRun];
    static bool want[logic::kMaxRun];
    const bool adds = how.blend == config::kBlendAdd || how.blend == config::kBlendMax;
    if (how.dim == 255 || (look.dark && adds)) return;
    bool any    = false;
    size_t dark = 0;
    for (size_t m = 0; m < run.count; ++m) {
        const config::FixtureRef& at  = run.on[m];
        lens[m]                       = g_spans_r[at.output][at.fixture].count;
        want[m]                       = lens[m] && on(at.output, at.fixture);
        any                           = any || want[m];
        dark                         += lens[m] * size_t{ 3 };
    }
    if (!any) return;
    if (look.dark) {
        if (dark > kStripBytes) return;
        std::memset(g_strip, 0, dark);
    } else {
        const auto span = [](const config::FixtureRef& at) {
            return g_spans_r[at.output][at.fixture];
        };
        if (!stage::fill_along(
                g_strip, kStripBytes, stage::Along{ run.on, lens, run.count, run.everything }, span,
                look.effect, look.mode, look.across, t,
                stage::crosses(look.across, look.effect) ? stage_now() : nullptr, g_lines, want))
            return;
    }
    const uint8_t* slice = g_strip;
    for (size_t m = 0; m < run.count; slice += lens[m++] * size_t{ 3 }) {
        if (!want[m]) continue;
        const uint8_t o       = run.on[m].output;
        const logic::Span& sp = g_spans_r[o][run.on[m].fixture];
        const uint8_t bpp     = g_bpp_r[o];
        uint8_t* d            = out[o] + static_cast<size_t>(sp.first) * bpp;
        const bool whole      = how.blend == config::kBlendCover && !how.dim;
        uint8_t* px           = whole ? d : g_scratch;
        logic::put_member(px, bpp, logic::Span{ 0, sp.count }, slice, sp.count);
        logic::white_from_rgb(px, sp.count, bpp, sp.white);
        if (!whole)
            logic::lay_over(d, slice, px, sp.count, bpp, how.blend,
                            static_cast<uint8_t>(255 - how.dim));
    }
}

// The layers of `pic` over what `out` has, on the fixtures `on(output, fixture)` picks.
template <typename On> void paint_picture(const logic::Picture& pic, uint8_t* const* out, On on) {
    for (size_t k = 0; k < pic.count; ++k) {
        const logic::Look& look = pic.looks[k];
        const auto seen         = [&](size_t o, size_t f) {
            return pic.shown[look.layer][o][f] == static_cast<int8_t>(k) &&
                   pic.lowest(o, f) <= look.layer && on(o, f);
        };
        paint(look, run_of(look.run), place_time(look), pic.layers[look.layer], out, seen);
    }
}

// Silent past the failsafe time, and not to hold what it last received.
// FSEQ playback injects its frames in the universes: a seek or a block to load is no
// loss.
bool signal_lost(size_t ch) {
    const auto& g = config::get_global();
    return !g_fseq_active.load(std::memory_order_relaxed) &&
           g.failsafe_mode != config::kFailsafeHold &&
           logic::failsafe_due(g_last_activity_us[ch].load(std::memory_order_relaxed),
                               esp_timer_get_time(), g.failsafe_timeout_s);
}

// What the output shows by itself, under the layers: what it receives, or the failsafe.
// A failsafe scene comes over it (paint_lost).
[[gnu::noinline]] void draw_input(size_t ch, uint8_t* buf) {
    const config::ChannelConfig cc = effective_channel(ch);
    if (!signal_lost(ch)) {
        decode_live(ch, cc, buf);
        return;
    }
    const auto& g      = config::get_global();
    const uint8_t mode = g.failsafe_mode == config::kFailsafeScene ? config::kFailsafeBlackout
                                                                   : g.failsafe_mode;
    logic::fill_failsafe_pattern(buf, kMaxBytesPerChan, cc.pixel_count, g_bpp_r[ch], mode,
                                 g.failsafe_r, g.failsafe_g, g.failsafe_b);
    logic::white_of_fixtures(buf, cc, g_bpp_r[ch]);
}

// The failsafe scene on the outputs of `lost`.
void paint_lost(uint8_t lost) {
    const auto& g = config::get_global();
    if (!lost || g.failsafe_mode != config::kFailsafeScene) return;
    const auto no_desk = [](size_t, size_t) { return EffectOverride{}; };
    const auto there   = [&](size_t o, size_t f) {
        return ((lost >> o) & 1) && g_spans_r[o][f].count > 0;
    };
    new (g_lost_board) logic::Board;
    g_lost_board->start_scene(g.failsafe_scene, Targets{}, 0);
    logic::build_picture(*g_lost_board, g_groups_r, no_desk, there, *g_lost_play);
    paint_picture(*g_lost_play, g_shown, [](size_t, size_t) { return true; });
}

// The frame's time, with the board locked; after a jump of the show clock, every
// place in step with it.
void tick_clocks() {
    g_clock.run_to(wall_ms());
    if (g_clock.jumped) {
        g_clock.jumped = false;
        for (auto& layer : g_clocks)
            for (auto& place : layer)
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

// Apart from frame_begin: an output is 0.4 kB, off the stack before a look is drawn.
// A DMX512 port has no fixtures.
[[gnu::noinline]] void measure_outputs() {
    g_rig_count = 0;
    for (uint8_t o = 0; o < config::kNumChannels; ++o) {
        const config::ChannelConfig cc = effective_channel(o);
        g_bpp_r[o]                     = led::bytes_per_pixel(cc.protocol);
        logic::fixture_spans(cc, g_spans_r[o]);
        for (uint8_t f = 0; f < config::kMaxFixtures; ++f) {
            if (!led::has_leds(cc.protocol)) g_spans_r[o][f] = logic::Span{ 0, 0 };
            if (g_spans_r[o][f].count) g_rig[g_rig_count++] = config::FixtureRef{ o, f };
        }
    }
}

// The frame's time and its copy of the board, with what the triggers start on it.
void take_board() {
    OnBoard b;
    tick_clocks();  // with the board locked: nothing on it is of later
    if (b->settle_presses(static_cast<uint32_t>(g_wall_ms))) note_show_change();
    *g_frame = *b;
    b->frame_taken();
}

bool fading(const FixtureFade& f, uint32_t now) {
    return f.len && now - f.start < f.len;
}

// The fixtures whose picture is another one than last frame's, when that is to take a
// time: each fades from the picture it had, which goes on moving — or stands still when
// it was fading already, or when others still fade from an older one.
void start_fades(uint32_t now) {
    bool free = true, taken = false;
    for (size_t k = 0; k < g_rig_count; ++k) {
        FixtureFade& f = g_fades[g_rig[k].output][g_rig[k].fixture];
        if (!fading(f, now)) f.len = 0;
        free = free && !(f.len && f.moving);
    }
    for (size_t k = 0; k < g_rig_count; ++k) {
        const auto [o, fix] = g_rig[k];
        FixtureFade& f      = g_fades[o][fix];
        const uint32_t sum  = g_now->sum(o, fix);
        if (sum == f.sum) continue;
        f.sum = sum;
        if (g_frame->fade == logic::kNoFadeReq) continue;  // within the one that runs
        if (g_frame->fade && (f.len || !free)) {
            const logic::Span& sp = g_spans_r[o][fix];
            const size_t at       = static_cast<size_t>(sp.first) * g_bpp_r[o];
            std::memcpy(g_frozen_px[o] + at, g_shown[o] + at,
                        static_cast<size_t>(sp.count) * g_bpp_r[o]);
            f.moving = false;
        } else {
            f.moving = true;
        }
        f.len   = g_frame->fade;
        f.start = now;
        taken   = taken || (f.len && f.moving);
    }
    if (taken) std::swap(g_last, g_from);
}

// Everything every output shows, before the triggers, into g_shown.
void draw_picture(uint32_t now) {
    const auto leaves = [&](size_t o, size_t f) {
        return g_fades[o][f].moving && fading(g_fades[o][f], now);
    };
    uint8_t bare = 0, left = 0, lost = 0;  // outputs: whose own picture is seen, now or before
    for (size_t k = 0; k < g_rig_count; ++k) {
        const auto [o, f] = g_rig[k];
        const auto bit    = static_cast<uint8_t>(1u << o);
        if (g_now->lowest(o, f) < 0) bare |= bit;
        if (leaves(o, f)) left |= bit;
        if (leaves(o, f) && g_from->lowest(o, f) < 0) bare |= bit;
    }
    for (size_t o = 0; o < config::kNumChannels; ++o) {
        if (!((bare >> o) & 1)) continue;
        draw_input(o, g_shown[o]);
        if (signal_lost(o)) lost |= static_cast<uint8_t>(1u << o);
    }
    paint_lost(lost);
    for (size_t o = 0; o < config::kNumChannels; ++o)
        if ((left >> o) & 1) std::memcpy(g_moving[o], g_shown[o], kMaxBytesPerChan);
    paint_picture(*g_now, g_shown, [](size_t, size_t) { return true; });
    if (left) paint_picture(*g_from, g_moving, leaves);
    for (size_t k = 0; k < g_rig_count; ++k) {
        const auto [o, f]     = g_rig[k];
        const FixtureFade& fd = g_fades[o][f];
        if (!fading(fd, now)) continue;
        const logic::Span& sp = g_spans_r[o][f];
        const size_t at       = static_cast<size_t>(sp.first) * g_bpp_r[o];
        logic::blend_into(g_shown[o] + at, (fd.moving ? g_moving : g_frozen_px)[o] + at,
                          static_cast<size_t>(sp.count) * g_bpp_r[o],
                          logic::fade_weight(now - fd.start, fd.len));
    }
}

// The triggers that are on, over the back buffers, each on its own clock.
void paint_triggers(uint32_t now) {
    uint8_t* out[config::kNumChannels];
    for (size_t o = 0; o < config::kNumChannels; ++o)
        out[o] = pixel_back_buffer(o);
    for (size_t i = 0; i < g_frame->num_presses; ++i) {
        const logic::Press& p = g_frame->presses[i];
        config::Trigger t;
        bool over = false;
        if (!config::copy_trigger(p.trigger, t) || t.scene) continue;
        const uint32_t level = logic::press_level(p, t, now, &over) * (255u - t.dim) / 255;
        logic::Look look;
        logic::look_of_trigger(t, look);
        look.dark              = look.dark || !logic::strobe_lit(now - p.since, t.strobe_hz10);
        const logic::FxTime at = logic::wall_time(look.effect, now - p.since);
        uint32_t done[config::kNumChannels] = {};  // once on a fixture of two groups
        const auto here                     = [&](size_t o, size_t f) {
            const bool is_new  = !((done[o] >> f) & 1);
            done[o]           |= 1u << f;
            return is_new;
        };
        const config::SceneLayer how{ t.blend, static_cast<uint8_t>(255 - level) };
        if (!t.groups) paint(look, run_of(config::kRowEverything), at, how, out, here);
        for (size_t g = 0; g < g_groups_r.count; ++g)
            if ((t.groups >> g) & 1)
                paint(look, run_of(config::row_of_group(g)), at, how, out, here);
    }
}

// Render task, at the first output a frame draws: all of them, but for the masters.
void frame_begin() {
    g_frame_due = false;
    g_drawn     = 0;
    take_board();
    const auto now = static_cast<uint32_t>(g_wall_ms);
    g_frame->apply_scenes();
    take_desk();
    g_groups_r = config::get_groups();
    measure_outputs();

    std::swap(g_now, g_last);
    const auto desk = [](size_t l, size_t r) -> const EffectOverride& {
        return g_desk->asks[l][r];
    };
    const auto lit = [](size_t o, size_t f) { return g_spans_r[o][f].count > 0; };
    logic::build_picture(*g_frame, g_groups_r, desk, lit, *g_now);
    start_fades(now);
    draw_picture(now);
    for (size_t o = 0; o < config::kNumChannels; ++o)
        std::memcpy(pixel_back_buffer(o), g_shown[o], kMaxBytesPerChan);
    paint_triggers(now);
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

// The groups' levels, blackouts and strobes over their fixtures on output `ch`.
void dim_groups(size_t ch, uint8_t* dst, uint8_t bpp) {
    const uint32_t dark = g_ctrl->gblackout | g_local_gblackout.load(std::memory_order_relaxed);
    for (size_t gi = 0; gi < g_groups_r.count; ++gi) {
        const uint8_t live = g_local_gstrobe[gi].load(std::memory_order_relaxed);
        const uint8_t desk = g_ctrl->gstrobe[gi];
        uint32_t level     = uint32_t{ g_ctrl->gmaster[gi] } * group_master_local(gi) / kMasterFull;
        if (((dark >> gi) & 1) || !logic::strobe_lit(g_flash_ms, live > desk ? live : desk))
            level = 0;
        if (level == kMasterFull) continue;
        const auto& g = g_groups_r.groups[gi];
        for (size_t m = 0; m < g.count; ++m) {
            if (g.members[m].output != ch) continue;
            const logic::Span& sp = g_spans_r[ch][g.members[m].fixture];
            logic::apply_master(dst + static_cast<size_t>(sp.first) * bpp,
                                static_cast<size_t>(sp.count) * bpp, static_cast<uint16_t>(level));
        }
    }
}

// Output `ch` in its back buffer `dst`, which holds its picture: the levels, or what goes
// in its place.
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

    // Show control last: it dims whatever the output renders.
    const uint8_t bpp = led::bytes_per_pixel(cc.protocol);
    dim_groups(ch, dst, bpp);
    const bool dark = blackout_effective() || !logic::strobe_lit(g_flash_ms, strobe_effective());
    logic::apply_master(dst, static_cast<size_t>(cc.pixel_count) * bpp,
                        dark ? uint16_t{ 0 } : grand_effective());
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
