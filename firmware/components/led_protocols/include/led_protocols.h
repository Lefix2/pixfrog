// led_protocols — per-protocol pixel-to-DMA-samples encoders.
//
// This component is the pure compute core: given a pixel buffer, a protocol
// descriptor, and a target sample buffer, it emits the parallel-bus 16-bit
// samples that drive the 16-bit LED bus (PARLIO TX by default, or the legacy
// LCD_CAM RGB backend — see led_output).
//
// It has no IDF or hardware dependency and is unit-testable on a host.
//
// See docs/PROTOCOLS.md for timing tables and PCLK derivation.

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace pixfrog::ribbit {
struct Line;  // the cards of a RibBit line (ribbit_logic.h)
}

namespace pixfrog::led {

// ────────────────────────────────────────────────────────────────────────────
// Protocol enumeration
// ────────────────────────────────────────────────────────────────────────────

enum class Protocol : uint8_t {
    // Channel disabled: no output is emitted, no universes are consumed, and the
    // UI hides every per-channel setting. First (= 0) so it is both the default
    // for a fresh channel and the first entry in the protocol picker.
    Off     = 0,
    WS2815  = 1,
    WS2812B = 2,
    WS2811  = 3,
    SK6812  = 4,
    WS2814  = 5,
    APA102  = 6,
    SK9822  = 7,
    LPD8806 = 8,
    // The last two need the V2 shield, see offered().
    //
    // A DMX512 port: the copy of a universe. No pixels: nothing of the show.
    DMX512 = 9,
    // RibBit (docs/RIBBIT.md). What the LEDs are is for the cards to know: they get
    // R, G, B.
    RibBit = 10,
    COUNT,
};

// Names in Protocol order — the web, the console and the menus all read them
// here.
inline constexpr const char* kProtocolNames[] = {
    "Off",    "WS2815", "WS2812B", "WS2811", "SK6812", "WS2814",
    "APA102", "SK9822", "LPD8806", "DMX512", "RibBit",
};
static_assert(sizeof(kProtocolNames) / sizeof(kProtocolNames[0]) ==
                  static_cast<size_t>(Protocol::COUNT),
              "one name per protocol");

inline const char* protocol_name(Protocol p) {
    const auto i = static_cast<size_t>(p);
    return i < static_cast<size_t>(Protocol::COUNT) ? kProtocolNames[i] : "?";
}

// A RibBit line: cards that speak RibBit, not LEDs.
constexpr bool is_line(Protocol p) {
    return p == Protocol::RibBit;
}

constexpr bool is_dmx(Protocol p) {
    return p == Protocol::DMX512;
}

// Whether this box can have `p` on an output. The one gate for what needs the
// V2 shield: the flash, the API, the console and the menus all go through it.
constexpr bool offered(Protocol p, bool v2_shield) {
    return static_cast<uint8_t>(p) <= static_cast<uint8_t>(Protocol::LPD8806) ||
           (v2_shield && (is_line(p) || is_dmx(p)));
}

// The protocol called `name` among those offered, in any case; -1 for none.
inline int protocol_from_name(const char* name, bool v2_shield) {
    const auto low = [](char c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; };
    for (size_t i = 0; i < static_cast<size_t>(Protocol::COUNT); ++i) {
        const char* a = kProtocolNames[i];
        const char* b = name;
        while (*a && low(*a) == low(*b)) {
            ++a;
            ++b;
        }
        if (!*a && !*b && offered(static_cast<Protocol>(i), v2_shield)) return static_cast<int>(i);
    }
    return -1;
}

// One step of a knob through the protocols offered, and no further than the ends.
inline Protocol step_protocol(Protocol p, int step, bool v2_shield) {
    for (int i  = static_cast<int>(p) + step; i >= 0 && i < static_cast<int>(Protocol::COUNT);
         i     += step)
        if (offered(static_cast<Protocol>(i), v2_shield)) return static_cast<Protocol>(i);
    return p;
}

// A disabled channel: produces no DMA samples and claims no universes.
constexpr bool is_off(Protocol p) {
    return p == Protocol::Off;
}

// Whether it has pixels to draw: neither an output that is off nor a DMX512 port.
constexpr bool has_leds(Protocol p) {
    return !is_off(p) && !is_dmx(p);
}

constexpr bool is_clocked(Protocol p) {
    return p == Protocol::APA102 || p == Protocol::SK9822 || p == Protocol::LPD8806;
}

constexpr bool is_rgbw(Protocol p) {
    return p == Protocol::SK6812 || p == Protocol::WS2814;
}

// Source bytes per pixel, 0 without pixels.
constexpr size_t bytes_per_pixel(Protocol p) {
    if (!has_leds(p)) return 0;
    return is_rgbw(p) ? 4 : 3;
}

// ────────────────────────────────────────────────────────────────────────────
// Color order
// ────────────────────────────────────────────────────────────────────────────

enum class ColorOrder : uint8_t {
    // RGB permutations (3-colour strips). The W byte, when the protocol has one,
    // is always appended last by apply_order.
    RGB,
    RBG,
    GRB,
    GBR,
    BRG,
    BGR,
    // RGBW strips: W last or first, with the six RGB orders. RGBW and GRBW keep
    // their stored values (6, 7); the others follow.
    RGBW,
    GRBW,
    RBGW,
    GBRW,
    BRGW,
    BGRW,
    WRGB,
    WRBG,
    WGRB,
    WGBR,
    WBRG,
    WBGR,
    COUNT,
};

// Names in ColorOrder order — the web, the console and the menus all read
// them here. A strip's wire order: position k carries the channel named by
// its k-th letter (a 3-letter order sends W, if any, last).
inline constexpr const char* kColorOrderNames[] = {
    "RGB",  "RBG",  "GRB",  "GBR",  "BRG",  "BGR",  "RGBW", "GRBW", "RBGW",
    "GBRW", "BRGW", "BGRW", "WRGB", "WRBG", "WGRB", "WGBR", "WBRG", "WBGR",
};
static_assert(sizeof(kColorOrderNames) / sizeof(kColorOrderNames[0]) ==
                  static_cast<size_t>(ColorOrder::COUNT),
              "one name per colour order");

// The first order that names W: the orders a 4-channel strip takes.
constexpr ColorOrder kFirstRgbwOrder = ColorOrder::RGBW;

inline const char* color_order_name(ColorOrder o) {
    const auto i = static_cast<size_t>(o);
    return i < static_cast<size_t>(ColorOrder::COUNT) ? kColorOrderNames[i] : "?";
}

// Whether `o` names W — an order only a 4-channel protocol can send.
constexpr bool order_has_white(ColorOrder o) {
    return o >= kFirstRgbwOrder && o < ColorOrder::COUNT;
}

// `o` in the family of `p`: a 3-channel strip drops the W of an RGBW order
// (WRGB → RGB: sent as is it would put an always-dark W on the red wire), an
// RGBW one takes W last after an RGB order (GRB → GRBW, the same wire bytes).
// An output without pixels keeps its order for when it has some again.
inline ColorOrder order_for_protocol(Protocol p, ColorOrder o) {
    if (!has_leds(p) || o >= ColorOrder::COUNT || order_has_white(o) == is_rgbw(p)) return o;
    const char* name = kColorOrderNames[static_cast<size_t>(o)];
    char want[5]     = {};
    size_t n         = 0;
    for (const char* c = name; *c; ++c)
        if (*c != 'W') want[n++] = *c;
    if (is_rgbw(p)) want[n] = 'W';
    for (size_t i = 0; i < static_cast<size_t>(ColorOrder::COUNT); ++i) {
        const char* a = kColorOrderNames[i];
        size_t k      = 0;
        while (a[k] && a[k] == want[k])
            ++k;
        if (!a[k] && !want[k]) return static_cast<ColorOrder>(i);
    }
    return o;
}

// ────────────────────────────────────────────────────────────────────────────
// Timing — derived from f_PCLK (cf. docs/PROTOCOLS.md, Timings)
// ────────────────────────────────────────────────────────────────────────────

// PCLK frequency the 16-bit LED bus is configured at, system-wide (both the
// PARLIO TX and LCD_CAM backends clock at this rate).
// Changing this requires recomputing every Timing::samples_* constant.
constexpr uint32_t kPclkHz = 16'000'000;

// Worst-case sample count for one frame, used to size the PSRAM frame buffer.
// 1024 px × 32 bits (RGBW) × 40 samples (WS2811-slow) + 4480 (TRESET).
// At 2 bytes per sample, this gives ~2.6 MB per FB (PARLIO keeps three,
// the legacy LCD_CAM backend two). Buffers are sized to the frame actually
// configured, so this is a ceiling, not the steady-state footprint.
constexpr uint32_t kMaxPixelsPerChannel = 1024;
constexpr uint32_t kMaxBitsPerPixel     = 32;
constexpr uint32_t kMaxSamplesPerBit    = 40;
constexpr uint32_t kMaxResetSamples     = 4480;
constexpr uint32_t kMaxSamplesPerFrame  = kMaxPixelsPerChannel * kMaxBitsPerPixel *
                                             kMaxSamplesPerBit +
                                         kMaxResetSamples;

// Bounds on a clocked-SPI channel's requested bit clock.
//
// The floor is not a matter of taste. timing_for() turns the request into
// kPclkHz/clock samples per bit-clock, so a slow clock inflates the frame
// instead of shortening it: at kMaxPixelsPerChannel an APA102 frame is
// 4 + 4×1024 + 65 = 4165 bytes, i.e. 33320 samples per sample-per-clock. Below
// roughly 410 kHz that crosses kMaxSamplesPerFrame, the output backend refuses
// the frame, and the channel goes dark while logging once per frame — a config
// value that silently disables an output. 500 kHz keeps the worst case at
// 1066240 samples, well under the cap, and is already far slower than any
// APA102/LPD8806 strip needs. test_led_protocols pins this.
constexpr uint32_t kMinClockHz = 500'000;
constexpr uint32_t kMaxClockHz = kPclkHz / 2;

// Samples per logical "thing" — varies by protocol family.
struct Timing {
    // For 1-wire NRZ: samples high to encode '0' and '1', total samples per bit.
    uint16_t samples_t0h;
    uint16_t samples_t1h;
    uint16_t samples_bit;  // = T0H + T0L = T1H + T1L (within ±1 sample)

    // For clocked SPI-like: samples per full CLOCK cycle (must be even, ≥ 2).
    uint16_t samples_per_clock;

    // Frame-reset samples to keep DATA low after the last bit (latches the strip).
    uint32_t samples_reset;
};

// Returns a baked-in timing for the given protocol at compile time.
// `requested_clock_hz` is used only for clocked protocols and clamped to PCLK/2.
Timing timing_for(Protocol p, uint32_t requested_clock_hz = 4'000'000);

// ────────────────────────────────────────────────────────────────────────────
// Channel descriptor for the encoder
// ────────────────────────────────────────────────────────────────────────────

// Gamma correction of an output, applied to the SOURCE components (before the
// colour order and the gains of the fixture). gamma_x10: 10 = linear, 22 = gamma
// 2.2, clamped to [10, 40].
void build_gamma(uint8_t table[256], uint8_t gamma_x10);

// ────────────────────────────────────────────────────────────────────────────
// Pixel gaps — dead physical pixels inside a line
// ────────────────────────────────────────────────────────────────────────────

// A run of physical LEDs that carry no data: a sacrificial level-shift pixel at
// the head of a line, or a repeater / injector with an LED chip mid-line. Gaps
// are wiring, so they are indexed in physical (controller-side) order, whatever
// the fixture around them does. Live LEDs fill the positions around them.
constexpr size_t kMaxPixelGaps = 8;

struct PixelGap {
    uint16_t pos;  // first dead physical pixel, 0-based
    uint16_t len;  // 0 = unused slot
};

// Sorts by position, merges overlapping/adjacent runs and packs the used gaps
// first (unused slots zeroed). Returns the number of gaps in use.
inline size_t normalize_gaps(PixelGap* g, size_t n) {
    size_t used = 0;
    for (size_t i = 0; i < n; ++i)
        if (g[i].len) g[used++] = g[i];
    for (size_t i = 1; i < used; ++i)
        for (size_t j = i; j > 0 && g[j].pos < g[j - 1].pos; --j) {
            const PixelGap t = g[j];
            g[j]             = g[j - 1];
            g[j - 1]         = t;
        }
    size_t out = 0;
    for (size_t i = 0; i < used; ++i) {
        const uint32_t end = static_cast<uint32_t>(g[i].pos) + g[i].len;
        if (out && g[i].pos <= static_cast<uint32_t>(g[out - 1].pos) + g[out - 1].len) {
            const uint32_t prev_end = static_cast<uint32_t>(g[out - 1].pos) + g[out - 1].len;
            if (end > prev_end) g[out - 1].len = static_cast<uint16_t>(end - g[out - 1].pos);
        } else {
            g[out++] = g[i];
        }
    }
    for (size_t i = out; i < n; ++i)
        g[i] = PixelGap{ 0, 0 };
    return out;
}

// Number of gaps in use in a normalized array (they are packed first).
inline size_t gap_count(const PixelGap* g, size_t n) {
    size_t k = 0;
    while (k < n && g[k].len)
        ++k;
    return k;
}

// Physical pixels a line of `live` live pixels spans: every gap that starts
// before the end of the line (as extended by the gaps before it) is inside it.
inline uint32_t physical_count(uint32_t live, const PixelGap* g, size_t n) {
    uint32_t phys = live;
    for (size_t i = 0; i < n && g[i].len; ++i) {
        if (g[i].pos >= phys) break;
        phys += g[i].len;
    }
    return phys;
}

// Live pixels among the first `phys` physical positions.
inline uint32_t live_within(uint32_t phys, const PixelGap* g, size_t n) {
    uint32_t dead = 0;
    for (size_t i = 0; i < n && g[i].len; ++i) {
        if (g[i].pos >= phys) break;
        const uint32_t end  = static_cast<uint32_t>(g[i].pos) + g[i].len;
        dead               += (end < phys ? end : phys) - g[i].pos;
    }
    return phys - dead;
}

// Live index of physical position `p`, or -1 when it falls in a gap.
inline int32_t live_index(uint32_t p, const PixelGap* g, size_t n) {
    uint32_t dead_before = 0;
    for (size_t i = 0; i < n && g[i].len; ++i) {
        if (p < g[i].pos) break;
        if (p < static_cast<uint32_t>(g[i].pos) + g[i].len) return -1;
        dead_before += g[i].len;
    }
    return static_cast<int32_t>(p - dead_before);
}

// ────────────────────────────────────────────────────────────────────────────
// Fixtures
// ────────────────────────────────────────────────────────────────────────────

// A run of physical LEDs that is one luminaire (a bar, a tube), and its own
// settings. Physical positions, like the gaps (0 = first on the wire); fixtures
// never overlap, a gap inside one only shortens it, and an LED in none is dark.
//
// An output is its fixtures: it has one at least and ends with the last of
// them. Nothing else says how long it is.
struct Fixture {
    uint16_t pos;        // first physical LED, 0-based
    uint16_t len;        // LEDs, dead ones included; 0 = unused slot
    uint8_t brightness;  // 0..255, full at 255
    uint8_t wb[3];       // white balance: the gain of R, G and B, full at 255
    uint8_t grouping;    // LEDs that show one pixel, 1..kMaxGrouping
    uint8_t white;       // what an RGBW one does with its white LED (config::kWhite*)
    uint8_t profile;     // its DMX profile (index in config::ProfileBank)
    bool reversed;       // mounted the other way round: its pixel 0 is its last LED
};
constexpr size_t kMaxFixtures  = 32;
constexpr uint8_t kMaxGrouping = 8;

inline size_t fixture_count(const Fixture* f, size_t n) {
    size_t k = 0;
    while (k < n && f[k].len)
        ++k;
    return k;
}

// The source buffer of an output holds the pixels of its fixtures one after the
// other, in the order of the wire, each from its start to its end as it hangs:
// one pixel for `grouping` live LEDs, the last one for what is left.
inline uint32_t fixture_pixels(uint32_t live, uint8_t grouping) {
    const uint32_t group = grouping ? grouping : 1;
    return (live + group - 1) / group;
}

struct ChannelDesc {
    Protocol protocol;
    ColorOrder color_order;
    uint16_t pixel_count;            // LEDs on the wire, dead ones included
    uint8_t bus_bit_data;            // which bit of the 16-bit bus carries DATA   (0..15)
    uint8_t bus_bit_clock;           // which bit carries CLOCK (clocked protocols only)
    uint32_t clock_hz;               // requested CLOCK rate (clocked only)
    const uint8_t* gamma = nullptr;  // build_gamma(), null = linear
    // What is on the wire (normalized). Null = a plain strip, pixel n on LED n.
    const Fixture* fixtures = nullptr;
    uint8_t fixture_count   = 0;
    // Its dead LEDs (normalized), sent black.
    const PixelGap* gaps = nullptr;
    uint8_t gap_count    = 0;
    // The cards of a RibBit line. Null on any other output, and when the cards do
    // not matter: how many LEDs would do.
    const ribbit::Line* line = nullptr;
};

// Goes along the wire of an output, from its first LED, and says which pixel of
// the source buffer each one shows: the one place where the direction, the
// grouping and the dead LEDs of the fixtures count.
//
// The description may change under it, at a commit of the configuration: every
// fixture is read once, and no pixel past the end of a buffer comes out of it.
class Walk {
  public:
    explicit Walk(const ChannelDesc& d) : d_(d) {}

    // The pixel of LED `led`, -1 when it stays dark. Never asked backwards.
    int32_t pixel(uint32_t led) {
        if (led >= until_) enter(led);
        if (dark_) return -1;
        const uint32_t at   = at_ + (led - from_);
        const uint32_t rank = reversed_ ? live_ - 1 - at : at;
        return static_cast<int32_t>(first_ + (group_ == 1 ? rank : rank / group_));
    }
    // What component `c` (0 R, 1 G, 2 B, 3 W) of that LED is multiplied by, full at
    // 65536: its brightness, and its white balance on the three colours.
    uint32_t gain(size_t c) const { return gain_[c]; }

  private:
    // LED `led` starts a run: [from_, until_) is all dark or all of one fixture.
    void enter(uint32_t led) {
        from_  = led;
        until_ = UINT32_MAX;
        dark_  = false;
        if (!d_.fixtures) {
            at_ = led;
            return;
        }
        Fixture f{};
        uint32_t end = 0;
        for (;; ++k_) {
            if (k_ >= d_.fixture_count) {
                dark_ = true;
                return;
            }
            f   = d_.fixtures[k_];
            end = static_cast<uint32_t>(f.pos) + f.len;
            if (end > d_.pixel_count) end = d_.pixel_count;
            if (led < end || f.pos >= d_.pixel_count) break;
            if (measured_ != k_) measure(f, end);
            first_ += fixture_pixels(live_, group_);
        }
        if (led < f.pos) {
            dark_  = true;
            until_ = f.pos;
            return;
        }
        if (measured_ != k_) measure(f, end);
        until_ = end;
        for (size_t i = 0; i < d_.gap_count; ++i) {
            const PixelGap g       = d_.gaps[i];
            const uint32_t gap_end = static_cast<uint32_t>(g.pos) + g.len;
            if (gap_end <= led) continue;
            dark_             = led >= g.pos;
            const uint32_t to = dark_ ? gap_end : g.pos;
            if (to < until_) until_ = to;
            break;
        }
        at_ = live_within(led, d_.gaps, d_.gap_count) - live_within(f.pos, d_.gaps, d_.gap_count);
        if (at_ > live_ || (!dark_ && until_ - led > live_ - at_) ||
            first_ + fixture_pixels(live_, group_) > kMaxPixelsPerChannel)
            dark_ = true;
    }
    void measure(const Fixture& f, uint32_t end) {
        measured_ = k_;
        live_ = live_within(end, d_.gaps, d_.gap_count) - live_within(f.pos, d_.gaps, d_.gap_count);
        group_    = f.grouping ? f.grouping : 1;
        reversed_ = f.reversed;
        for (size_t c = 0; c < 3; ++c)
            gain_[c] = (f.wb[c] + 1u) * (f.brightness + 1u);
        gain_[3] = 256u * (f.brightness + 1u);
    }

    const ChannelDesc& d_;
    uint32_t from_ = 0, until_ = 0;  // the run
    uint32_t at_    = 0;             // live LEDs of the fixture before the run
    uint32_t live_  = 0;             // in the fixture
    uint32_t first_ = 0;             // pixel of the buffer it starts on
    uint32_t gain_[4]{ 65536, 65536, 65536, 65536 };
    size_t k_ = 0, measured_ = SIZE_MAX;
    uint8_t group_ = 1;
    bool reversed_ = false, dark_ = false;
};

// ────────────────────────────────────────────────────────────────────────────
// Encoder entry point
// ────────────────────────────────────────────────────────────────────────────

// Encode `pixels` (the source buffer of the output, see Walk) into `out_samples`
// using the channel's protocol. `out_samples` must be at least
// `encoded_size_samples(desc)` words wide. Existing bits in `out_samples`
// outside this channel's bus_bit_data/bus_bit_clock are preserved (OR-ed),
// allowing 8 channels to share the same DMA buffer.
//
// Returns the number of samples actually written.
size_t encode_channel(const ChannelDesc& desc, const uint8_t* pixels, uint16_t* out_samples,
                      size_t out_samples_capacity);

// Worst-case sample count for `desc`, used for buffer sizing.
size_t encoded_size_samples(const ChannelDesc& desc);

// ────────────────────────────────────────────────────────────────────────────
// RibBit lines
// ────────────────────────────────────────────────────────────────────────────

// The image of a line as bytes: the header, then the slice of every card, its
// LEDs in the order of the strip, colours corrected. Returns the bytes written,
// 0 when they do not fit or when `desc` is no line.
size_t encode_image(const ChannelDesc& desc, const uint8_t* pixels, uint8_t* out, size_t capacity);

}  // namespace pixfrog::led
