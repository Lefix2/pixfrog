// The shield component against a model of the V2 shield: its two expanders on
// the I2C bus, and a RibBit line of cards on the pair of an output. What tells a
// V2 from a V1, the mode given to each output, and the one-shot search that
// turns the cards of a line into the fixtures of its output.

#include <cstring>
#include <vector>

#include "config_store.h"
#include "dmx_manager.h"
#include "harness.h"
#include "led_output.h"
#include "led_protocols.h"
#include "ribbit_logic.h"
#include "shield.h"
#include "shim_control.h"
#include "sim_line.h"
#include "soc/gpio_sig_map.h"

using namespace pixfrog;
using Bytes = std::vector<uint8_t>;

namespace {

const int kBus[16]      = { 2, 46, 4, -1, 22, -1, 23, -1, 26, -1, 27, -1, 5, -1, 3, -1 };
constexpr int kTransmit = 1;

// A TCA9535: a pointer, then the two ports of a pair of registers.
struct Expander : shim::I2cDevice {
    uint8_t reg[8]{ 0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0xFF, 0xFF };
    uint8_t at = 0;
    int writes = 0;
    bool write(const uint8_t* d, size_t n) override {
        if (!n) return false;
        at = d[0];
        for (size_t i = 1; i < n; ++i)
            reg[(at & 6) | ((at + i - 1) & 1)] = d[i];
        if (n > 1) ++writes;
        return true;
    }
    bool read(uint8_t* d, size_t n) override {
        for (size_t i = 0; i < n; ++i)
            d[i] = reg[(at & 6) | ((at + i) & 1)];
        return true;
    }
};
Expander g_modes, g_aux;

struct CardModel {
    uint8_t model;
    uint16_t pixels;
    uint8_t strip;
    uint16_t most;
    bool on          = false;  // a supply: its output
    int64_t ready_us = -1;     // it answers from then on; -1 = no power
    uint8_t white    = 0;      // what it does with its white LED
};

// The cards of a line in the order of the cable. A supply has its own power; the
// bars behind it have theirs once it is on.
struct LineModel : shim::UartDevice {
    std::vector<CardModel> cards;
    int frames = 0, answers = 0, bad = 0;
    size_t garbled = 0;  // this position answers what cannot be read
    void power() {
        bool live = false;
        for (auto& c : cards) {
            if (c.model == ribbit::kSupply) {
                if (c.ready_us < 0) c.ready_us = 0;
                live = c.on;
            } else if (live && c.ready_us < 0) {
                c.ready_us = shim::now_us() + 300'000;
            }
        }
    }
    Bytes heard(const Bytes& f, bool listening) override {
        ++frames;
        power();
        if (f.size() < ribbit::kHeaderBytes || ribbit::crc8(f.data(), 6) != f[6]) {
            ++bad;
            return {};
        }
        size_t at = ribbit::kHeaderBytes;
        for (size_t i = 0; i < cards.size() && at + ribbit::kSliceBytes <= f.size(); ++i) {
            const size_t len = ribbit::le16(&f[at + 1]);
            if (cards[i].model == ribbit::kSupply && f[at] == ribbit::kKindOutput && len == 1)
                cards[i].on = f[at + 3] & ribbit::kOutputOn;
            if (f[at] == ribbit::kKindSettings && len == 3 && f[at + 3] == ribbit::kKeyWhite)
                cards[i].white = f[at + 4];
            at += ribbit::kSliceBytes + len;
        }
        power();
        const size_t rep = f[2];
        if (!rep || rep > cards.size() || !listening) return {};
        const CardModel& c = cards[rep - 1];
        if (c.ready_us < 0 || shim::now_us() < c.ready_us) return {};
        ++answers;
        Bytes a(ribbit::kAnswerBytes, 0);
        a[0]               = f[3];
        a[1]               = c.model;
        a[3]               = 1;
        a[4]               = 2;
        a[5]               = static_cast<uint8_t>(c.pixels);
        a[6]               = static_cast<uint8_t>(c.pixels >> 8);
        a[7]               = static_cast<uint8_t>(c.white << 6 | 0x1D);
        a[8]               = c.strip;
        a[9]               = static_cast<uint8_t>(c.most);
        a[10]              = static_cast<uint8_t>(c.most >> 8);
        a[15]              = static_cast<uint8_t>(rep);
        const uint16_t crc = ribbit::crc16(a.data(), 16);
        a[16]              = static_cast<uint8_t>(crc);
        a[17]              = static_cast<uint8_t>(crc >> 8);
        if (rep == garbled) a[2] ^= 0x40;
        a.insert(a.begin(), 0);  // the BREAK, as the UART keeps it
        return a;
    }
};

CardModel supply(uint16_t ma = 6700) {
    return { ribbit::kSupply, 0, 0, ma };
}
CardModel bar(uint16_t px = 120, uint8_t bpp = 3, uint16_t dw = 360) {
    return { ribbit::kBar, px, static_cast<uint8_t>(bpp | (1 << 4)), dw };
}

void protocols(led::Protocol first, led::Protocol second = led::Protocol::Off) {
    for (size_t ch = 0; ch < config::kNumChannels; ++ch) {
        auto c     = config::get_channel(ch);
        c.protocol = ch == 0 ? first : ch == 1 ? second : led::Protocol::Off;
        c.clock_hz = 4'000'000;
        config::set_one_fixture(c, 10);
        config::set_line(ch, {});  // the bars of the test before
        config::set_channel(ch, c);
        dmx::mark_channel_dirty(ch);
    }
    dmx::handle_pending_remaps();
}

// What the render task does while the shield task waits.
void frame() {
    output::render_frame();
}

void attach_v2() {
    g_aux        = Expander{};
    g_modes      = Expander{};
    g_aux.reg[0] = 0x8F;  // 1000 on P04 to P07
    shim::i2c_attach(shield::kAuxAddress, &g_aux);
    shim::i2c_attach(shield::kModesAddress, &g_modes);
}

i2c_master_bus_handle_t bus() {
    static i2c_master_bus_handle_t b = nullptr;
    if (!b) {
        i2c_master_bus_config_t cfg{};
        i2c_new_master_bus(&cfg, &b);
    }
    return b;
}

shield::Pins pins() {
    return { bus(), kBus, kTransmit };
}

void run(int delays, void (*meanwhile)() = nullptr) {
    shim::run_task_for("shield", delays, meanwhile, true);
}
void search() {
    run(2000, frame);
}

void setup() {
    static bool once = false;
    if (!once) {
        shim::nvs_wipe();
        config::set_shield(config::Shield::V2);
        config::init();
        dmx::init();
        output::InitConfig c{};
        c.bus_gpio_16           = kBus;
        c.pclk_hz               = led::kPclkHz;
        c.max_samples_per_frame = led::kMaxSamplesPerFrame;
        c.transmit_gpio         = kTransmit;
        output::init(c);
        attach_v2();
        shield::start(pins());
        once = true;
    }
    config::set_shield(config::Shield::V2);
    shim::faults_clear();
    shim::uart_attach(nullptr);
    attach_v2();
}

}  // namespace

TEST(the_version_straps_tell_a_v2) {
    EXPECT_TRUE(shield::look(0, 7, 8) == config::Shield::V2);
    g_aux.reg[0] = 0x1F;  // an expander, but not this board
    EXPECT_TRUE(shield::look(0, 7, 8) == config::Shield::V1);
}

TEST(nobody_on_the_bus_is_a_v1) {
    shim::i2c_attach(shield::kAuxAddress, nullptr);
    EXPECT_TRUE(shield::look(0, 7, 8) == config::Shield::V1);
    // One lost answer is not a V1.
    shim::i2c_attach(shield::kAuxAddress, &g_aux);
    shim::i2c_nack_probes(1);
    EXPECT_TRUE(shield::look(0, 7, 8) == config::Shield::V2);
}

TEST(a_bus_that_does_not_work_says_nothing) {
    const int resets = shim::i2c_bus_resets();
    shim::fail_next(shim::Fault::I2cStuck, 3);
    EXPECT_TRUE(shield::look(0, 7, 8) == config::Shield::Unknown);
    EXPECT_EQ(shim::i2c_bus_resets(), resets + 3);
    shim::fail_next(shim::Fault::I2cStuck);  // freed by the reset
    EXPECT_TRUE(shield::look(0, 7, 8) == config::Shield::V2);
    shim::fail_next(shim::Fault::I2cBus);
    EXPECT_TRUE(shield::look(0, 7, 8) == config::Shield::Unknown);
}

TEST(without_a_v2_nothing_starts) {
    config::set_shield(config::Shield::V1);
    EXPECT_FALSE(shield::start(pins()));
    EXPECT_STREQ(shield::detect(0), "needs the V2 shield");
    EXPECT_EQ(g_modes.writes, 0);
}

TEST(each_output_gets_its_mode) {
    protocols(led::Protocol::RibBit, led::Protocol::APA102);
    shim::tasks_forget();
    EXPECT_TRUE(shield::start(pins()));
    EXPECT_EQ(g_modes.reg[2], 0x01);  // RS485_1
    EXPECT_EQ(g_modes.reg[3], 0x02);  // TXEN1_2
    EXPECT_EQ(g_modes.reg[6], 0x00);  // all sixteen driven
    EXPECT_EQ(g_modes.reg[7], 0x00);
    protocols(led::Protocol::WS2815);
    run(3);
    EXPECT_EQ(g_modes.reg[2], 0x00);
    EXPECT_EQ(g_modes.reg[3], 0x00);
    // An expander that lost its supply gets its modes back.
    protocols(led::Protocol::RibBit);
    run(3);
    g_modes = Expander{};
    run(30);
    EXPECT_EQ(g_modes.reg[2], 0x01);
    EXPECT_EQ(g_modes.reg[6], 0x00);
}

TEST(a_search_is_refused_with_its_reason) {
    protocols(led::Protocol::WS2815, led::Protocol::RibBit);
    EXPECT_STREQ(shield::detect(0), "the protocol of the output is not RibBit");
    EXPECT_STREQ(shield::detect(8), "no such output");
    EXPECT_TRUE(shield::detect(1) == nullptr);
    EXPECT_STREQ(shield::detect(1), "a line is being asked already");
    EXPECT_TRUE(shield::last_search().step == shield::Step::Running);
    search();
    EXPECT_TRUE(shield::last_search().step == shield::Step::Done);
    EXPECT_TRUE(shield::last_search().found == ribbit::Found::Nobody);
    EXPECT_EQ(config::get_channel(1).pixel_count, 10);  // nobody: left as it was
}

TEST(the_cards_of_a_line_become_its_fixtures) {
    protocols(led::Protocol::RibBit, led::Protocol::WS2815);
    LineModel line;
    line.cards = { supply(), bar(120), bar(60), supply(4000), bar(90) };
    shim::uart_attach(&line);
    frame();
    EXPECT_FALSE(output::held());
    EXPECT_TRUE(shim::gpio_out(2).enabled);
    EXPECT_TRUE(shield::detect(0) == nullptr);
    search();

    const shield::Search s = shield::last_search();
    EXPECT_TRUE(s.step == shield::Step::Done);
    EXPECT_TRUE(s.found == ribbit::Found::Cards);
    EXPECT_EQ(s.cards, 5);
    EXPECT_EQ(s.setup.supplies, 2);
    EXPECT_EQ(s.setup.bars, 3);
    EXPECT_EQ(line.bad, 0);
    EXPECT_EQ(line.answers, 5);
    char text[96];
    shield::describe(s, text, sizeof(text));
    EXPECT_STREQ(text, "2 supplies, 3 bars, 270 LEDs");

    const auto& c = config::get_channel(0);
    EXPECT_TRUE(c.protocol == led::Protocol::RibBit);
    EXPECT_EQ(c.pixel_count, 270);
    EXPECT_EQ(config::fixture_count(c.fixtures, config::kMaxFixtures), 3u);
    EXPECT_EQ(c.fixtures[1].pos, 120);
    EXPECT_EQ(c.fixtures[1].len, 60);
    const ribbit::Line& kept = config::get_line(0);
    EXPECT_EQ(kept.count, 5);
    EXPECT_EQ(kept.cards[3].most, 4000);
    EXPECT_EQ(kept.cards[2].serial[4], 3);
    EXPECT_EQ(kept.cards[0].fw[1], 2);

    // The bus has its pins back, and the UART is gone.
    dmx::handle_pending_remaps();
    frame();
    EXPECT_FALSE(output::held());
    EXPECT_EQ(shim::uart_baud(), 0);
    EXPECT_EQ(shim::gpio_out(2).signal, PARLIO_TX_DATA0_PAD_OUT_IDX);
    EXPECT_TRUE(shim::gpio_out(2).enabled);
    EXPECT_EQ(shim::gpio_level(kTransmit), 1u);
    EXPECT_EQ(shim::gpio_in_signal(UART1_RXD_PAD_IN_IDX), -1);
}

// Saves output `o` with `mode` on the white LED of fixture `f`, -1 for all.
const char* whites(size_t o, int f, uint8_t mode) {
    auto c = config::get_channel(o);
    for (int k = 0; k < static_cast<int>(config::kMaxFixtures); ++k)
        if (f < 0 || f == k) c.fixtures[k].white = mode;
    config::set_channel(o, c);
    return shield::write_bars(o, c);
}
bool asking() {
    return shield::last_search().step == shield::Step::Running;
}

TEST(a_bar_keeps_what_its_white_led_does) {
    protocols(led::Protocol::RibBit, led::Protocol::WS2815);
    LineModel line;
    line.cards = { supply(), bar(120, 4), bar(60, 3), bar(0, 4) };
    shim::uart_attach(&line);
    config::set_line(0, {});
    for (size_t o : { 0, 1 }) {  // no bar is known there, no line here
        EXPECT_TRUE(whites(o, -1, config::kWhiteAdd) == nullptr);
        EXPECT_FALSE(asking());
    }
    EXPECT_TRUE(shield::detect(0) == nullptr);
    search();
    const shield::Search s = shield::last_search();
    EXPECT_TRUE(s.setup.white);
    EXPECT_EQ(s.setup.unset, 1);
    EXPECT_TRUE(config::get_channel(0).protocol == led::Protocol::RibBit);  // white or not
    EXPECT_EQ(config::get_channel(0).pixel_count, 180);

    EXPECT_TRUE(whites(0, 1, config::kWhiteAdd) == nullptr);  // that one has none
    EXPECT_FALSE(asking());
    EXPECT_TRUE(whites(0, 0, config::kWhiteSubstitute) == nullptr);  // it does already
    EXPECT_FALSE(asking());
    EXPECT_TRUE(whites(0, 0, config::kWhiteAdd) == nullptr);
    EXPECT_TRUE(asking());
    EXPECT_STREQ(whites(0, 0, config::kWhiteAdd), "a line is being asked already");
    // Back to what the bar still does: it will not, once written.
    EXPECT_STREQ(whites(0, 0, config::kWhiteSubstitute), "a line is being asked already");
    EXPECT_STREQ(shield::detect(0), "a line is being asked already");
    char text[96];
    shield::describe(shield::last_search(), text, sizeof(text));
    EXPECT_STREQ(text, "writing a setting");
    search();
    shield::describe(shield::last_search(), text, sizeof(text));
    EXPECT_STREQ(text, "setting written");
    EXPECT_EQ(line.cards[1].white, config::kWhiteAdd);
    EXPECT_EQ(line.cards[3].white, 0);  // nobody has set its length: not a fixture yet
    EXPECT_EQ(ribbit::white_mode(config::get_line(0).cards[1]), config::kWhiteAdd);
    EXPECT_EQ(config::get_channel(0).fixtures[0].white, config::kWhiteAdd);
    EXPECT_EQ(config::get_channel(0).pixel_count, 180);  // nothing else moved

    EXPECT_TRUE(whites(0, -1, config::kWhiteOff) == nullptr);  // all that have one
    search();
    EXPECT_EQ(line.cards[1].white, config::kWhiteOff);
    EXPECT_EQ(line.cards[2].white, 0);

    shim::uart_attach(nullptr);  // unplugged
    EXPECT_TRUE(whites(0, 0, config::kWhiteAdd) == nullptr);
    search();
    EXPECT_TRUE(shield::last_search().step == shield::Step::Failed);
    EXPECT_EQ(config::get_channel(0).fixtures[0].white, config::kWhiteOff);
    EXPECT_STREQ(shield::last_search().why, "a card did not take it: run Autodetect again");
    EXPECT_EQ(ribbit::white_mode(config::get_line(0).cards[1]), config::kWhiteOff);
}

// A bench without the boards: the same jobs on cards that do not exist, and not a
// pin of the V2.
TEST(a_simulated_v2_answers_by_itself) {
    protocols(led::Protocol::RibBit, led::Protocol::RibBit);
    config::set_shield(config::Shield::Simulated);
    EXPECT_TRUE(config::shield_v2() && !config::shield_v2_wired() && config::shield_simulated());
    const int writes = g_modes.writes;
    EXPECT_TRUE(shield::detect(0) == nullptr);
    search();
    shield::Search s = shield::last_search();
    EXPECT_TRUE(s.step == shield::Step::Done);
    EXPECT_EQ(s.setup.bars, 8);
    EXPECT_EQ(config::get_channel(0).pixel_count, 960);
    EXPECT_EQ(shim::uart_baud(), 0);
    auto c                 = config::get_channel(0);
    const uint8_t is       = c.fixtures[2].white;
    c.fixtures[3].white    = config::kWhiteAdd;
    c.fixtures[3].reversed = true;
    config::set_channel(0, c);
    EXPECT_TRUE(shield::write_bars(0, c) == nullptr);
    search();
    EXPECT_EQ(ribbit::white_mode(config::get_line(0).cards[4]), config::kWhiteAdd);
    EXPECT_EQ(config::get_channel(0).fixtures[3].white, config::kWhiteAdd);
    EXPECT_EQ(config::get_channel(0).fixtures[2].white, is);
    EXPECT_TRUE(config::get_channel(0).fixtures[3].reversed);
    EXPECT_TRUE(shield::detect(0) == nullptr);  // asked again, the bar still has it
    search();
    EXPECT_EQ(ribbit::white_mode(config::get_line(0).cards[4]), config::kWhiteAdd);
    EXPECT_TRUE(g_modes.writes >= writes);

    // The box restarts: its first images put the supplies back on, no search needed.
    shield::sim_power(0) = 0;
    EXPECT_TRUE(whites(0, -1, config::kWhiteOff) == nullptr);
    search();
    EXPECT_TRUE(shield::last_search().step == shield::Step::Done);
    EXPECT_EQ(ribbit::white_mode(config::get_line(0).cards[8]), config::kWhiteOff);

    // What each output finds: another line, one that is too long, one that is
    // damaged, and nobody.
    const struct {
        size_t out;
        uint8_t supplies, bars, fixtures, unset;
        ribbit::Found found;
    } want[] = {
        { 1, 1, 8, 7, 1, ribbit::Found::Cards },  { 2, 1, 4, 4, 0, ribbit::Found::Cards },
        { 3, 2, 6, 6, 0, ribbit::Found::Cards },  { 4, 1, 4, 4, 0, ribbit::Found::Cards },
        { 5, 1, 10, 8, 0, ribbit::Found::Cards }, { 6, 1, 2, 2, 0, ribbit::Found::Unread },
        { 7, 0, 0, 0, 0, ribbit::Found::Nobody },
    };
    for (const auto& w : want) {
        auto c     = config::get_channel(w.out);
        c.protocol = led::Protocol::RibBit;
        config::set_channel(w.out, c);
        EXPECT_TRUE(shield::detect(w.out) == nullptr);
        search();
        s = shield::last_search();
        EXPECT_TRUE(s.found == w.found);
        EXPECT_EQ(s.setup.supplies, w.supplies);
        EXPECT_EQ(s.setup.bars, w.bars);
        EXPECT_EQ(s.setup.fixtures, w.fixtures);
        EXPECT_EQ(s.setup.unset, w.unset);
    }
}

TEST(a_card_that_cannot_be_read_ends_the_search) {
    protocols(led::Protocol::RibBit);
    LineModel line;
    line.cards   = { supply(), bar(), bar() };
    line.garbled = 3;
    shim::uart_attach(&line);
    EXPECT_TRUE(shield::detect(0) == nullptr);
    search();
    const shield::Search s = shield::last_search();
    EXPECT_TRUE(s.found == ribbit::Found::Unread);
    EXPECT_EQ(s.cards, 2);
    char text[96];
    shield::describe(s, text, sizeof(text));
    EXPECT_STREQ(text, "1 supply, 1 bar, 120 LEDs, then a card that cannot be read");
    EXPECT_EQ(config::get_channel(0).pixel_count, 120);
}

TEST(an_output_changed_during_the_search_is_left_alone) {
    protocols(led::Protocol::RibBit);
    LineModel line;
    line.cards = { supply(), bar() };
    shim::uart_attach(&line);
    EXPECT_TRUE(shield::detect(0) == nullptr);
    run(2000, [] {
        frame();
        auto c = config::get_channel(0);
        if (c.protocol == led::Protocol::WS2815 || shield::last_search().cards == 0) return;
        c.protocol = led::Protocol::WS2815;
        config::set_channel(0, c);
    });
    EXPECT_TRUE(shield::last_search().step == shield::Step::Done);
    EXPECT_TRUE(config::get_channel(0).protocol == led::Protocol::WS2815);
    EXPECT_EQ(config::get_channel(0).pixel_count, 10);
}

TEST(a_search_that_cannot_start_gives_the_bus_back) {
    protocols(led::Protocol::RibBit);
    EXPECT_TRUE(shield::detect(0) == nullptr);
    run(400);  // the render task does not run
    EXPECT_TRUE(shield::last_search().step == shield::Step::Failed);
    EXPECT_STREQ(shield::last_search().why, "the outputs did not stop");
    for (const auto f : { shim::Fault::UartInstall, shim::Fault::UartConfig }) {
        EXPECT_TRUE(shield::detect(0) == nullptr);
        shim::fail_next(f);
        search();
        EXPECT_STREQ(shield::last_search().why, "no serial port");
        EXPECT_EQ(shim::uart_baud(), 0);
    }
    frame();
    EXPECT_FALSE(output::held());
}

TEST(the_search_in_words) {
    char t[96];
    shield::Search s{};
    shield::describe(s, t, sizeof(t));
    EXPECT_STREQ(t, "no search yet");
    s.step  = shield::Step::Running;
    s.cards = 1;
    shield::describe(s, t, sizeof(t));
    EXPECT_STREQ(t, "searching: 1 card");
    s.step  = shield::Step::Done;
    s.cards = 0;
    s.found = ribbit::Found::Nobody;
    shield::describe(s, t, sizeof(t));
    EXPECT_STREQ(t, "no card answers");
    s.found = ribbit::Found::Unread;
    shield::describe(s, t, sizeof(t));
    EXPECT_STREQ(t, "answers that cannot be read");
    s.step = shield::Step::Failed;
    shield::describe(s, t, sizeof(t));
    EXPECT_STREQ(t, "failed");
}

// More bars than an output can send: those that fit are lit, all are counted.
TEST(a_line_too_long_keeps_what_fits) {
    ribbit::Line line{};
    line.count = 11;
    for (auto& c : line.cards)
        c = { ribbit::kBar, 0x14, 120, 360, 0, {}, {} };
    line.cards[0] = { ribbit::kSupply, 0, 0, 6700, 0, {}, {} };
    auto c        = config::get_channel(0);
    c.gaps[0]     = { 5, 2 };
    const auto s  = shield::configure(line, c);
    EXPECT_EQ(s.bars, 10);
    EXPECT_EQ(s.fixtures, 8);
    EXPECT_EQ(s.leds, 1200);
    EXPECT_EQ(c.pixel_count, 960);
    EXPECT_EQ(c.gaps[0].len, 0);
    EXPECT_TRUE(s.white);
    // Found again: a bar keeps its settings.
    c.fixtures[2]            = config::make_fixture(240, 120, true, 3);
    c.fixtures[2].brightness = 77;
    shield::configure(line, c);
    EXPECT_TRUE(c.fixtures[2].reversed);
    EXPECT_EQ(c.fixtures[2].profile, 3);
    EXPECT_EQ(c.fixtures[2].brightness, 77);
    EXPECT_FALSE(c.fixtures[3].reversed);
}

int main(int argc, char** argv) {
    return harness::run_all(argc, argv, setup);
}
