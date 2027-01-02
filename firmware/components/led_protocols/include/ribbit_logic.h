// RibBit — what goes on the pair between an output of the V2 shield and the
// cards of a RibBit line (docs/RIBBIT.md): the frames, the answers, and the search
// for the cards of a line.
//
// No IDF, no hardware: tested on a host against a line that is simulated.

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace pixfrog::ribbit {

// ── The cards ───────────────────────────────────────────────────────────────

constexpr uint8_t kBar    = 1;  // a LED bar or the controller of a strip
constexpr uint8_t kSupply = 4;  // gives the 48 V of what follows it

// One card, as its identity tells it. An NVS record: its size is frozen.
struct Card {
    uint8_t model;
    uint8_t strip;      // LEDs of a pixel in bits 0 to 3 (4: one is white), type in bits 4 to 7
    uint16_t pixels;    // 0: nobody has set it yet, the bar stays dark
    uint16_t most;      // a bar may draw, 0.1 W; a supply may give, mA
    uint8_t kinds;      // the KINDs it takes in bits 0 to 5, its white mode in bits 6 and 7
    uint8_t serial[5];  // tells a card that was replaced
    uint8_t fw[2];      // major, minor
};
static_assert(sizeof(Card) == 14, "Card is an NVS record: its size is frozen");

constexpr size_t kCardsMax = 40;  // the 32 fixtures of an output, and the supplies

struct Line {
    uint8_t count;  // cards, in the order of the cable
    uint8_t unused;
    Card cards[kCardsMax];
};

// A pixel is always R, G, B on the line. The card knows its strip: it puts the
// colours in order, and works out what goes on a white LED.
constexpr size_t kPixelBytes = 3;
inline bool has_white(const Card& c) {
    return c.model == kBar && (c.strip & 0x0F) == 4;
}
// What it does with that white LED: the values of config::white_mode().
inline uint8_t white_mode(const Card& c) {
    return c.kinds >> 6;
}
// A card that takes pixels, and has some.
inline bool lights(const Card& c) {
    return c.model == kBar && c.pixels > 0;
}

// What a record of the flash may hold is not trusted.
inline void sanitize_line(Line& l) {
    if (l.count > kCardsMax) l.count = 0;
    for (size_t i = l.count; i < kCardsMax; ++i)
        l.cards[i] = Card{};
}

// ── The frame ───────────────────────────────────────────────────────────────

constexpr uint8_t kTypeImage   = 0x01;
constexpr uint8_t kAskStatus   = 0;
constexpr uint8_t kAskIdentity = 1;

constexpr uint8_t kKindNone     = 0x00;
constexpr uint8_t kKindPixels   = 0x01;
constexpr uint8_t kKindOutput   = 0x10;
constexpr uint8_t kKindSettings = 0x20;
constexpr uint8_t kOutputOn     = 0x01;
constexpr uint8_t kKeyWhite     = 5;  // of a setting

constexpr size_t kHeaderBytes = 7;
constexpr size_t kSliceBytes  = 5;  // around the data of a slice
constexpr size_t kAnswerBytes = 18;

inline uint8_t crc8(const uint8_t* p, size_t n) {
    uint8_t c = 0;
    for (size_t i = 0; i < n; ++i) {
        c = static_cast<uint8_t>(c ^ p[i]);
        for (int b = 0; b < 8; ++b)
            c = static_cast<uint8_t>(c & 0x80 ? (c << 1) ^ 0x07 : c << 1);
    }
    return c;
}

// By tables of 16: a whole image goes through it, at every frame.
constexpr uint16_t kCrc16Nibble[16] = { 0x0000, 0x1021, 0x2042, 0x3063, 0x4084, 0x50A5,
                                        0x60C6, 0x70E7, 0x8108, 0x9129, 0xA14A, 0xB16B,
                                        0xC18C, 0xD1AD, 0xE1CE, 0xF1EF };
inline uint16_t crc16(const uint8_t* p, size_t n) {
    uint16_t c = 0xFFFF;
    for (size_t i = 0; i < n; ++i) {
        c = static_cast<uint16_t>((c << 4) ^ kCrc16Nibble[(c >> 12) ^ (p[i] >> 4)]);
        c = static_cast<uint16_t>((c << 4) ^ kCrc16Nibble[(c >> 12) ^ (p[i] & 0x0F)]);
    }
    return c;
}

// `reply`: position of the card that answers, 0 for none. `length`: bytes of
// slices that follow.
inline size_t put_header(uint8_t* out, uint8_t reply, uint8_t ask, size_t length) {
    out[0] = kTypeImage;
    out[1] = 0;
    out[2] = reply;
    out[3] = ask;
    out[4] = static_cast<uint8_t>(length);
    out[5] = static_cast<uint8_t>(length >> 8);
    out[6] = crc8(out, 6);
    return kHeaderBytes;
}

// The slice whose data are already at out + 3.
inline size_t close_slice(uint8_t* out, uint8_t kind, size_t length) {
    out[0]             = kind;
    out[1]             = static_cast<uint8_t>(length);
    out[2]             = static_cast<uint8_t>(length >> 8);
    const uint16_t crc = crc16(out, 3 + length);
    out[3 + length]    = static_cast<uint8_t>(crc);
    out[4 + length]    = static_cast<uint8_t>(crc >> 8);
    return kSliceBytes + length;
}

// LEDs an output can send. The first bar that goes past them stays dark, and so
// do those behind it.
constexpr size_t kLedsMax = 1024;

// The cards before that bar: all of them, as a rule.
inline size_t cards_served(const Line& l) {
    size_t leds = 0;
    for (size_t i = 0; i < l.count && i < kCardsMax; ++i) {
        if (lights(l.cards[i])) leds += l.cards[i].pixels;
        if (leds > kLedsMax) return i;
    }
    return l.count < kCardsMax ? l.count : kCardsMax;
}

// The card of the k-th bar that lights, from 0; -1 when there are fewer.
inline int card_of_bar(const Line& l, size_t k) {
    const size_t served = cards_served(l);
    for (size_t i = 0; i < served; ++i)
        if (lights(l.cards[i]) && k-- == 0) return static_cast<int>(i);
    return -1;
}

// Bytes of the image of a whole line, and the most there can be.
constexpr size_t kImageMax = kHeaderBytes + kCardsMax * (kSliceBytes + 1) + kLedsMax * kPixelBytes;
inline size_t image_bytes(const Line& l) {
    const size_t served = cards_served(l);
    size_t n            = kHeaderBytes;
    for (size_t i = 0; i < l.count && i < kCardsMax; ++i) {
        const Card& c  = l.cards[i];
        n             += kSliceBytes;
        if (c.model == kSupply)
            n += 1;
        else if (lights(c) && i < served)
            n += c.pixels * kPixelBytes;
    }
    return n;
}

// Before the cards are known: what `pixels` would take on a dozen of them.
inline size_t image_bytes_guess(size_t pixels) {
    return kHeaderBytes + 12 * kSliceBytes + pixels * kPixelBytes;
}

// The frame that puts the supplies of a line on, and nothing else.
constexpr size_t kPowerFrameMax = kHeaderBytes + kCardsMax * (kSliceBytes + 1);
inline size_t power_frame(const Line& l, uint8_t* out) {
    size_t n = kHeaderBytes;
    for (size_t i = 0; i < l.count && i < kCardsMax; ++i) {
        const bool supply = l.cards[i].model == kSupply;
        if (supply) out[n + 3] = kOutputOn;
        n += close_slice(out + n, supply ? kKindOutput : kKindNone, supply ? 1 : 0);
    }
    put_header(out, 0, 0, n - kHeaderBytes);
    return n;
}

// The frame that writes one setting in the card at `index`, and nothing else.
constexpr size_t kSettingBytes    = 3;  // the key, the value
constexpr size_t kSettingFrameMax = kHeaderBytes + kCardsMax * kSliceBytes + kSettingBytes;
inline size_t setting_frame(size_t index, uint8_t key, uint16_t value, uint8_t* out) {
    size_t n = kHeaderBytes;
    for (size_t i = 0; i < index && i < kCardsMax - 1; ++i)
        n += close_slice(out + n, kKindNone, 0);
    out[n + 3]  = key;
    out[n + 4]  = static_cast<uint8_t>(value);
    out[n + 5]  = static_cast<uint8_t>(value >> 8);
    n          += close_slice(out + n, kKindSettings, kSettingBytes);
    put_header(out, 0, 0, n - kHeaderBytes);
    return n;
}

// ── On the bus ──────────────────────────────────────────────────────────────

constexpr uint32_t kFastBaud = 8'000'000;
constexpr uint32_t kSlowBaud = 4'000'000;  // long cables, and the search

// The rate of an output, out of its clock setting.
constexpr uint32_t baud_for(uint32_t clock_hz) {
    return clock_hz >= kFastBaud ? kFastBaud : kSlowBaud;
}

constexpr unsigned kBreakBits = 24;  // at 0
constexpr unsigned kMarkBits  = 4;   // at 1, before the first byte
constexpr unsigned kPauseUs   = 20;  // idle, before the next BREAK

// Samples of one frame on a bus of `pclk_hz`. The encoder goes by steps of 20
// bits of the fast rate: that is what the sum is rounded up to.
constexpr size_t kStepTicks = 20;
inline size_t frame_samples(size_t bytes, uint32_t baud, uint32_t pclk_hz) {
    const size_t ticks_per_bit = kFastBaud / baud;
    const size_t lead          = (kBreakBits + kMarkBits) * ticks_per_bit;
    const size_t body          = bytes * 10 * ticks_per_bit;
    const size_t steps         = (lead + kStepTicks - 1) / kStepTicks +
                         (body + kStepTicks - 1) / kStepTicks;
    const size_t per_tick = pclk_hz / kFastBaud;
    return steps * kStepTicks * per_tick + static_cast<size_t>(pclk_hz / 1'000'000) * kPauseUs;
}

// ── The answer ──────────────────────────────────────────────────────────────

// Looks for an answer to `page` in what was heard: the BREAK may have left a
// byte before it. False when there is none that is whole.
inline bool find_answer(const uint8_t* heard, size_t n, uint8_t page, uint8_t out[kAnswerBytes]) {
    for (size_t at = 0; at + kAnswerBytes <= n; ++at) {
        const uint8_t* a = heard + at;
        if (a[0] != page) continue;
        const uint16_t crc = crc16(a, kAnswerBytes - 2);
        if (a[16] != static_cast<uint8_t>(crc) || a[17] != static_cast<uint8_t>(crc >> 8)) continue;
        memcpy(out, a, kAnswerBytes);
        return true;
    }
    return false;
}

inline uint16_t le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

inline Card card_of(const uint8_t a[kAnswerBytes]) {
    Card c{};
    c.model  = a[1];
    c.fw[0]  = a[3];
    c.fw[1]  = a[4];
    c.pixels = le16(a + 5);
    c.kinds  = a[7];
    c.strip  = a[8];
    c.most   = le16(a + 9);
    memcpy(c.serial, a + 11, sizeof(c.serial));
    return c;
}

// ── Who is on the line ──────────────────────────────────────────────────────

enum class Reply : uint8_t {
    Silence,
    Noise,  // something, that cannot be read
    Good,
};

// The pair, as the search needs it: the UART of the shield, or a line of a test.
class Wire {
  public:
    virtual void send(const uint8_t* frame, size_t n)                            = 0;
    virtual Reply ask(const uint8_t* frame, size_t n, uint8_t out[kAnswerBytes]) = 0;
    virtual void wait_ms(uint32_t ms)                                            = 0;
    virtual void found(size_t cards)                                             = 0;

  protected:
    ~Wire() = default;
};

enum class Found : uint8_t {
    Cards,     // one at least, and silence after the last one
    Nobody,    // no answer at all
    Unread,    // the card after the last one answers, and cannot be read
    Overflow,  // more than kCardsMax
};

// How long the next card is waited for. The first may still look for the rate.
// What follows a supply has just been powered: it starts.
constexpr uint32_t kFirstMs       = 500;
constexpr uint32_t kAfterSupplyMs = 3000;
constexpr uint32_t kNextMs        = 100;
constexpr uint32_t kAgainMs       = 5;

// Asks every position for its identity until nobody answers, and puts the
// supplies on as it meets them: the bars behind one have no power before. The
// bars stay dark, they get no pixel.
inline Found find_cards(Wire& wire, Line& line) {
    line = Line{};
    uint8_t frame[kPowerFrameMax];
    uint8_t answer[kAnswerBytes];
    while (true) {
        if (line.count == kCardsMax) return Found::Overflow;
        const bool after_supply = line.count && line.cards[line.count - 1].model == kSupply;
        const uint32_t patience = after_supply ? kAfterSupplyMs : line.count ? kNextMs : kFirstMs;
        bool good = false, noise = false;
        for (uint32_t ms = 0; !good && ms < patience; ms += kAgainMs) {
            if (after_supply) wire.send(frame, power_frame(line, frame));
            const size_t n = put_header(frame, static_cast<uint8_t>(line.count + 1), kAskIdentity,
                                        0);
            const Reply r  = wire.ask(frame, n, answer);
            good           = r == Reply::Good;
            noise          = noise || r == Reply::Noise;
            if (!good) wire.wait_ms(kAgainMs);
        }
        if (!good) return noise ? Found::Unread : line.count ? Found::Cards : Found::Nobody;
        line.cards[line.count++] = card_of(answer);
        wire.found(line.count);
    }
}

// How long a card has to take a setting: the first may still look for the rate,
// and it writes its flash.
constexpr uint32_t kSettingMs       = 500;
constexpr uint32_t kSettingResendMs = 50;

// Tells the card at `index` what to do with its white LED, and asks it who it is
// until its identity says so. False when it does not, or is not the card of `line`.
inline bool set_white(Wire& wire, Line& line, size_t index, uint8_t mode) {
    uint8_t frame[kSettingFrameMax];
    uint8_t question[kHeaderBytes];
    uint8_t answer[kAnswerBytes];
    const size_t n = setting_frame(index, kKeyWhite, mode, frame);
    put_header(question, static_cast<uint8_t>(index + 1), kAskIdentity, 0);
    for (uint32_t ms = 0; ms < kSettingMs; ms += kAgainMs) {
        if (ms % kSettingResendMs == 0) wire.send(frame, n);
        wire.wait_ms(kAgainMs);
        if (wire.ask(question, kHeaderBytes, answer) != Reply::Good) continue;
        const Card is = card_of(answer);
        if (memcmp(is.serial, line.cards[index].serial, sizeof(is.serial)) != 0) return false;
        if (white_mode(is) != mode) continue;
        line.cards[index] = is;
        return true;
    }
    return false;
}

}  // namespace pixfrog::ribbit
