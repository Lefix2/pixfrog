// artnet.cpp + sacn.cpp — the real receive loops, fed through the in-process
// datagram fabric, all the way to the decoded pixel buffer (real dmx_manager
// and config_store underneath). FSEQ is a controllable fake.

#include <cstring>
#include <string>
#include <vector>

#include "artnet.h"
#include "artnet_parser.h"
#include "config_store.h"
#include "dmx_manager.h"
#include "fakes/fseq_fake.h"
#include "fakes/net_fake.h"
#include "harness.h"
#include "sacn.h"
#include "sacn_parser.h"
#include "shim_control.h"

using namespace pixfrog;
using Bytes = std::vector<uint8_t>;

namespace {

constexpr uint16_t kArt = artnet::kArtnetPort;
std::vector<uint32_t> g_sacn_groups;  // multicast groups joined, sampled before stop
constexpr uint16_t kSacn = sacn::parser::kSacnPort;

Bytes art_header(uint16_t op, size_t size) {
    Bytes p(size, 0);
    std::memcpy(p.data(), "Art-Net\0", 8);
    p[8]  = static_cast<uint8_t>(op & 0xFF);
    p[9]  = static_cast<uint8_t>(op >> 8);
    p[11] = 14;
    return p;
}

Bytes art_dmx(uint16_t universe, const Bytes& data) {
    Bytes p = art_header(artnet::parser::kOpDmx, 18 + data.size());
    p[14]   = static_cast<uint8_t>(universe & 0xFF);
    p[15]   = static_cast<uint8_t>(universe >> 8);
    p[16]   = static_cast<uint8_t>(data.size() >> 8);
    p[17]   = static_cast<uint8_t>(data.size() & 0xFF);
    std::memcpy(p.data() + 18, data.data(), data.size());
    return p;
}

uint8_t g_sacn_seq[256];  // next E1.31 sequence number per test source (cid0)

Bytes sacn_data(uint16_t universe, uint8_t priority, const Bytes& slots, uint8_t options = 0,
                uint8_t cid0 = 0, uint8_t start_code = 0) {
    Bytes p(126 + slots.size(), 0);
    p[1] = 0x10;
    std::memcpy(p.data() + 4, sacn::parser::kAcnId, sizeof(sacn::parser::kAcnId));
    p[21] = 0x04;
    for (int i = 0; i < 16; ++i)
        p[22 + i] = static_cast<uint8_t>(i + cid0);
    p[43]                = 0x02;
    p[108]               = priority;
    p[111]               = ++g_sacn_seq[cid0];  // numbered per source, as a sender does
    p[112]               = options;
    p[113]               = static_cast<uint8_t>(universe >> 8);
    p[114]               = static_cast<uint8_t>(universe & 0xFF);
    p[117]               = 0x02;
    p[118]               = 0xA1;
    p[122]               = 0x01;
    const uint16_t props = static_cast<uint16_t>(1 + slots.size());
    p[123]               = static_cast<uint8_t>(props >> 8);
    p[124]               = static_cast<uint8_t>(props & 0xFF);
    p[125]               = start_code;
    std::memcpy(p.data() + 126, slots.data(), slots.size());
    return p;
}

// Run the receiver task until its queue drains (the idle hook stops it).
void pump_artnet() {
    artnet::start();
    shim::run_task("artnet_rx");
}
void pump_sacn() {
    sacn::start();
    shim::run_task("sacn_rx");
}

const uint8_t* pixels0() {
    dmx::swap_universes();
    dmx::decode_pixels_for_channel(0);
    return dmx::pixel_back_buffer(0);
}

void setup() {
    static bool once = false;
    if (!once) {
        shim::nvs_wipe();
        config::init();
        dmx::init();
        once = true;
    }
    shim::net_reset();
    shim::tasks_forget();
    shim::net_on_idle(kArt, [] { artnet::stop(); });
    shim::net_on_idle(kSacn, [] {
        g_sacn_groups = shim::net_groups(kSacn);
        sacn::stop();
    });
    artnet::set_local_ip(0xC0A80232);  // 192.168.2.50
    fseq::fake::set(fseq::Status::Idle, 0);
    dmx::sync_reset();
    dmx::scene_stop();
    dmx::merge_cancel_all();
    for (size_t ch = 0; ch < config::kNumChannels; ++ch) {
        auto c     = config::get_channel(ch);
        c.protocol = ch == 0 ? led::Protocol::WS2815 : led::Protocol::Off;
        config::set_one_fixture(c, 4);
        c.universe_start = static_cast<uint16_t>(1 + ch * 8);
        c.dmx_start      = 1;
        config::set_channel(ch, c);
        dmx::mark_channel_dirty(ch);
    }
    auto g                      = config::get_global();
    g.artnet_poll_reply_unicast = false;
    g.merge_mode                = config::kMergeHtp;
    config::set_global(g);
    dmx::handle_pending_remaps();
    shim::advance_ms(1000);
}

}  // namespace

TEST(artdmx_reaches_pixels_and_counts) {
    const auto before = dmx::get_stats();
    shim::net_push(kArt, art_dmx(1, { 11, 22, 33 }));
    shim::net_push(kArt, art_dmx(300, { 1, 2, 3 }));  // not ours: silently dropped
    shim::net_push(kArt, { 'x', 'y' });               // not Art-Net: counted bad
    pump_artnet();
    EXPECT_EQ(pixels0()[1], 22);
    const auto after = dmx::get_stats();
    EXPECT_EQ(after.artnet_packets_rx, before.artnet_packets_rx + 1);
    EXPECT_EQ(after.artnet_bad_packets, before.artnet_bad_packets + 1);
    EXPECT_TRUE(dmx::is_channel_active(0));
}

TEST(two_senders_merge_htp_third_dropped) {
    shim::net_push(kArt, art_dmx(1, { 100, 0, 0 }), 0x0A000001);
    shim::net_push(kArt, art_dmx(1, { 0, 90, 0 }), 0x0A000002);
    shim::net_push(kArt, art_dmx(1, { 255, 255, 255 }), 0x0A000003);
    pump_artnet();
    const uint8_t* px = pixels0();
    EXPECT_EQ(px[0], 100);
    EXPECT_EQ(px[1], 90);
    EXPECT_EQ(px[2], 0);
}

TEST(artpoll_answers_one_bind_per_universe) {
    shim::net_push(kArt, art_header(artnet::parser::kOpPoll, 14));
    pump_artnet();
    auto& sent = shim::net_sent();
    EXPECT_EQ(sent.size(), 1);  // output 1: universe 1
    if (sent.size() == 1) {
        EXPECT_EQ(sent[0].ip, 0xFFFFFFFFu);  // broadcast by default
        EXPECT_EQ(sent[0].bytes.size(), artnet::parser::kPollReplySize);
        EXPECT_EQ(sent[0].bytes[9], 0x21);  // OpPollReply
    }
}

TEST(artpoll_says_where_a_scene_hides_the_network) {
    const auto report = [] {
        shim::net_sent().clear();
        shim::net_push(kArt, art_header(artnet::parser::kOpPoll, 14));
        pump_artnet();
        const auto& sent = shim::net_sent();
        return sent.empty() ? std::string()
                            : std::string(reinterpret_cast<const char*>(&sent[0].bytes[108]));
    };
    EXPECT_STREQ(report().c_str(), "#0001 [1] pixfrog OK");
    static config::GroupsConfig g{};
    g.count           = 1;
    g.groups[0].count = 3;
    for (uint8_t k = 0; k < 3; ++k)
        g.groups[0].members[k] = { static_cast<uint8_t>(k == 2 ? 7 : k * 2), 0 };
    config::set_groups(g);
    config::set_scene(0, config::make_scene("Three", 0, config::row_of_group(0)));
    dmx::scene_start(0);
    EXPECT_STREQ(report().c_str(), "#0001 [1] pixfrog OK, scene on output 1 3 8");
    dmx::scene_stop();
    EXPECT_STREQ(report().c_str(), "#0001 [1] pixfrog OK");
}

TEST(artpoll_unicast_and_silent_without_ip) {
    auto g                      = config::get_global();
    g.artnet_poll_reply_unicast = true;
    config::set_global(g);
    shim::net_push(kArt, art_header(artnet::parser::kOpPoll, 14), 0x0A0000FE);
    pump_artnet();
    EXPECT_EQ(shim::net_sent().size(), 1);
    if (!shim::net_sent().empty()) EXPECT_EQ(shim::net_sent()[0].ip, 0x0A0000FEu);
    shim::net_sent().clear();
    artnet::set_local_ip(0);  // no address yet: nothing to advertise
    shim::net_push(kArt, art_header(artnet::parser::kOpPoll, 14));
    pump_artnet();
    EXPECT_EQ(shim::net_sent().size(), 0);
}

TEST(artaddress_programs_names_universe_and_merge) {
    Bytes p = art_header(artnet::parser::kOpAddress, artnet::parser::kAddressSize);
    std::memcpy(p.data() + 14, "desk-name", 9);
    p[13]  = 1;     // bind 1 → universe 1, output 1's
    p[100] = 0x85;  // its SwOut: universe low nibble 5
    p[106] = 0x11;  // AcMergeLtp0
    shim::net_push(kArt, p);
    pump_artnet();
    EXPECT_STREQ(config::get_global().short_name, "desk-name");
    EXPECT_EQ(config::get_channel(0).universe_start & 0x0F, 5);
    EXPECT_EQ(config::get_global().merge_mode, config::kMergeLtp);
    EXPECT_EQ(shim::net_sent().size(), 1);  // answered with ArtPollReply
    auto g       = config::get_global();
    g.merge_mode = config::kMergeHtp;
    std::strcpy(g.short_name, "pixfrog");
    config::set_global(g);
}

TEST(artipprog_programs_static_ip_and_replies) {
    ::fake::reset_net();
    Bytes p = art_header(artnet::parser::kOpIpProg, 34);
    p[14]   = 0x80 | 0x04 | 0x02;  // enable, program IP + mask
    p[16] = 10, p[17] = 1, p[18] = 2, p[19] = 3;
    p[20] = 255, p[21] = 0, p[22] = 0, p[23] = 0;
    shim::net_push(kArt, p, 0x0A0000FE);
    pump_artnet();
    EXPECT_FALSE(config::get_global().use_dhcp);
    EXPECT_EQ(config::get_global().static_ip, 0x0A010203u);
    EXPECT_EQ(config::get_global().static_mask, 0xFF000000u);
    // The desk expects the node on its new address at once.
    EXPECT_EQ(::fake::net().applies, 1);
    EXPECT_EQ(::fake::net().last_ip, 0x0A010203u);
    EXPECT_EQ(shim::net_sent().size(), 1);
    if (!shim::net_sent().empty()) EXPECT_EQ(shim::net_sent()[0].bytes[9], 0xF9);
}

TEST(arttrigger_plays_and_stops_scenes) {
    auto trig = [](uint8_t sub) {
        Bytes p = art_header(artnet::parser::kOpTrigger, 18 + 512);
        p[14] = 0xFF, p[15] = 0xFF;  // global OEM
        p[16] = 3;                   // KeyShow
        p[17] = sub;
        return p;
    };
    shim::net_push(kArt, trig(2));
    pump_artnet();
    EXPECT_EQ(dmx::active_scene(), 1);
    shim::net_push(kArt, trig(200));  // past the list: ignored
    pump_artnet();
    EXPECT_EQ(dmx::active_scene(), 1);
    shim::net_push(kArt, trig(0));
    pump_artnet();
    EXPECT_EQ(dmx::active_scene(), -1);
}

TEST(arttimecode_resyncs_a_drifting_fseq_only) {
    auto tc = [](uint8_t s) {
        Bytes p = art_header(artnet::parser::kOpTimeCode, artnet::parser::kTimeCodeSize);
        p[15]   = s;  // seconds
        p[18]   = 3;  // SMPTE 30 fps
        return p;
    };
    fseq::fake::set(fseq::Status::Playing, 10'050);
    shim::net_push(kArt, tc(10));  // 50 ms off: tolerated
    pump_artnet();
    EXPECT_EQ(fseq::fake::seeks().size(), 0);
    shim::net_push(kArt, tc(20));  // 10 s off: seek
    pump_artnet();
    EXPECT_EQ(fseq::fake::seeks().size(), 1);
    if (!fseq::fake::seeks().empty()) EXPECT_EQ(fseq::fake::seeks()[0], 20'000);
    fseq::fake::set(fseq::Status::Idle, 0);
    shim::net_push(kArt, tc(40));  // not playing: never auto-starts
    pump_artnet();
    EXPECT_EQ(fseq::fake::seeks().size(), 0);
}

TEST(artsync_wakes_the_render_loop) {
    dmx::wait_for_sync_or_period(0);  // drain any pending give
    shim::net_push(kArt, art_header(artnet::parser::kOpSync, 14));
    pump_artnet();
    EXPECT_TRUE(dmx::wait_for_sync_or_period(5));
}

TEST(sacn_data_reaches_pixels_and_joins_groups) {
    shim::net_push(kSacn, sacn_data(1, 100, { 7, 8, 9 }));
    pump_sacn();
    EXPECT_EQ(pixels0()[2], 9);
    // Only channel 0 is on: 4 px = one universe → one group, 239.255.0.1.
    EXPECT_EQ(g_sacn_groups.size(), 1);
    if (!g_sacn_groups.empty()) EXPECT_EQ(g_sacn_groups[0], 0xEFFF0001u);
}

TEST(sacn_preview_nonzero_startcode_and_foreign_universes_ignored) {
    shim::net_push(kSacn, sacn_data(1, 100, { 1, 1, 1 }));
    shim::net_push(kSacn, sacn_data(1, 100, { 2, 2, 2 }, sacn::parser::kOptPreview));
    shim::net_push(kSacn, sacn_data(1, 100, { 3, 3, 3 }, 0, 0, 0xDD));
    shim::net_push(kSacn, sacn_data(40000, 100, { 4, 4, 4 }));
    pump_sacn();
    EXPECT_EQ(pixels0()[0], 1);
}

TEST(sacn_priority_gate_keeps_the_higher_source) {
    shim::net_push(kSacn, sacn_data(1, 150, { 50, 50, 50 }, 0, 0));
    shim::net_push(kSacn, sacn_data(1, 100, { 99, 99, 99 }, 0, 0x40));
    pump_sacn();
    EXPECT_EQ(pixels0()[0], 50);
    shim::advance_ms(3000);  // the high-priority source went silent
    shim::net_push(kSacn, sacn_data(1, 100, { 99, 99, 99 }, 0, 0x40));
    pump_sacn();
    EXPECT_EQ(pixels0()[0], 99);
}

// The old gate kept one priority per universe: lowering its own priority
// took a source off the air for 2.5 s.
TEST(sacn_a_source_lowering_its_own_priority_stays_on_air) {
    shim::net_push(kSacn, sacn_data(1, 150, { 10 }, 0, 0x11));
    shim::net_push(kSacn, sacn_data(1, 100, { 20 }, 0, 0x11));
    pump_sacn();
    EXPECT_EQ(pixels0()[0], 20);
}

// E1.31 §6.7.2: a packet 0..19 behind its source's last one is discarded.
TEST(sacn_duplicate_and_late_packets_are_dropped) {
    Bytes a    = sacn_data(1, 100, { 30 }, 0, 0x22);
    Bytes late = sacn_data(1, 100, { 31 }, 0, 0x22);
    late[111]  = static_cast<uint8_t>(a[111] - 3);  // sent before `a`, arrives after
    shim::net_push(kSacn, a);
    shim::net_push(kSacn, a);  // duplicate
    shim::net_push(kSacn, late);
    pump_sacn();
    EXPECT_EQ(pixels0()[0], 30);
    shim::net_push(kSacn, sacn_data(1, 100, { 32 }, 0, 0x22));  // in order: applied
    pump_sacn();
    EXPECT_EQ(pixels0()[0], 32);
}

TEST(sacn_stream_terminated_triggers_failsafe_now) {
    auto g               = config::get_global();
    g.failsafe_mode      = config::kFailsafeBlackout;
    g.failsafe_timeout_s = 30;
    config::set_global(g);
    shim::net_push(kSacn, sacn_data(1, 100, { 70, 70, 70 }));
    pump_sacn();
    EXPECT_EQ(pixels0()[0], 70);
    shim::net_push(kSacn, sacn_data(1, 100, { 70, 70, 70 }, sacn::parser::kOptTerminated));
    pump_sacn();
    EXPECT_TRUE(dmx::is_channel_failsafe(0));
    EXPECT_EQ(pixels0()[0], 0);
    g.failsafe_mode = config::kFailsafeHold;
    config::set_global(g);
}

int main(int argc, char** argv) {
    return harness::run_all(argc, argv, setup);
}

// ── Show control from the network ───────────────────────────────────────────

namespace {
void control_on(uint16_t universe) {
    auto c     = config::default_control();  // simple: master16, blackout, strobe, scene, fade
    c.enabled  = 1;
    c.universe = universe;
    config::set_control(c);
    dmx::mark_global_dirty();
    dmx::handle_pending_remaps();
}
void control_off() {
    config::set_control(config::default_control());
    dmx::mark_global_dirty();
    dmx::handle_pending_remaps();
    dmx::update_show_control();
    dmx::blackout_set(false);
}
}  // namespace

TEST(artdmx_on_the_control_universe_drives_the_show) {
    control_on(200);
    const auto before = dmx::get_stats().artnet_packets_rx;
    shim::net_push(kArt, art_dmx(200, { 0x40, 0x00, 255, 0, 0, 0 }));
    pump_artnet();
    dmx::swap_universes();
    dmx::update_show_control();
    EXPECT_TRUE(dmx::control_live());
    EXPECT_EQ(dmx::grand_effective(), 0x4000);
    EXPECT_TRUE(dmx::blackout_effective());
    EXPECT_EQ(dmx::get_stats().artnet_packets_rx, before + 1);  // counted like any universe
    control_off();
}

TEST(arttrigger_macro_key_drives_the_blackout) {
    auto macro = [](uint8_t sub) {
        Bytes p = art_header(artnet::parser::kOpTrigger, 18 + 512);
        p[14] = 0xFF, p[15] = 0xFF;
        p[16] = 1;  // KeyMacro
        p[17] = sub;
        return p;
    };
    shim::net_push(kArt, macro(2));
    pump_artnet();
    EXPECT_TRUE(dmx::blackout_local());
    shim::net_push(kArt, macro(1));  // toggle
    pump_artnet();
    EXPECT_FALSE(dmx::blackout_local());
    shim::net_push(kArt, macro(1));
    shim::net_push(kArt, macro(3));  // off
    pump_artnet();
    EXPECT_FALSE(dmx::blackout_local());
}

TEST(sacn_joins_the_control_universe_group) {
    auto g         = config::get_global();
    g.sacn_enabled = true;
    config::set_global(g);
    control_on(300);
    pump_sacn();
    bool joined = false;
    for (uint32_t grp : g_sacn_groups)
        if (grp == (0xEFFF0000u | 300u)) joined = true;
    EXPECT_TRUE(joined);
    shim::net_push(kSacn, sacn_data(300, 100, { 0xFF, 0xFF, 0, 0, 16, 0 }));
    pump_sacn();
    dmx::swap_universes();
    dmx::update_show_control();
    EXPECT_EQ(dmx::active_scene(), 1);  // band 2
    dmx::scene_stop();
    control_off();
}

// ── Malformed packets, remote programming corners, socket failures ──────────

// A patch over several subnets: each universe is announced with its own Net
// and Sub-Net, never a node-wide one the box does not listen to.
TEST(artpoll_announces_each_universe_with_its_own_net_and_subnet) {
    const auto c0 = config::get_channel(0), c1 = config::get_channel(1);
    auto a           = c0;
    a.universe_start = 0x0100;        // 1·0·0
    config::set_one_fixture(a, 200);  // 600 bytes: 1·0·0 and 1·0·1
    config::set_channel(0, a);
    auto b           = c1;
    b.protocol       = led::Protocol::WS2815;
    b.universe_start = 0x0234;  // 2·3·4
    config::set_channel(1, b);
    control_on(0x0010);  // 0·1·0
    shim::net_push(kArt, art_header(artnet::parser::kOpPoll, 14));
    pump_artnet();
    auto& sent = shim::net_sent();
    EXPECT_EQ(sent.size(), 4);
    const uint8_t want[4][4] = { { 1, 1, 0, 0 }, { 2, 1, 0, 1 }, { 3, 2, 3, 4 }, { 4, 0, 1, 0 } };
    for (size_t i = 0; i < sent.size() && i < 4; ++i) {
        const auto& r = sent[i].bytes;
        EXPECT_EQ(r[211], want[i][0]);  // BindIndex
        EXPECT_EQ(r[18], want[i][1]);   // NetSwitch
        EXPECT_EQ(r[19], want[i][2]);   // SubSwitch
        EXPECT_EQ(r[190], want[i][3]);  // SwOut[0]
        EXPECT_EQ(r[173], 1);           // one port
        EXPECT_EQ(r[174], 0x80);        // output, DMX512
    }

    // ArtAddress on bind 3 programs Net 5: output 2 moves to 5·3·4.
    Bytes p = art_header(artnet::parser::kOpAddress, artnet::parser::kAddressSize);
    p[12]   = 0x80 | 5;
    p[13]   = 3;
    shim::net_push(kArt, p);
    // On bind 4, a new Sub-Net and SwOut: the control universe moves to 0·7·9.
    Bytes q = art_header(artnet::parser::kOpAddress, artnet::parser::kAddressSize);
    q[13]   = 4;
    q[104]  = 0x80 | 7;
    q[100]  = 0x80 | 9;
    shim::net_push(kArt, q);
    // Bind 2 is inside output 1's range, not where it starts: left alone.
    Bytes r = art_header(artnet::parser::kOpAddress, artnet::parser::kAddressSize);
    r[13]   = 2;
    r[100]  = 0x80 | 6;
    shim::net_push(kArt, r);
    // A bind past the last: names only.
    Bytes z = art_header(artnet::parser::kOpAddress, artnet::parser::kAddressSize);
    z[13]   = 9;
    z[12]   = 0x80 | 9;
    shim::net_push(kArt, z);
    pump_artnet();
    EXPECT_EQ(config::get_channel(1).universe_start, 0x0534);
    EXPECT_EQ(config::get_control().universe, 0x0079);
    EXPECT_EQ(config::get_channel(0).universe_start, 0x0100);

    // Nothing patched: one reply, no port, so the desk still finds the box.
    control_off();
    auto off     = a;
    off.protocol = led::Protocol::Off;
    config::set_channel(0, off);
    auto off1     = b;
    off1.protocol = led::Protocol::Off;
    config::set_channel(1, off1);
    shim::net_sent().clear();
    shim::net_push(kArt, art_header(artnet::parser::kOpPoll, 14));
    pump_artnet();
    EXPECT_EQ(sent.size(), 1);
    if (!sent.empty()) EXPECT_EQ(sent[0].bytes[173], 0);

    config::set_channel(0, c0);
    config::set_channel(1, c1);
    dmx::mark_channel_dirty(0);
    dmx::mark_channel_dirty(1);
    dmx::handle_pending_remaps();
}

TEST(malformed_artnet_packets_are_counted_bad) {
    const auto before = dmx::get_stats().artnet_bad_packets;
    shim::net_push(kArt, art_header(artnet::parser::kOpDmx, 12));      // no DMX header
    shim::net_push(kArt, art_header(artnet::parser::kOpPoll, 12));     // short poll
    shim::net_push(kArt, art_header(artnet::parser::kOpAddress, 40));  // short ArtAddress
    shim::net_push(kArt, art_header(artnet::parser::kOpIpProg, 20));   // short ArtIpProg
    shim::net_push(kArt, art_header(artnet::parser::kOpNzs, 12));      // short ArtNzs
    shim::net_push(kArt, art_header(artnet::parser::kOpTrigger, 12));  // short ArtTrigger
    shim::net_push(kArt, art_header(artnet::parser::kOpTimeCode, 12));
    shim::net_push(kArt, art_header(artnet::parser::kOpCommand, 12));  // short ArtCommand
    pump_artnet();
    EXPECT_EQ(dmx::get_stats().artnet_bad_packets, before + 8);
}

TEST(artnzs_is_counted_control) {
    const auto before = dmx::get_stats().artnet_ctrl_rx;
    Bytes nzs         = art_dmx(1, { 1, 2, 3 });
    nzs[8]            = 0x00;
    nzs[9]            = 0x51;  // OpNzs
    nzs[13]           = 0xDD;  // start code
    shim::net_push(kArt, nzs);
    shim::net_push(kArt, art_header(0x1234, 20));  // unknown opcode: ignored
    pump_artnet();
    EXPECT_EQ(dmx::get_stats().artnet_ctrl_rx, before + 1);
}

// ── ArtCommand ──────────────────────────────────────────────────────────────

struct Told {
    std::string text;
    uint32_t from;
};
std::vector<Told> g_told;

Bytes art_command(uint16_t esta, const std::string& text) {
    Bytes p(artnet::parser::kCommandHeader + artnet::parser::kCommandTextMax);
    p.resize(artnet::parser::build_command(p.data(), esta, text.data(), text.size()));
    return p;
}
// What the box is told to do by the ArtCommands `p`, in one go.
std::vector<Told> told_by(const std::vector<Bytes>& packets, bool follows = true) {
    auto g        = config::get_global();
    g.follow_live = follows;
    config::set_global(g);
    artnet::set_show_handler(
        [](const char* s, size_t n, uint32_t from) { g_told.push_back({ { s, n }, from }); });
    g_told.clear();
    for (const auto& p : packets)
        shim::net_push(kArt, p, 0x0A000005);
    pump_artnet();
    artnet::set_show_handler(nullptr);
    return g_told;
}

TEST(a_box_that_follows_does_what_an_artcommand_shows) {
    using artnet::parser::kEstaPixfrog;
    const auto before = dmx::get_stats().artnet_ctrl_rx;
    auto told         = told_by({ art_command(kEstaPixfrog, "Show={\"scene\":1}&") });
    EXPECT_EQ(told.size(), 1);
    EXPECT_STREQ(told[0].text.c_str(), "{\"scene\":1}");
    EXPECT_EQ(told[0].from, 0x0A000005u);
    // Several commands in a packet, in any case, the last without its "&";
    // the ones it does not know, or without anything to do, are left alone.
    told = told_by({ art_command(kEstaPixfrog, "Laser=on&SHOW=a=b&&show&Shows=no&show=c") });
    EXPECT_EQ(told.size(), 3);
    EXPECT_STREQ(told[0].text.c_str(), "a=b");
    EXPECT_STREQ(told[1].text.c_str(), "");
    EXPECT_STREQ(told[2].text.c_str(), "c");
    // Another manufacturer's, and a box that follows nobody.
    EXPECT_EQ(told_by({ art_command(0xFFFF, "Show={}&"), art_command(0x4141, "Show={}&") }).size(),
              0);
    EXPECT_EQ(told_by({ art_command(kEstaPixfrog, "Show={}&") }, false).size(), 0);
    EXPECT_EQ(dmx::get_stats().artnet_ctrl_rx, before + 5);
}

TEST(an_artcommand_ends_where_it_says) {
    using artnet::parser::kEstaPixfrog;
    const auto bad = dmx::get_stats().artnet_bad_packets;
    Bytes cut      = art_command(kEstaPixfrog, "Show=abcdef&");
    cut[15]        = 8;  // of the text's 13 bytes
    cut.push_back('!');  // some pad to an even size
    auto told = told_by({ cut });
    EXPECT_EQ(told.size(), 1);
    EXPECT_STREQ(told[0].text.c_str(), "abc");
    Bytes longer = art_command(kEstaPixfrog, "Show=abc&");
    longer[15]   = 40;  // more than there is
    EXPECT_EQ(told_by({ longer }).size(), 0);
    Bytes most = art_command(kEstaPixfrog, "Show=" + std::string(505, 'x') + "&");
    EXPECT_EQ(most.size(), 16 + 512);
    told = told_by({ most });
    EXPECT_EQ(told.size(), 1);
    EXPECT_EQ(told[0].text.size(), 505);
    most.resize(16 + 600, 'x');
    most[14] = 600 >> 8;
    most[15] = 600 & 0xFF;
    EXPECT_EQ(told_by({ most }).size(), 0);  // Art-Net allows 512
    EXPECT_EQ(dmx::get_stats().artnet_bad_packets, bad + 2);
}

TEST(an_artcommand_goes_to_one_box) {
    EXPECT_FALSE(artnet::send_command(0x0A000005, "Show={}&", 8));  // not listening yet
    shim::net_on_idle(kArt, [] {
        EXPECT_TRUE(artnet::send_command(0x0A000005, "Show={}&", 8));
        const std::string most(artnet::kCommandTextMax - 1, 'x');
        EXPECT_TRUE(artnet::send_command(0x0A000006, most.data(), most.size()));
        EXPECT_FALSE(artnet::send_command(0x0A000006, (most + "x").data(), most.size() + 1));
        shim::fail_next(shim::Fault::SendTo);
        EXPECT_FALSE(artnet::send_command(0x0A000005, "Show={}&", 8));
        artnet::stop();
    });
    pump_artnet();
    const auto& sent = shim::net_sent();
    EXPECT_EQ(sent.size(), 2);
    EXPECT_EQ(sent[0].ip, 0x0A000005u);
    EXPECT_EQ(sent[0].port, kArt);
    EXPECT_TRUE(sent[0].bytes == art_command(artnet::parser::kEstaPixfrog, "Show={}&"));
    EXPECT_EQ(sent[0].bytes.back(), 0);
    EXPECT_EQ(sent[1].bytes.size(), 16 + 512);
    shim::faults_clear();
}

TEST(artaddress_switches_long_name_and_commands) {
    Bytes p = art_header(artnet::parser::kOpAddress, artnet::parser::kAddressSize);
    p[12]   = 0x80 | 3;  // bind 0 = bind 1, universe 1: Net 3
    p[104]  = 0x80 | 7;  // Sub-Net 7
    std::memcpy(p.data() + 32, "A long desk name", 16);
    p[106] = artnet::parser::kAcCancelMerge;
    shim::net_push(kArt, p);
    Bytes q = art_header(artnet::parser::kOpAddress, artnet::parser::kAddressSize);
    q[106]  = 0x90;  // a command we do not implement: logged, nothing changes
    shim::net_push(kArt, q);
    pump_artnet();
    EXPECT_EQ(config::get_channel(0).universe_start, 0x0371);
    EXPECT_STREQ(config::get_global().long_name, "A long desk name");
}

TEST(artipprog_reset_to_defaults_and_dhcp) {
    ::fake::reset_net();
    Bytes p = art_header(artnet::parser::kOpIpProg, 34);
    p[14]   = 0x80 | 0x10;  // enable + reset to defaults
    shim::net_push(kArt, p);
    pump_artnet();
    EXPECT_TRUE(config::get_global().use_dhcp);
    EXPECT_EQ(config::get_global().static_ip, 0u);
    p[14] = 0x80 | 0x40 | 0x08;                   // DHCP on, program the gateway
    p[26] = 10, p[27] = 0, p[28] = 0, p[29] = 1;  // ProgDg (24-25 = the deprecated port)
    shim::net_push(kArt, p);
    p[14] = 0x00;  // programming disabled: reply only
    shim::net_push(kArt, p);
    pump_artnet();
    EXPECT_EQ(config::get_global().static_gateway, 0x0A000001u);
    EXPECT_EQ(shim::net_sent().size(), 3);  // one ArtIpProgReply each
    EXPECT_EQ(::fake::net().applies, 2);    // the two that programmed, not the reply-only one
}

TEST(artpollreply_send_failure_is_survived) {
    shim::fail_next(shim::Fault::SendTo, 5);
    shim::net_push(kArt, art_header(artnet::parser::kOpPoll, 14));
    pump_artnet();
    EXPECT_EQ(shim::net_sent().size(), 0);
    shim::faults_clear();
}

TEST(artnet_socket_and_bind_failures_end_the_task) {
    shim::fail_next(shim::Fault::Socket);
    artnet::start();
    shim::run_task("artnet_rx");  // returns at once: no socket
    artnet::stop();
    shim::fail_next(shim::Fault::Bind);
    artnet::start();
    shim::run_task("artnet_rx");
    artnet::stop();
    shim::faults_clear();
    shim::net_push(kArt, art_dmx(1, { 5, 6, 7 }));  // a later start still works
    pump_artnet();
    EXPECT_EQ(pixels0()[0], 5);
}

// An output driven both ways listens on two address ranges: its pixels' and
// its fixtures' groups are both joined. Without pixel mapping it is known on
// the network by its fixtures' universe — what ArtPollReply shows and
// ArtAddress programs.
TEST(an_output_on_two_ranges_joins_both_and_keeps_one_port_address) {
    auto g         = config::get_global();
    g.sacn_enabled = true;
    config::set_global(g);
    const auto before = config::get_channel(0);
    auto apply        = [](const config::ChannelConfig& c) {
        config::set_channel(0, c);
        dmx::mark_channel_dirty(0);
        dmx::handle_pending_remaps();
    };
    auto joined = [](uint32_t universe) {
        for (uint32_t grp : g_sacn_groups)
            if (grp == (0xEFFF0000u | universe)) return true;
        return false;
    };
    auto c = before;
    config::set_dmx_modes(c, true, true);
    config::set_fix_address(c, 40, 1);
    apply(c);
    pump_sacn();
    EXPECT_EQ(g_sacn_groups.size(), 2);
    EXPECT_TRUE(joined(1) && joined(40));
    // The fixtures' universe reaches the output: sACN on 40 dims its pixels.
    shim::net_push(kSacn, sacn_data(1, 100, { 80, 90, 100 }));
    pump_sacn();
    EXPECT_EQ(pixels0()[2], 100);  // RGB profile, no dimmer: the pixels as sent

    config::set_dmx_modes(c, false, true);  // the fixtures alone
    apply(c);
    shim::advance_ms(6000);  // past the membership refresh period
    pump_sacn();
    EXPECT_EQ(g_sacn_groups.size(), 1);
    EXPECT_TRUE(joined(40) && !joined(1));

    Bytes p = art_header(artnet::parser::kOpAddress, artnet::parser::kAddressSize);
    p[13]   = 1;
    p[100]  = 0x85;  // its SwOut: low nibble 5 — 40 (0x28) becomes 37 (0x25)
    shim::net_push(kArt, p);
    pump_artnet();
    EXPECT_EQ(config::fix_universe(config::get_channel(0)), 37);
    EXPECT_EQ(config::get_channel(0).universe_start, before.universe_start);
    auto& sent = shim::net_sent();
    EXPECT_EQ(sent.size(), 1);
    if (!sent.empty()) EXPECT_EQ(sent[0].bytes[190], 5);  // SwOut of its one port
    apply(before);
}

TEST(sacn_leaves_stale_groups_and_survives_join_failure) {
    auto g         = config::get_global();
    g.sacn_enabled = true;
    config::set_global(g);
    pump_sacn();
    EXPECT_EQ(g_sacn_groups.size(), 1);  // universe 1
    auto c           = config::get_channel(0);
    c.universe_start = 5;  // moves: 1 must be left, 5 joined
    config::set_channel(0, c);
    dmx::mark_channel_dirty(0);
    dmx::handle_pending_remaps();
    shim::fail_next(shim::Fault::Join);  // the first join fails, is retried later
    shim::advance_ms(6000);              // past the membership refresh period
    shim::net_push(kSacn, sacn_data(5, 100, { 1, 1, 1 }));
    pump_sacn();
    c.universe_start = 1;
    config::set_channel(0, c);
    dmx::mark_channel_dirty(0);
    dmx::handle_pending_remaps();
    shim::faults_clear();
}

// More universes than the MAC's multicast filter holds: the board is asked
// to pass all multicast while they are joined, and to stop when they are left.
std::vector<bool> g_overflow_calls;
TEST(sacn_many_universes_open_the_mac_to_all_multicast) {
    auto g         = config::get_global();
    g.sacn_enabled = true;
    config::set_global(g);
    const auto saved = config::get_channel(0);
    auto c           = saved;
    c.protocol       = led::Protocol::SK6812;  // RGBW
    config::set_one_fixture(c, 1024);          // 4096 B: 8 universes
    config::set_channel(0, c);
    g_overflow_calls.clear();
    sacn::set_multicast_overflow_hook([](bool on) { g_overflow_calls.push_back(on); });
    pump_sacn();  // joins 8 (> kHwMulticastSlots), then the run ends and leaves them
    EXPECT_EQ(g_sacn_groups.size(), 8u);
    EXPECT_EQ(g_overflow_calls.size(), 2u);
    if (g_overflow_calls.size() == 2) {
        EXPECT_TRUE(g_overflow_calls[0]);
        EXPECT_FALSE(g_overflow_calls[1]);
    }
    config::set_channel(0, saved);
    g_overflow_calls.clear();
    pump_sacn();  // one universe: under the filter, nothing to change
    EXPECT_TRUE(g_overflow_calls.empty());
    sacn::set_multicast_overflow_hook(nullptr);
}

TEST(sacn_sync_and_malformed_packets) {
    const auto bad = dmx::get_stats().artnet_bad_packets;
    Bytes sync(49, 0);
    sync[1] = 0x10;
    std::memcpy(sync.data() + 4, sacn::parser::kAcnId, sizeof(sacn::parser::kAcnId));
    sync[21] = 0x08;  // root vector: extended
    sync[43] = 0x01;  // framing vector: sync
    shim::net_push(kSacn, sync);
    Bytes junk = sacn_data(1, 100, { 1 });
    junk[21]   = 0x04;
    junk[43]   = 0x7F;  // data root, bad framing vector
    shim::net_push(kSacn, junk);
    Bytes other = sacn_data(1, 100, { 1 });
    other[21]   = 0x09;  // unknown root vector
    shim::net_push(kSacn, other);
    pump_sacn();
    EXPECT_TRUE(dmx::get_stats().artnet_bad_packets >= bad + 2);
}

TEST(sacn_socket_and_bind_failures_end_the_task) {
    shim::fail_next(shim::Fault::Socket);
    sacn::start();
    shim::run_task("sacn_rx");
    sacn::stop();
    shim::fail_next(shim::Fault::Bind);
    sacn::start();
    shim::run_task("sacn_rx");
    sacn::stop();
    shim::faults_clear();
    EXPECT_FALSE(sacn::is_running());
}

// ── Sync mode: ArtSync / E1.31 synchronization ──────────────────────────────

namespace {
// Channel 0 spans universes 1 and 2 (200 px: 170 in U1, 30 in U2).
void two_universe_channel() {
    auto c = config::get_channel(0);
    config::set_one_fixture(c, 200);
    config::set_channel(0, c);
    dmx::mark_channel_dirty(0);
    dmx::handle_pending_remaps();
}
uint8_t u1_px() {
    return pixels0()[0];
}
uint8_t u2_px() {
    // Universe 2's first slot: the channel runs on through all 512 slots of
    // universe 1. Decoded by the u1_px() call before it.
    return dmx::pixel_back_buffer(0)[512];
}
Bytes sacn_synced(uint16_t universe, const Bytes& slots, uint16_t sync_addr, uint8_t options = 0) {
    Bytes p = sacn_data(universe, 100, slots, options);
    p[109]  = static_cast<uint8_t>(sync_addr >> 8);
    p[110]  = static_cast<uint8_t>(sync_addr & 0xFF);
    return p;
}
Bytes sacn_sync(uint16_t sync_addr) {
    Bytes p(49, 0);
    p[1] = 0x10;
    std::memcpy(p.data() + 4, sacn::parser::kAcnId, sizeof(sacn::parser::kAcnId));
    p[21] = 0x08;  // root vector: extended
    p[43] = 0x01;  // framing vector: sync
    p[45] = static_cast<uint8_t>(sync_addr >> 8);
    p[46] = static_cast<uint8_t>(sync_addr & 0xFF);
    return p;
}
}  // namespace

// Before: the first universe that arrived was published alone, so a channel
// spanning two universes showed two source frames at once.
TEST(artsync_publishes_every_universe_of_a_frame_together) {
    two_universe_channel();
    shim::net_push(kArt, art_dmx(1, { 10 }));
    shim::net_push(kArt, art_dmx(2, { 20 }));
    shim::net_push(kArt, art_header(artnet::parser::kOpSync, 14));
    pump_artnet();
    EXPECT_EQ(u1_px(), 10);
    EXPECT_EQ(u2_px(), 20);
    EXPECT_TRUE(dmx::sync_mode());
    shim::net_push(kArt, art_dmx(1, { 11 }));  // half of the next frame…
    pump_artnet();
    EXPECT_EQ(u1_px(), 10);  // …waits for its sync
    shim::net_push(kArt, art_dmx(2, { 21 }));
    shim::net_push(kArt, art_header(artnet::parser::kOpSync, 14));
    pump_artnet();
    EXPECT_EQ(u1_px(), 11);
    EXPECT_EQ(u2_px(), 21);
    // A sync with nothing new is used up: the next data waits for its own.
    shim::net_push(kArt, art_header(artnet::parser::kOpSync, 14));
    pump_artnet();
    EXPECT_EQ(u1_px(), 11);
    shim::net_push(kArt, art_dmx(1, { 12 }));
    pump_artnet();
    EXPECT_EQ(u1_px(), 11);
    // Syncs stop for 4 s: free-run again (Art-Net 4).
    shim::advance_ms(dmx::kArtSyncTimeoutMs + 1);
    EXPECT_FALSE(dmx::sync_mode());
    EXPECT_EQ(u1_px(), 12);
    shim::net_push(kArt, art_dmx(1, { 13 }));
    pump_artnet();
    EXPECT_EQ(u1_px(), 13);
}

TEST(sacn_data_waits_for_a_sync_on_its_own_address) {
    two_universe_channel();
    shim::net_push(kSacn, sacn_data(1, 100, { 1 }));  // unsynchronized: published at once
    pump_sacn();
    EXPECT_EQ(u1_px(), 1);
    shim::net_push(kSacn, sacn_synced(1, { 30 }, 7));
    shim::net_push(kSacn, sacn_synced(2, { 40 }, 7));
    shim::net_push(kSacn, sacn_sync(8));  // another address: not ours
    pump_sacn();
    EXPECT_TRUE(dmx::sync_mode());
    EXPECT_EQ(u1_px(), 1);
    shim::net_push(kSacn, sacn_sync(7));
    pump_sacn();
    EXPECT_EQ(u1_px(), 30);
    EXPECT_EQ(u2_px(), 40);
    // No sync for 2.5 s: back to free-run, unless Force_Synchronization asks
    // to keep waiting.
    shim::net_push(kSacn, sacn_synced(1, { 31 }, 7, sacn::parser::kOptForceSync));
    pump_sacn();
    shim::advance_ms(dmx::kE131SyncTimeoutMs + 1);
    EXPECT_TRUE(dmx::sync_mode());
    EXPECT_EQ(u1_px(), 30);
    shim::net_push(kSacn, sacn_data(1, 100, { 32 }));  // the source goes unsynchronized
    pump_sacn();
    shim::advance_ms(dmx::kE131SyncTimeoutMs + 1);
    EXPECT_FALSE(dmx::sync_mode());
    EXPECT_EQ(u1_px(), 32);
    Bytes short_sync = sacn_sync(7);
    short_sync.resize(40);  // malformed: counted, ignored
    const auto bad = dmx::get_stats().artnet_bad_packets;
    shim::net_push(kSacn, short_sync);
    pump_sacn();
    EXPECT_EQ(dmx::get_stats().artnet_bad_packets, bad + 1);
}
