// PARLIO TX backend for the 16-bit LED bus — ESP32-P4.
//
// Alternative to the LCD_CAM RGB backend (led_output.cpp), selected with
// CONFIG_PIXFROG_LED_OUTPUT_PARLIO. Implements the same pixfrog::output::
// interface so main.cpp and the control console are backend-agnostic.
//
// Why PARLIO: the TX unit is a plain "N-bit bus + clock, fed by DMA" engine —
// no LCD line/frame timing registers, so none of the 12-bit h_res ceilings
// and no inter-line blanks. In loop transmission mode (EOF = DMA, not the
// 19-bit bit-count register) the frame length is bounded only by the DMA
// link list, and the hardware repeats the mounted frame back-to-back with no
// gap — the encoded reset tail separates repeats, so LEDs simply see the
// last frame re-sent continuously, like a video signal.
//
// Double buffering: parlio_tx_unit_transmit() called while a loop
// transmission is running does NOT queue a new transaction — the driver
// mounts the new payload on its second DMA link list and concatenates it to
// the tail of the running one, so the swap happens at the next frame
// boundary, gapless. There is no completion event in loop mode (no DMA EOF
// is marked), so the buffer being replaced is known free only one frame
// duration after the swap was submitted — render_frame() enforces that wait
// before encoding into it.
//
// Clock: PLL_F160M / 10 = 16 MHz exactly (led_protocols::kPclkHz).

#include "sdkconfig.h"
#if CONFIG_PIXFROG_LED_OUTPUT_PARLIO

#include "led_output.h"

#include <algorithm>
#include <atomic>
#include <cstring>

#include "driver/gpio.h"
#include "driver/parlio_tx.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/gpio_sig_map.h"

#include "config_store.h"
#include "dmx_manager.h"
#include "dmx_ports.h"
#include "frame_copy.h"
#include "frame_encoder.h"
#include "led_protocols.h"
#include "output_common.h"
#include "ribbit_logic.h"

namespace pixfrog::output {

namespace {

using common::desc_for_channel;
using common::required_frame_samples;
using common::round_up;

constexpr const char* TAG = "PARLIO_OUT";

// parlio_tx_unit_transmit() requires the payload address aligned to the
// external-memory DMA alignment and the bit length aligned to the same
// value; 64 samples = 128 B = 1024 bits satisfies every P4 cache-line /
// burst combination, and conveniently extends the frame with LOW samples
// (reset-tail territory).
constexpr size_t kFrameQuantumSamples = 64;
constexpr size_t kFbAlignBytes        = 128;

// Same scope-friendly calibration frame length as the LCD_CAM backend.
constexpr size_t kCalFrameSamples = 262144;

// Triple buffering. Loop mode keeps exactly two buffers in the DMA chain (the
// one scanning + the one concatenated as "next"); a third lets render_frame
// encode the upcoming frame into an already-drained buffer WHILE those two are
// busy, so making it overlaps the wire emission instead of serializing after it.
// With only two
// buffers the buffer we must reuse is exactly the one freed one frame ago — no
// slack — forcing a full-frame wait before every encode and capping the rate
// at 1/(frame + encode). Three buffers give a full frame of drain slack.
constexpr size_t kNumFb = 3;

InitConfig g_cfg{};
parlio_tx_unit_handle_t g_unit = nullptr;
bool g_unit_enabled            = false;
uint16_t* g_fb[kNumFb]         = {};
size_t g_fb_capacity           = 0;  // samples per FB — allocated once, never resized
size_t g_frame_samples         = 0;  // current frame length == the unit's max_transfer_size
uint8_t g_back_idx             = 0;  // FB the next encode writes into
// A frame is made block by block in the internal memory, and only carried to the
// PSRAM: the processor never writes there itself.
FrameCopy g_copy;
led::FrameEncoder g_encoder;
DmxPorts g_ports;
// Wall-clock µs after which each FB is safe to encode into again. A transmit
// retires the *previously* submitted buffer: the hardware keeps scanning it
// until the current pass ends, at most one frame later.
int64_t g_free_at[kNumFb]   = {};
int8_t g_prev_submit_idx    = -1;  // buffer handed to the previous submit, or -1
volatile uint32_t g_submits = 0;

// Per-phase timing of the most recent render_frame, for the control console.
volatile uint32_t g_wait_us   = 0;
volatile uint32_t g_encode_us = 0;
volatile uint32_t g_submit_us = 0;

volatile int8_t g_cal_mode = -1;

// ── The V2 shield (hardware/pcb/V2/pixfrog_shield, Polarity and Modes) ──────
//
// One transceiver drives DATA in both modes, by its inverted output: what goes
// to a strip is inverted here, in the GPIO matrix, and what goes to a RibBit line
// is not. Nor is a DMX512 packet, which is made upside down (dmx512.h) for a
// peripheral at rest to leave its line at 1. A DATA pin that nothing drives is let
// go of: its pull-up holds the line at rest, where a 0 would be a BREAK without an
// end.

std::atomic<bool> g_hold{ false };
std::atomic<bool> g_held{ false };
uint8_t* g_line_buf         = nullptr;  // the image of each line as bytes, kLineBytes apart
constexpr size_t kLineBytes = ribbit::kImageMax;

constexpr int kDataSignal[config::kNumChannels] = {
    PARLIO_TX_DATA0_PAD_OUT_IDX,  PARLIO_TX_DATA2_PAD_OUT_IDX,  PARLIO_TX_DATA4_PAD_OUT_IDX,
    PARLIO_TX_DATA6_PAD_OUT_IDX,  PARLIO_TX_DATA8_PAD_OUT_IDX,  PARLIO_TX_DATA10_PAD_OUT_IDX,
    PARLIO_TX_DATA12_PAD_OUT_IDX, PARLIO_TX_DATA14_PAD_OUT_IDX,
};
constexpr int kPortSignal[config::kNumChannels] = {
    LCD_DATA_OUT_PAD_OUT0_IDX, LCD_DATA_OUT_PAD_OUT1_IDX, LCD_DATA_OUT_PAD_OUT2_IDX,
    LCD_DATA_OUT_PAD_OUT3_IDX, LCD_DATA_OUT_PAD_OUT4_IDX, LCD_DATA_OUT_PAD_OUT5_IDX,
    LCD_DATA_OUT_PAD_OUT6_IDX, LCD_DATA_OUT_PAD_OUT7_IDX,
};

gpio_num_t data_pin(size_t ch) {
    return static_cast<gpio_num_t>(g_cfg.bus_gpio_16[ch * 2]);
}

// What each output is, a bit each.
struct Kinds {
    uint8_t strips = 0, lines = 0, ports = 0;
};
Kinds g_driven{};  // by what the DATA pins are driven; in none of them, let go of

Kinds kinds_wanted() {
    Kinds k{};
    for (size_t ch = 0; ch < config::kNumChannels; ++ch) {
        const led::Protocol p = config::get_channel(ch).protocol;
        uint8_t& kind         = led::is_line(p) ? k.lines : led::is_dmx(p) ? k.ports : k.strips;
        kind                  = static_cast<uint8_t>(kind | 1u << ch);
    }
    return k;
}

void transmit(bool on) {
    if (g_cfg.transmit_gpio >= 0)
        gpio_set_level(static_cast<gpio_num_t>(g_cfg.transmit_gpio), on ? 1 : 0);
}

// Gives the DATA pins to what drives them from now on. On a V1 shield the PARLIO
// driver does, once and for all.
void drive_pins(Kinds to) {
    if (!config::shield_v2()) return;
    if (to.strips == g_driven.strips && to.lines == g_driven.lines && to.ports == g_driven.ports)
        return;
    const bool upside_down = config::shield_v2_wired();  // the strips
    const bool rs485       = to.lines || to.ports;
    if (rs485) transmit(true);  // the way back closes before the pins drive
    for (size_t ch = 0; ch < config::kNumChannels; ++ch) {
        const auto in = [ch](uint8_t mask) { return ((mask >> ch) & 1) != 0; };
        if (in(to.ports))
            esp_rom_gpio_connect_out_signal(data_pin(ch), kPortSignal[ch], true, false);
        else if (in(to.strips) || in(to.lines))
            esp_rom_gpio_connect_out_signal(data_pin(ch), kDataSignal[ch],
                                            upside_down && in(to.strips), false);
        else
            gpio_set_direction(data_pin(ch), GPIO_MODE_INPUT);
    }
    if (!rs485) transmit(false);
    g_driven = to;
}

// The DMX512 ports: what each sends, in the pixels of its output.
uint8_t show_ports(uint8_t mask) {
    const uint8_t* slots[config::kNumChannels];
    for (size_t ch = 0; ch < config::kNumChannels; ++ch)
        slots[ch] = dmx::pixel_front_buffer(ch);
    return g_ports.show(mask, slots);
}

int64_t frame_duration_us() {
    return static_cast<int64_t>(g_frame_samples) * 1'000'000LL / g_cfg.pclk_hz;
}

// Frees the TX unit only. The frame buffers outlive it — see alloc_buffers().
void destroy_unit() {
    if (g_unit) {
        // parlio_del_tx_unit() requires the unit back in its INIT state; on an
        // enabled unit it fails and the handle leaks, and the P4 has exactly
        // one TX unit, so a leak means no LED output until reboot.
        if (g_unit_enabled) parlio_tx_unit_disable(g_unit);
        g_unit_enabled = false;
        parlio_del_tx_unit(g_unit);
        g_unit = nullptr;
        drive_pins({ 0, 0, g_driven.ports });
    }
    for (auto& f : g_free_at)
        f = 0;
    g_frame_samples   = 0;
    g_prev_submit_idx = -1;
}

// The three PSRAM frame buffers are allocated once, at the hard cap on the
// frame length, and never resized: this is what keeps render_task free of
// allocation (AGENT.md). Sizing them to the config of the moment meant freeing
// and re-callocing megabytes from the render loop every time a pixel count
// moved — and the pixel-count preview moves it on every encoder detent.
bool alloc_buffers(size_t capacity_samples) {
    const size_t bytes = capacity_samples * sizeof(uint16_t);
    for (auto& fb : g_fb) {
        fb = static_cast<uint16_t*>(
            heap_caps_aligned_calloc(kFbAlignBytes, 1, bytes, MALLOC_CAP_SPIRAM));
        if (!fb) {
            ESP_LOGE(TAG, "FB alloc failed (%zu bytes in PSRAM)", bytes);
            for (auto& f : g_fb) {
                if (f) heap_caps_free(f);
                f = nullptr;
            }
            return false;
        }
        leave_cache(fb, bytes);
    }
    g_fb_capacity = capacity_samples;
    ESP_LOGI(TAG, "frame buffers: %zu x %zu bytes in PSRAM (%zu samples cap)", kNumFb, bytes,
             capacity_samples);
    return true;
}

// The TX unit, unlike the buffers, *must* track the frame length. In loop mode
// the driver wraps the DMA chain with gdma_link_concat(link, -1, ...), and
// gdma_link_concat() resolves a negative index modulo num_items — so -1 is the
// last *allocated* descriptor, not the last mounted one. num_items comes from
// max_transfer_size at creation, so a link list longer than the payload wraps
// from a descriptor the DMA never reaches: the chain ends, the FIFO starves and
// the bus goes silent (with ESP_OK returned all the way). Hence: recreate the
// unit, sized to the frame, whenever the frame length changes. That is a few KB
// of internal descriptors, not megabytes of PSRAM.
bool create_unit(size_t samples) {
    const size_t bytes = samples * sizeof(uint16_t);

    parlio_tx_unit_config_t cfg{};
    cfg.clk_src            = PARLIO_CLK_SRC_DEFAULT;  // PLL_F160M → /10 = 16 MHz exact
    cfg.clk_in_gpio_num    = GPIO_NUM_NC;
    cfg.output_clk_freq_hz = g_cfg.pclk_hz;
    cfg.data_width         = 16;
    for (int i = 0; i < 16; ++i) {
        // The DATA pins of a V2 shield are for drive_pins() to connect.
        const bool ours       = i % 2 == 0 && config::shield_v2();
        cfg.data_gpio_nums[i] = ours ? GPIO_NUM_NC : static_cast<gpio_num_t>(g_cfg.bus_gpio_16[i]);
    }
    cfg.clk_out_gpio_num  = GPIO_NUM_NC;  // per-channel clocks are data bits, PCLK stays internal
    cfg.valid_gpio_num    = GPIO_NUM_NC;
    cfg.trans_queue_depth = 4;
    cfg.max_transfer_size = bytes;
    cfg.dma_burst_size    = 64;
    cfg.sample_edge       = PARLIO_SAMPLE_EDGE_POS;

    esp_err_t err = parlio_new_tx_unit(&cfg, &g_unit);
    if (err != ESP_OK) {
        // The DMA lists come from internal DMA-capable RAM, one block each.
        ESP_LOGE(TAG, "parlio_new_tx_unit: %s (%zu B frame; internal DMA RAM free %u, largest %u)",
                 esp_err_to_name(err), bytes,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
        destroy_unit();
        return false;
    }
    if ((err = parlio_tx_unit_enable(g_unit)) != ESP_OK) {
        ESP_LOGE(TAG, "parlio_tx_unit_enable: %s", esp_err_to_name(err));
        destroy_unit();
        return false;
    }
    g_unit_enabled = true;

    g_frame_samples   = samples;
    g_back_idx        = 0;
    g_prev_submit_idx = -1;
    for (auto& f : g_free_at)
        f = 0;

    ESP_LOGI(TAG, "tx unit up: %zu samples/frame (%zu bytes) @ %lu Hz (%lld µs/frame, loop)",
             samples, bytes, static_cast<unsigned long>(g_cfg.pclk_hz), frame_duration_us());
    return true;
}

bool ensure_frame_capacity(size_t needed_samples) {
    const size_t samples = round_up(needed_samples, kFrameQuantumSamples);
    if (samples > g_fb_capacity) {
        ESP_LOGE(TAG, "frame needs %zu samples > capacity %zu — config should not have validated",
                 needed_samples, g_fb_capacity);
        return false;
    }
    if (g_unit && samples == g_frame_samples) return true;
    destroy_unit();
    return create_unit(samples);
}

// Buffer `idx` may still be scanned out by the running loop until the
// timestamp recorded when the transmit that retired it ran. Block (cheaply)
// until then — with triple buffering this is normally already in the past
// (a full frame of drain slack), so render_frame's encode overlaps emission.
void wait_back_buffer_free(uint8_t idx) {
    int64_t now = esp_timer_get_time();
    while (now < g_free_at[idx]) {
        const int64_t remaining_us = g_free_at[idx] - now;
        vTaskDelay(pdMS_TO_TICKS(remaining_us / 1000 + 1));
        now = esp_timer_get_time();
    }
}

// Submit g_fb[idx] as the (new) looping frame. First call starts the loop;
// later calls swap the mounted buffer at the next frame boundary, gapless. The
// driver write-backs the payload cache itself.
bool submit_loop_frame(uint8_t idx) {
    parlio_transmit_config_t tx{};
    tx.idle_value              = 0;
    tx.flags.loop_transmission = 1;
    const size_t payload_bits  = g_frame_samples * 16;
    const Kinds kinds          = kinds_wanted();
    drive_pins({ kinds.strips, kinds.lines, g_driven.ports });
    const esp_err_t err = parlio_tx_unit_transmit(g_unit, g_fb[idx], payload_bits, &tx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "transmit: %s", esp_err_to_name(err));
        return false;
    }
    // This transmit concatenates idx after the previously submitted buffer,
    // which the hardware keeps scanning until its current pass ends — at most
    // one frame from now. Mark it safe to reuse only after that.
    const int64_t now = esp_timer_get_time();
    if (g_prev_submit_idx >= 0) {
        g_free_at[g_prev_submit_idx] = now + frame_duration_us();
    }
    g_prev_submit_idx = static_cast<int8_t>(idx);
    g_submits         = g_submits + 1;
    return true;
}

// True when someone asked for the bus: it is stopped, and there is no frame.
bool give_way() {
    const bool on = g_hold.load(std::memory_order_acquire);
    if (on && g_unit) destroy_unit();
    if (on) drive_pins({});
    g_held.store(on, std::memory_order_release);
    return on;
}

// Carries a frame to `to` block by block, as make(block, first sample) makes them.
template <typename Make> void make_frame(uint16_t* to, Make make) {
    constexpr size_t kBlock = led::FrameEncoder::kBlockSamples;
    for (size_t at = 0; at < g_frame_samples; at += kBlock) {
        make(g_copy.block(), at);
        g_copy.send(to + at, std::min(kBlock, g_frame_samples - at) * sizeof(uint16_t));
    }
    g_copy.finish();
}

// The bytes of the RibBit lines.
size_t line_bytes(const led::ChannelDesc* descs, const uint8_t* const* pixels,
                  led::LineBytes* lines) {
    size_t n = 0;
    for (size_t ch = 0; ch < config::kNumChannels && g_line_buf; ++ch) {
        if (!led::is_line(descs[ch].protocol)) continue;
        uint8_t* bytes     = g_line_buf + ch * kLineBytes;
        const size_t count = led::encode_image(descs[ch], pixels[ch], bytes, kLineBytes);
        lines[n++] = { bytes, count, descs[ch].bus_bit_data, ribbit::baud_for(descs[ch].clock_hz) };
    }
    return n;
}

}  // namespace

bool init(const InitConfig& cfg) {
    g_cfg = cfg;

    if (cfg.max_samples_per_frame == 0 || cfg.bus_gpio_16 == nullptr) {
        ESP_LOGE(TAG, "invalid InitConfig");
        return false;
    }
    if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) == 0) {
        ESP_LOGE(TAG, "no PSRAM detected; ESP32-P4 octal PSRAM is mandatory");
        return false;
    }

    // Buffers up front, at the cap, once and for all — nothing on the render
    // path may allocate PSRAM after this point.
    if (!alloc_buffers(round_up(cfg.max_samples_per_frame, kFrameQuantumSamples))) return false;
    if (!g_copy.init()) return false;
    if (config::shield_v2()) {
        gpio_config_t data{};
        for (size_t ch = 0; ch < config::kNumChannels; ++ch)
            data.pin_bit_mask |= 1ULL << data_pin(ch);
        data.mode = GPIO_MODE_INPUT;
        gpio_config(&data);
        g_driven = {};
        if (cfg.transmit_gpio >= 0) {
            gpio_config_t io{};
            io.pin_bit_mask = 1ULL << cfg.transmit_gpio;
            io.mode         = GPIO_MODE_OUTPUT;
            gpio_config(&io);
            transmit(false);
        }
        g_line_buf = static_cast<uint8_t*>(
            heap_caps_calloc(config::kNumChannels, kLineBytes, MALLOC_CAP_SPIRAM));
        if (!g_line_buf) {
            ESP_LOGE(TAG, "no memory for the RibBit lines");
            return false;
        }
    }

    // All channels Off at boot is legal: the unit is created lazily by the
    // first frame that has something to emit.
    const size_t needed = required_frame_samples();
    if (needed > 0 && !ensure_frame_capacity(needed)) return false;

    ESP_LOGI(TAG, "init OK (%s)", needed > 0 ? "tx unit created" : "all channels off, unit lazy");
    return true;
}

bool render_frame(uint32_t timeout_ms) {
    (void)timeout_ms;  // pacing is wait_back_buffer_free(), bounded by one frame
    if (give_way()) return true;
    const uint8_t ports = show_ports(kinds_wanted().ports);
    const size_t needed = required_frame_samples();
    if (needed == 0) {
        // No strip and no line: stop the loop so the bus goes quiet. Only the unit
        // goes — the buffers stay put for whenever a channel comes back.
        if (g_unit) destroy_unit();
        drive_pins({ 0, 0, ports });
        return true;
    }
    drive_pins({ g_driven.strips, g_driven.lines, ports });
    if (!ensure_frame_capacity(needed)) return false;

    const uint8_t idx = g_back_idx;
    const int64_t t0  = esp_timer_get_time();
    wait_back_buffer_free(idx);
    uint16_t* samples = g_fb[idx];

    const int64_t t1 = esp_timer_get_time();
    led::ChannelDesc descs[config::kNumChannels];
    const uint8_t* pixels[config::kNumChannels];
    for (size_t ch = 0; ch < config::kNumChannels; ++ch) {
        descs[ch]  = desc_for_channel(ch);
        pixels[ch] = dmx::pixel_front_buffer(ch);
    }

    led::LineBytes lines[led::kMaxBusLines];
    const size_t n_lines = line_bytes(descs, pixels, lines);
    g_encoder.begin(descs, pixels, config::kNumChannels, lines, n_lines);
    make_frame(samples, [](uint32_t* block, size_t) { g_encoder.block(block); });

    const int64_t t2 = esp_timer_get_time();
    if (!submit_loop_frame(idx)) return false;
    const int64_t t3 = esp_timer_get_time();

    g_wait_us   = static_cast<uint32_t>(t1 - t0);
    g_encode_us = static_cast<uint32_t>(t2 - t1);
    g_submit_us = static_cast<uint32_t>(t3 - t2);

    g_back_idx = static_cast<uint8_t>((g_back_idx + 1) % kNumFb);
    dmx::note_frame_emitted();
    return true;
}

bool emit_calibration_pattern(uint8_t pattern_id) {
    if (give_way()) return true;
    if (pattern_id == 3) {
        common::gpio_bitbang_probe_tick(g_cfg.bus_gpio_16);
        return true;
    }

    if (!ensure_frame_capacity(kCalFrameSamples)) return false;

    const uint8_t idx = g_back_idx;
    wait_back_buffer_free(idx);
    uint16_t* samples = g_fb[idx];
    make_frame(samples, [pattern_id](uint32_t* block, size_t first) {
        common::fill_calibration_pattern(reinterpret_cast<uint16_t*>(block),
                                         led::FrameEncoder::kBlockSamples, pattern_id,
                                         g_cfg.pclk_hz, first);
    });

    if (!submit_loop_frame(idx)) return false;
    g_back_idx = static_cast<uint8_t>((g_back_idx + 1) % kNumFb);
    return true;
}

void dump_stats() {
    ESP_LOGI(TAG, "stats: submits=%lu, frame=%lld µs, wait=%lu enc=%lu sub=%lu µs, late copies=%lu",
             static_cast<unsigned long>(g_submits), frame_duration_us(),
             static_cast<unsigned long>(g_wait_us), static_cast<unsigned long>(g_encode_us),
             static_cast<unsigned long>(g_submit_us), static_cast<unsigned long>(g_copy.late()));
}

DebugCounters get_debug_counters() {
    DebugCounters c{};
    // Loop transmissions generate no DMA EOF and no LCD vsync — submit count
    // is the only meaningful per-frame counter on this backend.
    c.trans_done = g_submits;
    c.vsync      = g_submits;
    c.msync_err  = 0;
    c.wait_us    = g_wait_us;
    c.encode_us  = g_encode_us;
    c.submit_us  = g_submit_us;
    return c;
}

void wait_idle() {
    // A loop transmission never idles by design; the closest equivalent is
    // "the most recently submitted frame is now the one on the wire".
    if (g_prev_submit_idx >= 0) wait_back_buffer_free(static_cast<uint8_t>(g_prev_submit_idx));
}

void hold(bool on) {
    g_hold.store(on, std::memory_order_release);
}
bool held() {
    return g_held.load(std::memory_order_acquire);
}

size_t fb_bytes() {
    return g_frame_samples * sizeof(uint16_t);
}

void set_calibration_mode(int8_t pattern_id) {
    g_cal_mode = pattern_id;
}
int8_t get_calibration_mode() {
    return g_cal_mode;
}

}  // namespace pixfrog::output

#endif  // CONFIG_PIXFROG_LED_OUTPUT_PARLIO
