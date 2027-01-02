// parlio_output.cpp against a recording PARLIO TX driver: the frame handed to
// the hardware is decoded back (NRZ bit timing on the channel's bus bit), so
// these cases prove pixel bytes → wire, the triple-buffer rotation and pacing,
// unit lifecycle on frame-length changes, calibration patterns and every
// driver failure.

#include <cstring>
#include <vector>

#include "config_store.h"
#include "dmx512.h"
#include "dmx_manager.h"
#include "harness.h"
#include "led_output.h"
#include "led_protocols.h"
#include "ribbit_logic.h"
#include "shim_control.h"
#include "soc/gpio_sig_map.h"

using namespace pixfrog;
using Bytes = std::vector<uint8_t>;

namespace {

const int kBus[16] = { 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17 };

output::InitConfig cfg(uint32_t max_samples = led::kMaxSamplesPerFrame) {
    output::InitConfig c{};
    c.bus_gpio_16           = kBus;
    c.pclk_hz               = led::kPclkHz;
    c.max_samples_per_frame = max_samples;
    return c;
}

// NRZ decode of bus bit `bit` from a frame: one bit per high pulse, '1' when
// the pulse is longer than half the bit period (20 samples for WS281x).
Bytes decode_nrz(const std::vector<uint16_t>& s, int bit) {
    Bytes out;
    uint8_t cur = 0;
    int nbits   = 0;
    size_t i    = 0;
    while (i < s.size()) {
        if (!((s[i] >> bit) & 1)) {
            ++i;
            continue;
        }
        size_t hi = 0;
        while (i < s.size() && ((s[i] >> bit) & 1)) {
            ++hi;
            ++i;
        }
        cur = static_cast<uint8_t>((cur << 1) | (hi > 10 ? 1 : 0));
        if (++nbits == 8) {
            out.push_back(cur);
            cur   = 0;
            nbits = 0;
        }
    }
    return out;
}

void channel0(led::Protocol p, uint16_t px, led::ColorOrder order = led::ColorOrder::GRB) {
    for (size_t ch = 0; ch < config::kNumChannels; ++ch) {
        auto c     = config::get_channel(ch);
        c.protocol = ch == 0 ? p : led::Protocol::Off;
        config::set_one_fixture(c, px);
        c.universe_start = 1;
        c.dmx_start      = 1;
        c.color_order    = order;
        c.gamma_x10      = 10;
        std::memset(c.gaps, 0, sizeof(c.gaps));
        config::set_channel(ch, c);
        dmx::mark_channel_dirty(ch);
    }
    dmx::handle_pending_remaps();
}

// Live data for channel 0, decoded into its front pixel buffer.
void pixels(const Bytes& rgb) {
    dmx::write_universe_from_source(1, rgb.data(), rgb.size(), 0x0A000001,
                                    dmx::kArtnetMergeTimeoutUs);
    dmx::note_channel_activity(0);
    dmx::swap_universes();
    dmx::decode_pixels_for_channel(0);
    dmx::swap_pixels(0);
}

void setup() {
    static bool once = false;
    if (!once) {
        shim::nvs_wipe();
        config::init();
        dmx::init();
        once = true;
    }
    shim::faults_clear();
    shim::psram_present(true);
}

}  // namespace

TEST(init_validates_its_config_and_resources) {
    output::InitConfig bad = cfg();
    bad.bus_gpio_16        = nullptr;
    EXPECT_FALSE(output::init(bad));
    EXPECT_FALSE(output::init(cfg(0)));
    shim::psram_present(false);
    EXPECT_FALSE(output::init(cfg()));
    shim::psram_present(true);
    shim::fail_next(shim::Fault::HeapCaps, 1, 1);  // the second frame buffer
    EXPECT_FALSE(output::init(cfg()));
}

TEST(all_channels_off_creates_no_unit_and_renders_nothing) {
    channel0(led::Protocol::Off, 4);
    shim::parlio_reset();
    EXPECT_TRUE(output::init(cfg()));
    EXPECT_EQ(shim::parlio_log().units_created, 0);
    EXPECT_TRUE(output::render_frame(100));
    EXPECT_EQ(shim::parlio_log().transmits, 0);
    EXPECT_EQ(output::fb_bytes(), 0u);
}

TEST(pixels_reach_the_wire_in_colour_order) {
    channel0(led::Protocol::WS2815, 2);
    shim::parlio_reset();
    EXPECT_TRUE(output::init(cfg()));
    pixels({ 0x11, 0x22, 0x33, 0xAA, 0xBB, 0xCC });
    EXPECT_TRUE(output::render_frame(100));
    const auto& log = shim::parlio_log();
    EXPECT_EQ(log.transmits, 1);
    EXPECT_TRUE(log.loop);
    EXPECT_EQ(log.clk_hz, led::kPclkHz);
    for (int i = 0; i < 16; ++i)
        EXPECT_EQ(log.data_gpios[i], kBus[i]);           // bus bit i → its GPIO
    const Bytes wire = decode_nrz(log.last_samples, 0);  // channel 0 = bus bit 0
    EXPECT_EQ(wire.size(), 6u);
    if (wire.size() == 6) {
        EXPECT_EQ(wire[0], 0x22);  // GRB
        EXPECT_EQ(wire[1], 0x11);
        EXPECT_EQ(wire[2], 0x33);
        EXPECT_EQ(wire[3], 0xBB);
    }
    EXPECT_EQ(output::get_debug_counters().trans_done, 1u);
    EXPECT_TRUE(output::fb_bytes() > 0);
}

TEST(the_gamma_of_the_output_and_the_settings_of_each_fixture) {
    channel0(led::Protocol::WS2815, 2);
    auto c                   = config::get_channel(0);
    c.gamma_x10              = 22;
    c.fixtures[0]            = config::make_fixture(0, 1);
    c.fixtures[1]            = config::make_fixture(1, 1);
    c.fixtures[1].wb[0]      = 127;  // red halved
    c.fixtures[1].brightness = 127;
    config::set_channel(0, c);
    dmx::mark_channel_dirty(0);
    dmx::handle_pending_remaps();
    shim::parlio_reset();
    EXPECT_TRUE(output::init(cfg()));
    pixels({ 255, 128, 0, 255, 255, 255 });
    EXPECT_TRUE(output::render_frame(100));
    const Bytes wire = decode_nrz(shim::parlio_log().last_samples, 0);
    EXPECT_EQ(wire.size(), 6u);
    if (wire.size() == 6) {
        EXPECT_TRUE(wire[0] >= 54 && wire[0] <= 58);  // G: the gamma of 128
        EXPECT_EQ(wire[1], 255);
        EXPECT_EQ(wire[2], 0);
        EXPECT_EQ(wire[3], 127);
        EXPECT_EQ(wire[4], 63);
        EXPECT_EQ(wire[5], 127);
    }
    EXPECT_TRUE(output::render_frame(100));  // same settings: the cached LUT
}

TEST(the_pixel_count_preview_emits_the_ruler_count) {
    channel0(led::Protocol::WS2815, 4);
    shim::parlio_reset();
    EXPECT_TRUE(output::init(cfg()));
    dmx::set_pixel_preview(0, 9);       // the UI's ChPixels editor at 9 LEDs
    dmx::decode_pixels_for_channel(0);  // paints the ruler, publishes the emit count
    dmx::swap_pixels(0);
    EXPECT_TRUE(output::render_frame(100));
    EXPECT_EQ(decode_nrz(shim::parlio_log().last_samples, 0).size(),
              static_cast<size_t>(dmx::preview_emit_count()) * 3);
    EXPECT_EQ(dmx::preview_emit_count(), 9);  // past the configured 4
    dmx::clear_pixel_preview();
}

TEST(three_buffers_rotate_and_a_reused_one_waits_a_frame) {
    channel0(led::Protocol::WS2815, 200);
    shim::parlio_reset();
    EXPECT_TRUE(output::init(cfg()));
    std::vector<const void*> bufs;
    for (int i = 0; i < 4; ++i) {
        EXPECT_TRUE(output::render_frame(100));
        bufs.push_back(shim::parlio_log().last_buffer);
    }
    EXPECT_TRUE(bufs[0] != bufs[1] && bufs[1] != bufs[2] && bufs[0] != bufs[2]);
    EXPECT_TRUE(bufs[3] == bufs[0]);  // back to the first one
    // Rendering back to back: the 4th had to wait for the 1st to drain.
    const int64_t t0 = shim::now_us();
    EXPECT_TRUE(output::render_frame(100));
    EXPECT_TRUE(output::render_frame(100));
    EXPECT_TRUE(output::render_frame(100));
    EXPECT_TRUE(shim::now_us() > t0);
    output::wait_idle();
    output::dump_stats();
}

TEST(a_new_frame_length_recreates_the_unit_and_off_destroys_it) {
    channel0(led::Protocol::WS2815, 4);
    shim::parlio_reset();
    EXPECT_TRUE(output::init(cfg()));
    EXPECT_TRUE(output::render_frame(100));
    const int created = shim::parlio_log().units_created;
    channel0(led::Protocol::WS2815, 300);
    EXPECT_TRUE(output::render_frame(100));
    EXPECT_EQ(shim::parlio_log().units_created, created + 1);
    EXPECT_TRUE(shim::parlio_log().units_deleted >= 1);
    EXPECT_TRUE(output::render_frame(100));  // same length: same unit
    EXPECT_EQ(shim::parlio_log().units_created, created + 1);
    channel0(led::Protocol::Off, 4);
    EXPECT_TRUE(output::render_frame(100));  // the bus goes quiet
    EXPECT_EQ(output::fb_bytes(), 0u);
}

TEST(a_frame_past_the_buffer_capacity_is_refused) {
    channel0(led::Protocol::Off, 4);
    EXPECT_TRUE(output::init(cfg(20000)));  // far below what 1024 px need
    channel0(led::Protocol::WS2815, 1024);
    EXPECT_FALSE(output::render_frame(100));
    EXPECT_FALSE(output::init(cfg(20000)));  // init sizes the unit up front: refused too
}

// The blocks go to the PSRAM by DMA; without it, or when a copy hangs, the
// processor does the same.
TEST(a_frame_is_the_same_whoever_copies_it) {
    channel0(led::Protocol::SK6812, 210);
    Bytes px(210 * 4);
    for (size_t i = 0; i < px.size(); ++i)
        px[i] = static_cast<uint8_t>(i * 7 + 3);
    shim::parlio_reset();
    EXPECT_TRUE(output::init(cfg()));
    pixels(px);
    EXPECT_TRUE(output::render_frame(100));
    const auto frame = shim::parlio_log().last_samples;
    EXPECT_EQ(decode_nrz(frame, 0).size(), px.size());
    for (const int after : { 0, 3 }) {  // the first copy, one in the middle
        shim::fail_next(shim::Fault::DwGdmaStuck, 1, after);
        EXPECT_TRUE(output::render_frame(100));
        EXPECT_TRUE(shim::parlio_log().last_samples == frame);
    }
    shim::fail_next(shim::Fault::CacheMsync);
    EXPECT_TRUE(output::render_frame(100));
    EXPECT_TRUE(shim::parlio_log().last_samples == frame);
}

TEST(calibration_patterns_and_the_gpio_probe) {
    channel0(led::Protocol::WS2815, 4);
    shim::parlio_reset();
    EXPECT_TRUE(output::init(cfg()));
    output::set_calibration_mode(1);
    EXPECT_EQ(output::get_calibration_mode(), 1);
    for (uint8_t p = 0; p < 3; ++p)
        EXPECT_TRUE(output::emit_calibration_pattern(p));
    EXPECT_EQ(shim::parlio_log().transmits, 3);
    const int gpio0 = shim::gpio_calls();
    EXPECT_TRUE(output::emit_calibration_pattern(3));  // bit-bang probe
    EXPECT_TRUE(output::emit_calibration_pattern(3));
    EXPECT_TRUE(shim::gpio_calls() > gpio0);
    output::set_calibration_mode(-1);
    channel0(led::Protocol::Off, 4);
    EXPECT_TRUE(output::init(cfg(1000)));  // too small for the calibration frame
    EXPECT_FALSE(output::emit_calibration_pattern(0));
}

TEST(driver_failures_are_reported) {
    channel0(led::Protocol::WS2815, 4);
    EXPECT_TRUE(output::init(cfg()));
    channel0(led::Protocol::WS2815, 5);  // force a new unit
    shim::fail_next(shim::Fault::ParlioNew);
    EXPECT_FALSE(output::render_frame(100));
    shim::fail_next(shim::Fault::ParlioEnable);
    EXPECT_FALSE(output::render_frame(100));
    shim::fail_next(shim::Fault::ParlioTransmit);
    EXPECT_FALSE(output::render_frame(100));
    EXPECT_TRUE(output::render_frame(100));  // recovers
    channel0(led::Protocol::WS2815, 6);
    shim::fail_next(shim::Fault::ParlioNew);
    EXPECT_FALSE(output::init(cfg()));  // init creates the unit up front
}

// ── The V2 shield ───────────────────────────────────────────────────────────

namespace {
const int kBusV2[16]    = { 2, 46, 4, -1, 22, -1, 23, -1, 26, -1, 27, -1, 5, -1, 3, -1 };
constexpr int kTransmit = 1;

void on_v2() {
    config::set_shield(config::Shield::V2);
    config::init();
    auto c          = cfg();
    c.bus_gpio_16   = kBusV2;
    c.transmit_gpio = kTransmit;
    EXPECT_TRUE(output::init(c));
}

// Output `ch` on protocol `p`; the others as they are.
void channel(size_t ch, led::Protocol p, uint16_t px, uint32_t clock_hz = 4'000'000) {
    auto c     = config::get_channel(ch);
    c.protocol = p;
    c.clock_hz = clock_hz;
    config::set_one_fixture(c, px);
    config::set_channel(ch, c);
    dmx::mark_channel_dirty(ch);
    dmx::handle_pending_remaps();
}

// The frame that follows the first BREAK on bus bit `bit`, `per` samples a bit.
Bytes decode_line(const std::vector<uint16_t>& s, int bit, size_t per) {
    const auto at = [&](size_t i) { return i < s.size() ? (s[i] >> bit) & 1 : 1; };
    size_t i      = 0;
    for (size_t low = 0; i < s.size() && low < 20 * per; ++i)
        low = at(i) ? 0 : low + 1;
    while (i < s.size() && !at(i))
        ++i;
    Bytes out;
    while (i < s.size()) {
        size_t idle = 0;
        while (i < s.size() && at(i)) {
            ++i;
            if (++idle > 20 * per) return out;
        }
        if (i >= s.size()) return out;
        uint8_t b = 0;
        for (size_t k = 0; k < 8; ++k)
            b = static_cast<uint8_t>(b | at(i + (k + 1) * per + per / 2) << k);
        EXPECT_EQ(at(i + 9 * per + per / 2), 1);  // the stop bit
        out.push_back(b);
        i += 9 * per + per / 2;
    }
    return out;
}
}  // namespace

// One transceiver per output, through its inverted side: a strip is inverted on
// its way out, a RibBit line is not, and its direction is given to TXEN2.
TEST(the_v2_shield_has_strips_and_lines_side_by_side) {
    channel0(led::Protocol::WS2815, 3);
    pixels({ 1, 2, 3, 4, 5, 6, 7, 8, 9 });
    on_v2();
    EXPECT_TRUE(output::render_frame());
    EXPECT_TRUE(shim::gpio_out(2).enabled && shim::gpio_out(2).inverted);
    EXPECT_EQ(shim::gpio_out(2).signal, PARLIO_TX_DATA0_PAD_OUT_IDX);
    EXPECT_EQ(shim::gpio_out(3).signal, PARLIO_TX_DATA14_PAD_OUT_IDX);
    EXPECT_EQ(shim::gpio_level(kTransmit), 0u);
    const Bytes strip = decode_nrz(shim::parlio_log().last_samples, 0);
    EXPECT_EQ(strip.size(), 9u);

    ribbit::Line line{};
    line.count    = 2;
    line.cards[0] = { ribbit::kSupply, 0, 0, 6700, 0, {}, {} };
    line.cards[1] = { ribbit::kBar, 0x13, 2, 480, 0, {}, {} };
    for (const uint32_t hz : { 4'000'000u, 8'000'000u }) {
        channel(1, led::Protocol::RibBit, 2, hz);
        config::set_line(1, line);
        EXPECT_TRUE(output::render_frame());
        EXPECT_TRUE(shim::gpio_out(4).enabled && !shim::gpio_out(4).inverted);
        EXPECT_TRUE(shim::gpio_out(2).inverted);
        EXPECT_EQ(shim::gpio_level(kTransmit), 1u);
        const auto& wire = shim::parlio_log().last_samples;
        const Bytes sent = decode_line(wire, 2, led::kPclkHz / hz);
        EXPECT_EQ(sent.size(), ribbit::image_bytes(line));
        EXPECT_EQ(sent[7], ribbit::kKindOutput);  // the supply stays on
        EXPECT_EQ(sent[10], ribbit::kOutputOn);
        EXPECT_EQ(sent[13], ribbit::kKindPixels);
        EXPECT_TRUE(decode_nrz(wire, 0) == strip);  // the strip sees nothing of it
    }

    // A line alone, then nothing: the pins rest on their pull-ups.
    channel(0, led::Protocol::Off, 3);
    EXPECT_TRUE(output::render_frame());
    EXPECT_EQ(decode_line(shim::parlio_log().last_samples, 2, 2).size(), ribbit::image_bytes(line));
    channel(1, led::Protocol::Off, 2);
    EXPECT_TRUE(output::render_frame());
    EXPECT_FALSE(shim::gpio_out(4).enabled);
    EXPECT_EQ(shim::gpio_level(kTransmit), 0u);
}

TEST(the_eight_outputs_share_one_clock_on_v2) {
    channel(0, led::Protocol::APA102, 10, 8'000'000);
    channel(1, led::Protocol::LPD8806, 10, 2'000'000);
    EXPECT_EQ(dmx::wire_desc(0).clock_hz, 2'000'000u);  // the slowest sets it
    EXPECT_TRUE(output::render_frame());
    bool clocked = false;
    for (const uint16_t s : shim::parlio_log().last_samples)
        clocked = clocked || (s & 2);
    EXPECT_TRUE(clocked);
    channel(1, led::Protocol::Off, 10);
    EXPECT_EQ(dmx::wire_desc(0).clock_hz, 8'000'000u);
    channel(0, led::Protocol::Off, 10);
}

TEST(the_bus_gives_way_to_whoever_asks) {
    channel(0, led::Protocol::WS2815, 3);
    EXPECT_TRUE(output::render_frame());
    EXPECT_FALSE(output::held());
    output::hold(true);
    EXPECT_FALSE(output::held());  // not before the render task has let go
    const int sent = shim::parlio_log().transmits;
    EXPECT_TRUE(output::render_frame());
    EXPECT_TRUE(output::held());
    EXPECT_FALSE(shim::gpio_out(2).enabled);
    EXPECT_TRUE(output::emit_calibration_pattern(0));
    EXPECT_TRUE(output::render_frame());
    EXPECT_EQ(shim::parlio_log().transmits, sent);
    output::hold(false);
    EXPECT_TRUE(output::render_frame());
    EXPECT_FALSE(output::held());
    EXPECT_TRUE(shim::gpio_out(2).enabled);
    EXPECT_EQ(shim::parlio_log().transmits, sent + 1);
}

namespace {
// The slots output `ch` has on the cable, as the peripheral sends them.
Bytes dmx_heard(size_t ch) {
    const auto* out = static_cast<const uint8_t*>(shim::lcd_log().last_drawn);
    const auto at   = [&](size_t i) { return !((out[i] >> ch) & 1); };
    Bytes slots;
    if (at(0) || !at(led::dmx512::kBreak)) return slots;  // no BREAK: at rest
    for (size_t c = 0; c <= led::dmx512::kSlots; ++c) {
        const size_t from = led::dmx512::kBreak + led::dmx512::kMark + c * led::dmx512::kCharBits;
        uint8_t b         = 0;
        for (size_t k = 0; k < 8; ++k)
            b = static_cast<uint8_t>(b | at(from + 1 + k) << k);
        slots.push_back(b);
    }
    return slots;
}

void port(size_t ch, uint16_t universe, uint16_t first) {
    auto c           = config::get_channel(ch);
    c.protocol       = led::Protocol::DMX512;
    c.universe_start = universe;
    c.dmx_start      = first;
    config::set_channel(ch, c);
    dmx::mark_channel_dirty(ch);
    dmx::handle_pending_remaps();
}

// A frame as the two tasks make it, and the packet before it gone.
bool frame() {
    shim::lcd_vsync();
    dmx::swap_universes();
    for (size_t ch = 0; ch < config::kNumChannels; ++ch)
        dmx::decode_pixels_for_channel(ch);
    for (size_t ch = 0; ch < config::kNumChannels; ++ch)
        dmx::swap_pixels(ch);
    return output::render_frame();
}
}  // namespace

TEST(a_dmx512_port_copies_a_universe_from_its_first_channel) {
    on_v2();
    for (size_t ch = 0; ch < config::kNumChannels; ++ch)
        channel(ch, led::Protocol::Off, 3);
    shim::lcd_reset();
    shim::parlio_reset();
    port(2, 7, 1);
    port(5, 7, 101);
    Bytes sent(512);
    for (size_t i = 0; i < sent.size(); ++i)
        sent[i] = static_cast<uint8_t>(i * 3 + 1);
    dmx::write_universe_from_source(7, sent.data(), sent.size(), 0x0A000001,
                                    dmx::kArtnetMergeTimeoutUs);
    EXPECT_TRUE(frame());
    EXPECT_TRUE(frame());
    const auto& lcd = shim::lcd_log();
    EXPECT_EQ(lcd.panels_created, 1);
    EXPECT_EQ(lcd.pclk_hz, 250'000u);
    EXPECT_EQ(lcd.h_res * lcd.v_res, led::dmx512::kSamples);
    EXPECT_TRUE(lcd.v_front > 0);  // the P4 sends one frame in two without it
    const Bytes all = dmx_heard(2), moved = dmx_heard(5);
    EXPECT_EQ(all.size(), 513u);
    EXPECT_EQ(all[0], 0);  // the start code
    EXPECT_TRUE(std::equal(sent.begin(), sent.end(), all.begin() + 1));
    EXPECT_TRUE(std::equal(sent.begin() + 100, sent.end(), moved.begin() + 1));
    for (size_t s = 1 + 412; s < moved.size(); ++s)
        EXPECT_EQ(moved[s], 0);  // past the end of the universe
    EXPECT_TRUE(dmx_heard(0).empty());

    // The matrix turns it over, the transceivers transmit, no strip is sent.
    EXPECT_TRUE(shim::gpio_out(22).enabled && shim::gpio_out(22).inverted);
    EXPECT_EQ(shim::gpio_out(22).signal, LCD_DATA_OUT_PAD_OUT2_IDX);
    EXPECT_FALSE(shim::gpio_out(2).enabled);
    EXPECT_EQ(shim::gpio_level(kTransmit), 1u);
    EXPECT_EQ(shim::parlio_log().transmits, 0);

    // Once a packet, whatever the frame rate; and never the buffer that goes out.
    const int draws  = lcd.draws;
    const void* last = lcd.last_drawn;
    EXPECT_TRUE(output::render_frame());
    EXPECT_EQ(lcd.draws, draws);
    EXPECT_TRUE(frame());
    EXPECT_EQ(lcd.draws, draws + 1);
    EXPECT_TRUE(lcd.last_drawn != last);

    // Nothing of the show reaches it: blackout, master, a blink.
    dmx::blackout_set(dmx::kAllOutputs, true);
    dmx::identify_start(2);
    EXPECT_TRUE(frame());
    EXPECT_TRUE(dmx_heard(2) == all);
    dmx::blackout_set(dmx::kAllOutputs, false);
    dmx::identify_stop();
}

TEST(a_dmx512_port_beside_strips_and_lines) {
    channel(0, led::Protocol::WS2815, 3);
    EXPECT_TRUE(frame());
    EXPECT_TRUE(shim::gpio_out(2).enabled && shim::gpio_out(2).inverted);
    EXPECT_EQ(shim::gpio_out(2).signal, PARLIO_TX_DATA0_PAD_OUT_IDX);
    EXPECT_EQ(shim::gpio_out(22).signal, LCD_DATA_OUT_PAD_OUT2_IDX);
    EXPECT_EQ(shim::gpio_level(kTransmit), 1u);
    const int created = shim::lcd_log().panels_created;

    // Another length of frame: the bus starts again, the ports see nothing.
    channel(0, led::Protocol::WS2815, 300);
    EXPECT_TRUE(frame());
    EXPECT_EQ(shim::gpio_out(22).signal, LCD_DATA_OUT_PAD_OUT2_IDX);
    channel(0, led::Protocol::Off, 3);
    EXPECT_TRUE(frame());
    EXPECT_FALSE(shim::gpio_out(2).enabled);
    EXPECT_TRUE(shim::gpio_out(22).enabled);
    EXPECT_EQ(shim::lcd_log().panels_created, created);

    // Everybody is quiet while a line is searched.
    output::hold(true);
    EXPECT_TRUE(frame());
    EXPECT_TRUE(output::held());
    EXPECT_FALSE(shim::gpio_out(22).enabled);
    EXPECT_EQ(shim::gpio_level(kTransmit), 0u);
    output::hold(false);
    EXPECT_TRUE(frame());
    EXPECT_TRUE(shim::gpio_out(22).enabled);

    // A port that becomes a strip, then no port at all.
    channel(2, led::Protocol::WS2815, 3);
    EXPECT_TRUE(frame());
    EXPECT_EQ(shim::gpio_out(22).signal, PARLIO_TX_DATA4_PAD_OUT_IDX);
    channel(2, led::Protocol::Off, 3);
    channel(5, led::Protocol::Off, 3);
    EXPECT_TRUE(frame());
    EXPECT_EQ(shim::lcd_log().panels_deleted, created);
    EXPECT_EQ(shim::gpio_level(kTransmit), 0u);
}

TEST(a_port_that_cannot_start_is_not_asked_for_again_and_again) {
    shim::lcd_reset();
    shim::fail_next(shim::Fault::LcdNewPanel);
    port(3, 7, 1);
    EXPECT_TRUE(frame());
    EXPECT_TRUE(frame());
    EXPECT_EQ(shim::lcd_log().panels_created, 0);
    EXPECT_FALSE(shim::gpio_out(23).enabled);
    port(4, 7, 1);  // something changed: once more
    for (const auto f : { shim::Fault::LcdFrameBuffer, shim::Fault::LcdPanelInit }) {
        shim::fail_next(f);
        EXPECT_TRUE(frame());
        channel(4, led::Protocol::Off, 3);
        EXPECT_TRUE(frame());
        port(4, 7, 1);
    }
    EXPECT_TRUE(frame());
    EXPECT_TRUE(shim::gpio_out(23).enabled);
    channel(3, led::Protocol::Off, 3);
    channel(4, led::Protocol::Off, 3);
    EXPECT_TRUE(frame());
}

int main(int argc, char** argv) {
    return harness::run_all(argc, argv, setup);
}
