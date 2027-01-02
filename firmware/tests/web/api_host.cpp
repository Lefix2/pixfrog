// pixfrog_api_host — the real web_config handlers (with the real config_store,
// dmx_manager and sacn behind them) served on a local TCP port, for browser
// tests of the SPA against the actual API instead of a hand-written mock.
//
//   pixfrog_api_host [--port 8080] [--rollback] [--password <pwd>] [--demo]
//                    [--mac <hex>] [--peer <name>,<port>,<mac>[,<hub>]] [--v2]
//
// --v2 is a box on the V2 shield. Its search for the cards of a RibBit line takes
// half a second and finds a supply and eight bars of 120, one of them without
// its LED count — or nobody, on output 8.
//
// Boxes started with each other's --peer are one fleet: each also answers at an
// address of its own, 127.x.y.1 by its port, and Art-Net runs between them.
//
// --demo seeds a show-sized setup and keeps it looking alive (traffic, FPS,
// active channels, a scene and a sequence playing) for the documentation
// screenshots (tools/screenshots/).
//
// State starts from factory defaults (in-memory NVS) on every launch.
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <thread>
#include <vector>

#include "artnet.h"
#include "cJSON.h"
#include "config_store.h"
#include "dmx_logic.h"
#include "dmx_manager.h"
#include "fakes/fseq_fake.h"
#include "fakes/modules_fake.h"
#include "fseq_player.h"
#include "hub_election.h"
#include "shim_control.h"
#include "sim_line.h"
#include "web_config.h"
#include "web_internal.h"

namespace {
using namespace pixfrog;

// Beside the box's own routes, for the browser tests: an effect as this
// firmware draws it, to hold the page's compiled copy (engine.wasm) against.
// {"effect": …, "pixels": n, "t": ms} → n RGB triplets.
esp_err_t handle_reference(httpd_req_t* req) {
    char body[1024];
    web::impl::read_body(req, body, sizeof(body) - 1);
    cJSON* j = cJSON_Parse(body);
    config::Effect fx{};
    web::impl::apply_effect_json(cJSON_GetObjectItem(j, "effect"), fx);
    const auto n = static_cast<uint16_t>(cJSON_GetObjectItem(j, "pixels")->valueint);
    const auto t = static_cast<uint64_t>(cJSON_GetObjectItem(j, "t")->valuedouble);
    cJSON_Delete(j);
    std::vector<uint8_t> rgb(n * 3u);
    dmx::logic::fill_effect_run(rgb.data(), rgb.size(), n, 3, fx, t);
    return httpd_resp_send(req, reinterpret_cast<const char*>(rgb.data()), rgb.size());
}

volatile bool g_stop = false;

// The shield task's part: the real jobs, on simulated lines (sim_line.h).
void answer_jobs() {
    while (true) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        auto& m = fake::modules();
        if (m.search.step != shield::Step::Running) continue;
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const shield::Job job = m.line_job;
        shield::SimLine line(job.output, nullptr, nullptr);
        const char* why  = shield::refuse(job);
        shield::Search s = m.search;
        s.step           = shield::Step::Failed;
        s.why            = why;
        m.search         = why ? s : shield::run(job, line);
    }
}

// Where the box serving `port` is, for its siblings.
uint32_t address_of(uint16_t port) {
    return 0x7F000001u | static_cast<uint32_t>(port) << 8;
}

using pixfrog::led::Protocol;

// A stage on seven lines: five bars standing on each side, a ring around a
// matrix, a truss across the top, a festoon, and on the floor four bars on
// their DMX profiles — hung on the plan, in four groups. The factory
// effects plus one with a phaser and wings, a two-part scene and one that crosses
// the stage, the full control preset on universe 100, a three-item playlist.
void seed_stage() {
    namespace cfg = pixfrog::config;
    cfg::StageConfig plan{};
    const auto hang = [&](size_t output, int fixture, uint8_t shape, uint8_t arg,
                          std::initializer_list<int> xy) {  // in LED pitches
        cfg::StageItem it{};
        it.output  = static_cast<uint8_t>(output);
        it.fixture = static_cast<uint8_t>(fixture);
        it.shape   = shape;
        it.arg     = arg;
        for (int v : xy) {
            it.points[it.count / 2][it.count % 2] = static_cast<int16_t>(v * 4);
            ++it.count;
        }
        it.count /= 2;
        cfg::stage_add(plan, it);
    };
    cfg::FixtureGroup bars{};
    std::strcpy(bars.name, "Bars");
    for (int k = 0; k < 10; ++k) {
        const int out = k / 5, x = k < 5 ? k * 13 : 188 + (k - 5) * 13;
        hang(static_cast<size_t>(out), k % 5, cfg::kStagePath, 0, { x, 60, x, 0 });
        bars.members[bars.count++] = { static_cast<uint8_t>(out), static_cast<uint8_t>(k % 5) };
    }
    hang(2, 0, cfg::kStageRing, 0, { 120, 34, 120, 11 });
    hang(3, 0, cfg::kStageGrid, 10, { 108, 24, 132, 24, 108, 44 });
    hang(4, 0, cfg::kStagePath, 0, { 0, -14, 240, -14 });
    hang(5, 0, cfg::kStagePath, 0, { 72, -8, 88, 2, 104, -2, 120, 4, 136, -2, 152, 2, 168, -8 });
    for (int k = 0; k < 4; ++k)
        hang(6, k, cfg::kStagePath, 0, { 57 + 32 * k, 70, 87 + 32 * k, 70 });
    cfg::set_stage(plan);
    cfg::GroupsConfig groups{};
    groups.count     = 4;
    groups.groups[0] = bars;
    const auto group = [&](size_t at, const char* name, std::initializer_list<cfg::FixtureRef> on) {
        std::strcpy(groups.groups[at].name, name);
        for (const cfg::FixtureRef& f : on)
            groups.groups[at].members[groups.groups[at].count++] = f;
    };
    group(1, "Centre", { { 2, 0 }, { 3, 0 } });
    group(2, "Lines", { { 4, 0 }, { 5, 0 } });
    group(3, "Front", { { 6, 0 }, { 6, 1 }, { 6, 2 }, { 6, 3 } });
    cfg::set_groups(groups);
}

void seed_demo() {
    namespace cfg = pixfrog::config;
    struct Line {
        Protocol p;
        uint16_t px;
    };
    const Line lines[cfg::kNumChannels] = {
        { Protocol::WS2815, 300 }, { Protocol::WS2815, 300 }, { Protocol::WS2812B, 144 },
        { Protocol::SK6812, 120 }, { Protocol::APA102, 240 }, { Protocol::WS2811, 50 },
        { Protocol::WS2815, 120 }, { Protocol::Off, 0 },
    };
    for (size_t ch = 0; ch < cfg::kNumChannels; ++ch) {
        auto c     = cfg::get_channel(ch);
        c.protocol = lines[ch].p;
        if (lines[ch].px) cfg::set_one_fixture(c, lines[ch].px);
        if (ch < 2)  // five 60-LED bars
            for (uint16_t k = 0; k < 5; ++k)
                c.fixtures[k] = cfg::make_fixture(static_cast<uint16_t>(60 * k), 60);
        if (ch == 6) {  // four 30-LED bars: RGB FX ×2, Full, RGB
            const uint8_t profiles[] = { 2, 2, 3, 0 };
            for (uint16_t k = 0; k < 4; ++k)
                c.fixtures[k] = cfg::make_fixture(static_cast<uint16_t>(30 * k), 30, k == 2,
                                                  profiles[k]);
            // Driven both ways: its pixels where it is addressed, its bars
            // on their profiles from a universe of their own.
            cfg::set_dmx_modes(c, true, true);
            cfg::set_fix_address(c, 100, 1);
        }
        cfg::set_channel(ch, c);
        pixfrog::dmx::mark_channel_dirty(ch);
    }
    seed_stage();
    auto g = cfg::get_global();
    std::strcpy(g.short_name, "pixfrog-stage");
    std::strcpy(g.long_name, "pixfrog · stage left");
    g.sacn_enabled  = true;
    g.scene_fade_ms = 1500;
    cfg::set_global(g);
    cfg::Effect breathe{};
    std::strcpy(breathe.name, "Breathe");
    breathe.num_colors   = 1;
    breathe.colors[0][1] = 90;
    breathe.colors[0][2] = 255;
    breathe.ph_wave      = cfg::kPhaserSin;
    breathe.ph_rate      = 10;  // 0.5 Hz
    breathe.ph_spread    = 16;
    breathe.wings        = 2;
    const int fx         = cfg::add_effect(breathe);
    cfg::Scene wash      = cfg::make_scene("Wash", 0);  // warm white…
    wash.num_parts       = 2;
    wash.parts[1]        = {
        cfg::row_of_group(3), static_cast<uint8_t>(fx), cfg::kFixtureModeChain, 0, {}
    };  // …the front breathing
    cfg::set_scene(0, wash);
    cfg::Scene diagonal      = cfg::make_scene("Diagonal", 2);  // Rainbow
    diagonal.parts[0].across = cfg::make_across(cfg::kAcrossSweep, 30);
    cfg::add_scene(diagonal);
    auto ctl     = cfg::default_control();
    ctl.enabled  = 1;
    ctl.universe = 100;
    cfg::control_apply_preset(ctl, cfg::ControlPreset::Full);
    cfg::set_control(ctl);
    cfg::FseqPlaylist pl{};
    const char* names[]  = { "intro.fseq", "show.fseq", "loop.fseq" };
    const uint8_t reps[] = { 1, 2, 1 };
    for (size_t i = 0; i < 3; ++i) {
        std::strcpy(pl.items[i].name, names[i]);
        pl.items[i].repeat = reps[i];
    }
    pl.count = 3;
    pl.loop  = 1;
    cfg::set_playlist(pl);
    pixfrog::dmx::mark_global_dirty();
    pixfrog::dmx::handle_pending_remaps();
    pixfrog::dmx::scene_start_at(2, pixfrog::dmx::on_groups(1u << 2), 0);  // Rainbow on "Lines"
    pixfrog::fseq::start("show.fseq", true);
    pixfrog::fseq::fake::set(pixfrog::fseq::Status::Playing, 42'000);
}

// Art-Net traffic, 60 FPS, per-line activity and rendered pixels, as a live
// rig shows them.
void keep_demo_alive() {
    for (;;) {
        for (size_t ch = 0; ch < 7; ++ch)
            if (ch != 4 && ch != 5) pixfrog::dmx::note_channel_activity(ch);
        for (int i = 0; i < 25; ++i)
            pixfrog::dmx::note_packet_rx();
        pixfrog::dmx::set_current_fps(60);
        // Draw as compose_task does, so the dashboard's live preview moves.
        pixfrog::dmx::handle_pending_remaps();
        pixfrog::dmx::swap_universes();
        pixfrog::dmx::update_show_control();
        for (size_t ch = 0; ch < pixfrog::config::kNumChannels; ++ch) {
            pixfrog::dmx::decode_pixels_for_channel(ch);
            pixfrog::dmx::swap_pixels(ch);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}
void on_signal(int) {
    g_stop = true;
}
}  // namespace

int main(int argc, char** argv) {
    uint16_t port        = 8080;
    bool rollback        = false;
    const char* password = nullptr;
    bool demo            = false;
    bool no_persist      = false;  // NVS dead at boot: RAM-only settings
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--port") && i + 1 < argc)
            port = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--rollback"))
            rollback = true;
        else if (!std::strcmp(argv[i], "--password") && i + 1 < argc)
            password = argv[++i];
        else if (!std::strcmp(argv[i], "--demo"))
            demo = true;
        else if (!std::strcmp(argv[i], "--mac") && i + 1 < argc) {
            uint8_t mac[6];
            if (pixfrog::web::hub::parse_mac(argv[++i], mac)) shim::set_mac(mac);
        } else if (!std::strcmp(argv[i], "--peer") && i + 1 < argc) {
            // name,port,mac[,hub]: a sibling box.
            char name[32] = "", mac[16] = "", hub[4] = "0";
            unsigned peer_port = 0;
            if (std::sscanf(argv[++i], "%31[^,],%u,%15[^,],%3s", name, &peer_port, mac, hub) >= 3)
                shim::mdns_add_peer(name, address_of(static_cast<uint16_t>(peer_port)), "pixfrog",
                                    name, "v0.0.0-host", mac, hub,
                                    static_cast<uint16_t>(peer_port));
        } else if (!std::strcmp(argv[i], "--v2")) {
            pixfrog::config::set_shield(pixfrog::config::Shield::V2);
            std::thread(answer_jobs).detach();
        } else if (!std::strcmp(argv[i], "--no-persist"))
            no_persist = true;
    }
    std::signal(SIGTERM, on_signal);
    std::signal(SIGINT, on_signal);

    shim::use_real_clock(true);
    shim::nvs_wipe();
    if (no_persist) {
        shim::nvs_fail_init(5);
        shim::nvs_fail_erase(5);
    }
    pixfrog::config::init();
    pixfrog::dmx::init();
    // One lit WS2815 line so the dashboard and editors have something to show.
    auto c     = pixfrog::config::get_channel(0);
    c.protocol = pixfrog::led::Protocol::WS2815;
    pixfrog::config::set_one_fixture(c, 60);
    pixfrog::config::set_channel(0, c);
    if (rollback) {
        pixfrog::config::RollbackRecord r{};
        std::strcpy(r.rejected_version, "v9.9.9-bad");
        std::strcpy(r.rejected_slot, "ota_1");
        std::strcpy(r.running_version, "v0.0.0-host");
        r.reset_reason = 6;  // task-wdt
        pixfrog::config::set_rollback(r);
    }
    if (password) pixfrog::config::set_web_password(password);
    if (demo) {
        seed_demo();
        std::thread(keep_demo_alive).detach();
    }
    pixfrog::web::start();
    httpd_uri_t reference{};
    reference.uri     = "/test/effect";
    reference.method  = HTTP_POST;
    reference.handler = handle_reference;
    httpd_register_uri_handler(nullptr, &reference);
    // The status push and mDNS election tasks, on their own threads as on the
    // device.
    std::thread([] { shim::run_task("web_push"); }).detach();
    std::thread([] { shim::run_task("web_hub"); }).detach();
    shim::net_real(pixfrog::artnet::kArtnetPort, address_of(port));
    pixfrog::artnet::set_show_handler(pixfrog::web::follow_show);
    pixfrog::artnet::start();
    std::thread([] { shim::run_task("artnet_rx"); }).detach();
    std::printf("pixfrog_api_host listening on http://127.0.0.1:%u\n", port);
    std::fflush(stdout);
    shim::http_serve(port, &g_stop, address_of(port));
    std::_Exit(0);  // the tasks still run: nothing they use may be torn down
}
