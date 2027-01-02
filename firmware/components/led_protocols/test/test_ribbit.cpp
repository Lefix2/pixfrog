// RibBit: the frames and the answers of docs/RIBBIT.md, the bytes of a line on
// the bus read back as a card would, and the search for the cards on a line
// that is simulated — supplies that are off, bars that start, a bad cable.

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include "led_protocols.h"
#include "ribbit_logic.h"
#include "whole_frame.h"

using namespace pixfrog;
using Bytes = std::vector<uint8_t>;

static int g_pass = 0;
static int g_fail = 0;

#define EXPECT_EQ(a, b)                                                                            \
    do {                                                                                           \
        const auto _a = (a);                                                                       \
        const auto _b = (b);                                                                       \
        if (_a == _b) {                                                                            \
            ++g_pass;                                                                              \
        } else {                                                                                   \
            ++g_fail;                                                                              \
            std::printf("FAIL %s:%d  %s (%lld) != %s (%lld)\n", __FILE__, __LINE__, #a,            \
                        static_cast<long long>(_a), #b, static_cast<long long>(_b));               \
        }                                                                                          \
    } while (0)
#define EXPECT_TRUE(c) EXPECT_EQ(static_cast<bool>(c), true)

static ribbit::Card bar(uint16_t pixels, uint8_t bpp = 3, uint8_t strip = 1) {
    ribbit::Card c{};
    c.model  = ribbit::kBar;
    c.pixels = pixels;
    c.strip  = static_cast<uint8_t>(bpp | (strip << 4));
    c.most   = 480;
    return c;
}
static ribbit::Card supply() {
    ribbit::Card c{};
    c.model = ribbit::kSupply;
    c.most  = 8000;
    return c;
}
static ribbit::Line line_of(const std::vector<ribbit::Card>& cards) {
    ribbit::Line l{};
    for (const auto& c : cards)
        l.cards[l.count++] = c;
    return l;
}

static void test_crcs() {
    const auto* s = reinterpret_cast<const uint8_t*>("123456789");
    EXPECT_EQ(ribbit::crc8(s, 9), 0xF4);
    EXPECT_EQ(ribbit::crc16(s, 9), 0x29B1);
}

// The example of docs/RIBBIT.md, byte for byte.
static void test_the_example_of_the_spec() {
    uint8_t f[64];
    size_t n             = ribbit::kHeaderBytes;
    f[n + 3]             = ribbit::kOutputOn;
    n                   += ribbit::close_slice(f + n, ribbit::kKindOutput, 1);
    const uint8_t px[6]  = { 0xFF, 0, 0, 0, 0xFF, 0 };
    std::memcpy(f + n + 3, px, 6);
    n += ribbit::close_slice(f + n, ribbit::kKindPixels, 6);
    ribbit::put_header(f, 2, ribbit::kAskStatus, n - ribbit::kHeaderBytes);
    const Bytes want = { 0x01, 0x00, 0x02, 0x00, 0x11, 0x00, 0x47, 0x10, 0x01, 0x00, 0x01, 0x76,
                         0xB8, 0x01, 0x06, 0x00, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0x00, 0xDA, 0x24 };
    EXPECT_TRUE(Bytes(f, f + n) == want);

    const Bytes answer = { 0x00, 0x21, 0x00, 0x00, 0x1F, 0x68, 0x12, 0xB3, 0x04,
                           0x89, 0x03, 0xC2, 0x03, 0x00, 0x00, 0x00, 0xC7, 0xB0 };
    uint8_t a[ribbit::kAnswerBytes];
    EXPECT_TRUE(ribbit::find_answer(answer.data(), answer.size(), 0, a));
    EXPECT_TRUE(!ribbit::find_answer(answer.data(), answer.size(), 1, a));
    // Behind the byte a BREAK may leave; cut; with a bit that turned.
    Bytes heard = answer;
    heard.insert(heard.begin(), 0x00);
    EXPECT_TRUE(ribbit::find_answer(heard.data(), heard.size(), 0, a));
    EXPECT_TRUE(!ribbit::find_answer(heard.data(), heard.size() - 1, 0, a));
    heard[6] ^= 0x10;
    EXPECT_TRUE(!ribbit::find_answer(heard.data(), heard.size(), 0, a));
}

// One line of the bus read as a card does it: a BREAK, then bytes 8N1. Returns
// false on a frame that is not clean.
static bool read_line(const std::vector<uint16_t>& s, int bit, unsigned per_bit, Bytes& out) {
    out.clear();
    const auto at = [&](size_t i) { return (s[i] >> bit) & 1; };
    size_t i      = 0;
    while (i < s.size() && at(i))
        ++i;
    size_t low = 0;
    for (; i < s.size() && !at(i); ++i)
        ++low;
    if (low != ribbit::kBreakBits * per_bit) return false;
    size_t high = 0;
    for (; i < s.size() && at(i); ++i)
        ++high;
    if (high != ribbit::kMarkBits * per_bit) return false;
    while (i + 10 * per_bit <= s.size()) {
        uint8_t v = 0;
        for (unsigned b = 0; b < 10; ++b)
            for (unsigned k = 0; k < per_bit; ++k) {
                const int level = at(i + b * per_bit + k);
                if (b == 0 && level) return false;
                if (b == 9 && !level) return false;
                if (b && b < 9 && k == 0 && level) v = static_cast<uint8_t>(v | (1u << (b - 1)));
                if (b && b < 9 && level != ((v >> (b - 1)) & 1)) return false;
            }
        out.push_back(v);
        i           += 10 * per_bit;
        size_t idle  = 0;
        while (i < s.size() && at(i)) {
            ++i;
            ++idle;
        }
        if (i == s.size()) return idle >= ribbit::kPauseUs * (led::kPclkHz / 1'000'000);
        if (idle) return false;  // a hole between two bytes
    }
    return false;
}

static led::ChannelDesc desc_of(const ribbit::Line& l, led::Protocol p, uint16_t px,
                                uint32_t clock_hz = ribbit::kFastBaud) {
    led::ChannelDesc d{};
    d.protocol    = p;
    d.color_order = led::ColorOrder::GRB;  // of a strip: a line does not look at it
    d.pixel_count = px;
    d.clock_hz    = clock_hz;
    d.line        = &l;
    return d;
}

// Supply, bar, a bar nobody has set, bar: each gets its slice, the LEDs of the
// output go to the bars in order, and what is past the output is dark.
static void test_the_image_of_a_line() {
    const auto l        = line_of({ supply(), bar(2), bar(0), bar(2) });
    const auto d        = desc_of(l, led::Protocol::RibBit, 3);
    const uint8_t px[9] = { 1, 2, 3, 4, 5, 6, 7, 8, 9 };
    uint8_t out[256];
    const size_t n = led::encode_image(d, px, out, sizeof(out));
    EXPECT_EQ(n, ribbit::image_bytes(l));
    EXPECT_EQ(n, size_t{ 7 + 6 + 11 + 5 + 11 });
    EXPECT_EQ(out[2], 0);  // nobody answers
    EXPECT_EQ(ribbit::le16(out + 4), n - 7);
    EXPECT_EQ(out[6], ribbit::crc8(out, 6));
    const uint8_t* s = out + 7;
    EXPECT_EQ(s[0], ribbit::kKindOutput);
    EXPECT_EQ(s[3], 1);
    s                      += 6;
    const uint8_t first[9]  = { 1, 6, 0, 1, 2, 3, 4, 5, 6 };
    EXPECT_EQ(std::memcmp(s, first, 9), 0);
    EXPECT_EQ(ribbit::le16(s + 9), ribbit::crc16(s, 9));
    s += 11;
    EXPECT_EQ(s[0], ribbit::kKindNone);
    EXPECT_EQ(ribbit::le16(s + 1), 0);
    s                     += 5;
    const uint8_t last[9]  = { 1, 6, 0, 7, 8, 9, 0, 0, 0 };
    EXPECT_EQ(std::memcmp(s, last, 9), 0);

    EXPECT_EQ(led::encode_image(d, px, out, n - 1), 0u);  // no room
    auto strip     = d;
    strip.protocol = led::Protocol::WS2815;
    EXPECT_EQ(led::encode_image(strip, px, out, sizeof(out)), 0u);
    strip      = d;
    strip.line = nullptr;
    EXPECT_EQ(led::encode_image(strip, px, out, sizeof(out)), 0u);
}

// More LEDs than an output sends: the bars that fit, the others stay dark.
static void test_a_line_that_is_too_long() {
    auto l = line_of({ supply() });
    for (int i = 0; i < 12; ++i)
        l.cards[l.count++] = bar(120, 4);
    EXPECT_EQ(ribbit::cards_served(l), 9u);  // 8 x 120 = 960
    std::vector<uint8_t> out(ribbit::kImageMax);
    const std::vector<uint8_t> px(4096, 0x55);
    const size_t n = led::encode_image(desc_of(l, led::Protocol::RibBit, 1024), px.data(),
                                       out.data(), out.size());
    EXPECT_EQ(n, ribbit::image_bytes(l));
    EXPECT_EQ(n, size_t{ 7 + 6 + 8 * 365 + 4 * 5 });
    EXPECT_EQ(out[n - 5], ribbit::kKindNone);
    // The worst there is still fits the buffer and the frame.
    for (auto& c : l.cards)
        c = bar(0xFFFF, 4);
    l.count = ribbit::kCardsMax;
    EXPECT_EQ(ribbit::image_bytes(l), size_t{ 7 + 40 * 5 });
    EXPECT_TRUE(ribbit::frame_samples(ribbit::kImageMax, ribbit::kSlowBaud, led::kPclkHz) <
                led::kMaxSamplesPerFrame);
}

// A bar with a white LED gets R, G, B like the others: its white is its own affair.
static void test_white_on_a_line() {
    const auto l        = line_of({ bar(1, 4), bar(1, 3) });
    const uint8_t px[6] = { 10, 20, 30, 40, 50, 60 };
    uint8_t out[64];
    const size_t n = led::encode_image(desc_of(l, led::Protocol::RibBit, 2), px, out, sizeof(out));
    const uint8_t first[6] = { 1, 3, 0, 10, 20, 30 };
    EXPECT_EQ(n, size_t{ 7 + 8 + 8 });
    EXPECT_EQ(std::memcmp(out + 7, first, 6), 0);
    EXPECT_TRUE(ribbit::has_white(l.cards[0]) && !ribbit::has_white(l.cards[1]));
    EXPECT_TRUE(!ribbit::has_white(supply()));
    EXPECT_EQ(led::bytes_per_pixel(led::Protocol::RibBit), 3u);
}

// The frame that writes one setting: nothing for the cards before, nothing after.
static void test_the_frame_of_a_setting() {
    uint8_t out[ribbit::kSettingFrameMax];
    const size_t n = ribbit::setting_frame(2, ribbit::kKeyWhite, 2, out);
    EXPECT_EQ(n, size_t{ 7 + 5 + 5 + 8 });
    EXPECT_EQ(out[2], 0);
    EXPECT_EQ(ribbit::le16(out + 4), n - 7);
    EXPECT_EQ(out[6], ribbit::crc8(out, 6));
    EXPECT_EQ(out[7], ribbit::kKindNone);
    const uint8_t slice[6] = { 0x20, 3, 0, 5, 2, 0 };
    EXPECT_EQ(std::memcmp(out + 17, slice, 6), 0);
    EXPECT_EQ(ribbit::le16(out + 23), ribbit::crc16(out + 17, 6));
    EXPECT_TRUE(ribbit::setting_frame(ribbit::kCardsMax - 1, 5, 1, out) ==
                ribbit::kSettingFrameMax);
}

// Every line comes back off the bus as it was, at both rates, alone or beside
// strips that do not move.
static void test_lines_on_the_bus() {
    std::vector<Bytes> data;
    for (size_t i = 0; i < 8; ++i) {
        Bytes b;
        for (size_t k = 0; k < 9 + 53 * i; ++k)
            b.push_back(static_cast<uint8_t>(k * 37 + i * 101));
        data.push_back(b);
    }
    for (const bool beside : { false, true }) {
        std::vector<led::LineBytes> lines;
        size_t samples = 0;
        for (size_t i = beside ? 1 : 0; i < 8; ++i) {
            const uint32_t baud = i % 3 == 1 ? ribbit::kSlowBaud : ribbit::kFastBaud;
            lines.push_back({ data[i].data(), data[i].size(), static_cast<uint8_t>(i * 2), baud });
            const size_t need = ribbit::frame_samples(data[i].size(), baud, led::kPclkHz);
            if (need > samples) samples = need;
        }
        led::ChannelDesc strip{};
        strip.protocol     = led::Protocol::WS2815;
        strip.color_order  = led::ColorOrder::RGB;
        strip.pixel_count  = 20;
        strip.bus_bit_data = 0;
        Bytes px(60);
        for (size_t k = 0; k < px.size(); ++k)
            px[k] = static_cast<uint8_t>(k * 11);
        const size_t strip_len = led::encoded_size_samples(strip);
        if (beside && strip_len > samples) samples = strip_len;
        samples += 500;  // at rest to the end
        std::vector<led::ChannelDesc> descs;
        std::vector<const uint8_t*> pixels;
        if (beside) {
            descs.push_back(strip);
            pixels.push_back(px.data());
        }
        const auto bus   = whole_frame(descs, pixels, samples, lines);
        const auto alone = whole_frame(descs, pixels, samples);
        EXPECT_EQ(bus.size(), samples);
        for (const auto& l : lines) {
            Bytes got;
            EXPECT_TRUE(read_line(bus, l.bus_bit, l.baud == ribbit::kFastBaud ? 2 : 4, got));
            EXPECT_TRUE(got == Bytes(l.bytes, l.bytes + l.count));
        }
        // The other bits: the strip as it was, nothing on the rest.
        uint16_t theirs = 0;
        for (const auto& l : lines)
            theirs = static_cast<uint16_t>(theirs | (1u << l.bus_bit));
        bool same = true;
        for (size_t i = 0; i < samples; ++i)
            same = same && (bus[i] & ~theirs) == (alone[i] & ~theirs);
        EXPECT_TRUE(same);
    }
}

// The figures of docs/RIBBIT.md, What fits, without the slot of the answer.
static void test_the_time_of_a_line() {
    // All that an output sends.
    auto l = line_of({ supply() });
    for (int i = 0; i < 10; ++i)
        l.cards[l.count++] = bar(100, 4, 2);
    for (int i = 1; i <= 10; ++i)
        l.cards[i].pixels = i <= 8 ? 120 : 32;
    auto d          = desc_of(l, led::Protocol::RibBit, 1024);
    const double ms = 1000.0 / led::kPclkHz;
    EXPECT_TRUE(led::encoded_size_samples(d) * ms > 3.93 &&
                led::encoded_size_samples(d) * ms < 3.97);
    d.clock_hz = ribbit::kSlowBaud;
    EXPECT_TRUE(led::encoded_size_samples(d) * ms > 7.85 &&
                led::encoded_size_samples(d) * ms < 7.91);
    // Without the cards, by the LEDs: it has to grow with them.
    d.line            = nullptr;
    d.pixel_count     = 100;
    const size_t few  = led::encoded_size_samples(d);
    d.pixel_count     = 1024;
    const size_t many = led::encoded_size_samples(d);
    EXPECT_TRUE(many > few && many < led::kMaxSamplesPerFrame);
    // Not a strip: the encoders of the strips leave it alone.
    std::vector<uint16_t> bus(many, 0);
    const Bytes px(4096, 0xFF);
    const uint8_t* p = px.data();
    EXPECT_EQ(led::encode_channel(d, p, bus.data(), bus.size()), 0u);
    const auto frame = whole_frame({ d }, { p }, 4000);
    EXPECT_EQ(std::count(frame.begin(), frame.end(), 0), 4000);
}

static void test_who_offers_what() {
    using P = led::Protocol;
    EXPECT_TRUE(led::offered(P::Off, false) && led::offered(P::LPD8806, false));
    EXPECT_TRUE(!led::offered(P::RibBit, false));
    EXPECT_TRUE(led::offered(P::RibBit, true));
    EXPECT_TRUE(!led::offered(P::DMX512, false) && led::offered(P::DMX512, true));
    EXPECT_TRUE(!led::offered(P::COUNT, true) && !led::offered(static_cast<P>(200), true));
    EXPECT_EQ(led::protocol_from_name("ribbit", true), 10);
    EXPECT_EQ(led::protocol_from_name("RibBitW", true), -1);  // the bars know their white LED
    EXPECT_EQ(led::protocol_from_name("RibBit", false), -1);
    EXPECT_EQ(led::protocol_from_name("ws2812b", false), 2);
    EXPECT_EQ(led::protocol_from_name("WS2812", true), -1);
    EXPECT_EQ(led::protocol_from_name("", true), -1);
    EXPECT_TRUE(std::strcmp(led::protocol_name(P::COUNT), "?") == 0);
    EXPECT_TRUE(std::strcmp(led::protocol_name(P::RibBit), "RibBit") == 0);
    // The knob: over what is not offered, and no further than the ends.
    EXPECT_TRUE(led::step_protocol(P::DMX512, 1, true) == P::RibBit);
    EXPECT_TRUE(led::step_protocol(P::RibBit, -1, true) == P::DMX512);
    EXPECT_TRUE(led::step_protocol(P::RibBit, -1, false) == P::LPD8806);
    EXPECT_TRUE(led::step_protocol(P::LPD8806, 1, false) == P::LPD8806);
    EXPECT_TRUE(led::step_protocol(P::RibBit, 1, true) == P::RibBit);
    EXPECT_TRUE(led::step_protocol(P::Off, -1, true) == P::Off);
}

// ── A line on the table ─────────────────────────────────────────────────────

struct SimCard {
    ribbit::Card id;
    uint32_t starts_ms  = 300;   // from its 48 V to its first answer
    bool answers        = true;  // false: its answer arrives damaged
    uint32_t on_since   = 0;
    bool powered        = false;
    bool output         = false;  // a supply
    uint32_t pixels_got = 0;
    bool obeys          = true;  // false: it does not take a setting
};

class SimLine final : public ribbit::Wire {
  public:
    explicit SimLine(std::vector<SimCard> cards) : cards_(std::move(cards)) { power(); }

    void send(const uint8_t* f, size_t n) override {
        ++frames;
        EXPECT_EQ(f[6], ribbit::crc8(f, 6));
        EXPECT_EQ(size_t{ ribbit::le16(f + 4) } + 7, n);
        size_t at = 7;
        for (size_t i = 0; i < cards_.size() && at < n && awake(i); ++i) {
            const size_t len = ribbit::le16(f + at + 1);
            EXPECT_EQ(ribbit::le16(f + at + 3 + len), ribbit::crc16(f + at, 3 + len));
            if (f[at] == ribbit::kKindPixels) ++cards_[i].pixels_got;
            if (f[at] == ribbit::kKindSettings && cards_[i].obeys && f[at + 3] == ribbit::kKeyWhite)
                cards_[i].id.kinds = static_cast<uint8_t>(f[at + 4] << 6 | 0x1D);
            if (f[at] == ribbit::kKindOutput && cards_[i].id.model == ribbit::kSupply)
                cards_[i].output = f[at + 3] & 1;
            at += 5 + len;
        }
        power();
    }

    ribbit::Reply ask(const uint8_t* f, size_t n, uint8_t out[ribbit::kAnswerBytes]) override {
        send(f, n);
        ++now;
        const size_t who = f[2];
        EXPECT_TRUE(who >= 1);
        EXPECT_EQ(f[3], ribbit::kAskIdentity);
        for (size_t i = 0; i < who; ++i)
            if (i >= cards_.size() || !awake(i)) return ribbit::Reply::Silence;
        const SimCard& c = cards_[who - 1];
        if (!c.answers) return ribbit::Reply::Noise;
        out[0]  = 1;
        out[1]  = c.id.model;
        out[2]  = 1;
        out[3]  = 1;
        out[4]  = 7;
        out[5]  = static_cast<uint8_t>(c.id.pixels);
        out[6]  = static_cast<uint8_t>(c.id.pixels >> 8);
        out[7]  = c.id.kinds;
        out[8]  = c.id.strip;
        out[9]  = static_cast<uint8_t>(c.id.most);
        out[10] = static_cast<uint8_t>(c.id.most >> 8);
        for (int k = 0; k < 5; ++k)
            out[11 + k] = static_cast<uint8_t>(who * 16 + static_cast<size_t>(k));
        return ribbit::Reply::Good;
    }
    void wait_ms(uint32_t ms) override {
        now += ms;
        power();
    }
    void found(size_t n) override { told = n; }

    uint32_t pixels() const {
        uint32_t n = 0;
        for (const auto& c : cards_)
            n += c.pixels_got;
        return n;
    }

    uint32_t now  = 1000;
    size_t told   = 0;
    size_t frames = 0;

  private:
    bool awake(size_t i) const {
        return cards_[i].powered && now - cards_[i].on_since >= cards_[i].starts_ms;
    }
    // The first supply has its own; what follows one has power when it is on.
    void power() {
        bool live = true;
        for (size_t i = 0; i < cards_.size(); ++i) {
            SimCard& c      = cards_[i];
            const bool here = live || c.id.model == ribbit::kSupply;
            if (here && !c.powered) c.on_since = now;
            c.powered = here;
            if (c.id.model == ribbit::kSupply) live = c.output;
        }
    }
    std::vector<SimCard> cards_;
};

static std::vector<SimCard> a_line(size_t bars) {
    std::vector<SimCard> v;
    v.push_back({ supply() });
    v[0].starts_ms = 0;
    for (size_t i = 0; i < bars; ++i)
        v.push_back({ bar(static_cast<uint16_t>(i % 2 ? 60 : 120), 4, 2) });
    return v;
}

static void test_the_cards_are_found() {
    SimLine sim(a_line(10));
    ribbit::Line l;
    EXPECT_TRUE(ribbit::find_cards(sim, l) == ribbit::Found::Cards);
    EXPECT_EQ(l.count, 11);
    EXPECT_EQ(sim.told, 11u);
    EXPECT_EQ(l.cards[0].model, ribbit::kSupply);
    EXPECT_EQ(l.cards[0].most, 8000);
    EXPECT_EQ(l.cards[1].pixels, 120);
    EXPECT_EQ(l.cards[2].pixels, 60);
    EXPECT_TRUE(ribbit::has_white(l.cards[1]));
    EXPECT_EQ(l.cards[10].serial[0], 11 * 16);
    EXPECT_EQ(l.cards[3].fw[1], 7);
    EXPECT_EQ(sim.pixels(), 0u);  // the bars stay dark
    EXPECT_TRUE(sim.now - 1000 < 1000);
}

static void test_a_second_supply_on_the_line() {
    auto cards = a_line(3);
    cards.push_back({ supply() });
    for (int i = 0; i < 2; ++i)
        cards.push_back({ bar(60) });
    SimLine sim(cards);
    ribbit::Line l;
    EXPECT_TRUE(ribbit::find_cards(sim, l) == ribbit::Found::Cards);
    EXPECT_EQ(l.count, 7);
    EXPECT_EQ(l.cards[4].model, ribbit::kSupply);
    EXPECT_EQ(l.cards[6].pixels, 60);
}

static void test_lines_that_do_not_answer_well() {
    ribbit::Line l;
    SimLine nobody({});
    EXPECT_TRUE(ribbit::find_cards(nobody, l) == ribbit::Found::Nobody);
    EXPECT_EQ(l.count, 0);
    EXPECT_TRUE(nobody.now - 1000 < 1000);

    auto bad       = a_line(4);
    bad[3].answers = false;  // the cable before the third bar
    SimLine damaged(bad);
    EXPECT_TRUE(ribbit::find_cards(damaged, l) == ribbit::Found::Unread);
    EXPECT_EQ(l.count, 3);

    SimLine alone(a_line(0));  // a supply, and nothing behind it
    EXPECT_TRUE(ribbit::find_cards(alone, l) == ribbit::Found::Cards);
    EXPECT_EQ(l.count, 1);

    SimLine endless(a_line(60));
    EXPECT_TRUE(ribbit::find_cards(endless, l) == ribbit::Found::Overflow);
    EXPECT_EQ(l.count, ribbit::kCardsMax);
}

// A setting is done when the card says so itself.
static void test_the_white_of_a_bar() {
    auto cards     = a_line(3);
    cards[3].obeys = false;
    SimLine sim(cards);
    ribbit::Line l;
    EXPECT_TRUE(ribbit::find_cards(sim, l) == ribbit::Found::Cards);
    EXPECT_EQ(ribbit::white_mode(l.cards[2]), 0);
    EXPECT_TRUE(ribbit::set_white(sim, l, 2, 2));
    EXPECT_EQ(ribbit::white_mode(l.cards[2]), 2);
    EXPECT_EQ(l.cards[2].kinds & 0x3F, 0x1D);
    EXPECT_EQ(ribbit::white_mode(l.cards[1]), 0);  // the one before did not take it
    const uint32_t from = sim.now;
    EXPECT_TRUE(!ribbit::set_white(sim, l, 3, 1));
    EXPECT_EQ(ribbit::white_mode(l.cards[3]), 0);
    EXPECT_TRUE(sim.now - from < 1000);
    l.cards[1].serial[2] ^= 1;  // another card than the one that was found
    EXPECT_TRUE(!ribbit::set_white(sim, l, 1, 1));
    EXPECT_EQ(ribbit::white_mode(l.cards[1]), 0);
    SimLine nobody({});
    EXPECT_TRUE(!ribbit::set_white(nobody, l, 1, 1));
}

static void test_a_line_out_of_the_flash() {
    auto l     = line_of({ supply(), bar(60) });
    l.cards[5] = bar(9);
    ribbit::sanitize_line(l);
    EXPECT_EQ(l.count, 2);
    EXPECT_EQ(l.cards[5].pixels, 0);
    l.count = 41;
    ribbit::sanitize_line(l);
    EXPECT_EQ(l.count, 0);
    EXPECT_EQ(l.cards[0].model, 0);
}

int main() {
    test_crcs();
    test_the_example_of_the_spec();
    test_the_image_of_a_line();
    test_a_line_that_is_too_long();
    test_white_on_a_line();
    test_the_frame_of_a_setting();
    test_lines_on_the_bus();
    test_the_time_of_a_line();
    test_who_offers_what();
    test_the_cards_are_found();
    test_a_second_supply_on_the_line();
    test_lines_that_do_not_answer_well();
    test_the_white_of_a_bar();
    test_a_line_out_of_the_flash();
    std::printf("PASS=%d FAIL=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
