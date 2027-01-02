// pixfrog UI emulator — runs the device's real menu/canvas/splash code on a PC
// against an SDL2 framebuffer instead of the ST7789 TFT.
//
// Two ways to drive it:
//   • interactive  : SDL window + keyboard (Up/Down/wheel = rotate, Enter/Space = click)
//   • agent / CI   : line protocol on stdin (left|right|click|shot <p>|set ...|state|quit)
//
// Pass --headless (or set SDL_VIDEODRIVER=dummy) to run without a window; the
// framebuffer and `shot` screenshots still work, fully piloted by stdin.

#include <SDL2/SDL.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

#include "config_store.h"
#include "ui.h"
#include "ui_internal.h"

#include "dmx_emu.h"
#include "encoder_emu.h"
#include "tft_emu.h"

namespace ui   = pixfrog::ui;
namespace det  = pixfrog::ui::detail;
using clock_t_ = std::chrono::steady_clock;

// ── ui:: globals normally provided by components/ui/src/ui.cpp ────────────────
// menu.cpp reads ui::get_ip() / ui::get_net_state() for the HOME dashboard.
// set_link_up()/is_link_up() stay for the TFT/OLED backends' legacy link chip.
namespace pixfrog::ui {
namespace {
uint32_t g_ip        = 0;
bool g_link_up       = false;
NetState g_net_state = NetState::Disconnected;
}  // namespace
void set_ip(uint32_t host_order_ip) {
    g_ip = host_order_ip;
}
uint32_t get_ip() {
    return g_ip;
}
void set_link_up(bool up) {
    g_link_up = up;
}
bool is_link_up() {
    return g_link_up;
}
void set_net_state(NetState s) {
    g_net_state = s;
}
NetState get_net_state() {
    return g_net_state;
}
}  // namespace pixfrog::ui

namespace {

#ifdef CONFIG_PIXFROG_DISPLAY_NV3007
constexpr int kFbW  = 428;  // NV3007 rotated 90° → landscape
constexpr int kFbH  = 142;
constexpr int kZoom = 3;  // window = 1284x426
#else
constexpr int kFbW  = 320;
constexpr int kFbH  = 240;
constexpr int kZoom = 3;  // window = 960x720
#endif

// ── stdin command queue (filled by reader thread, drained on main thread) ─────
std::mutex g_cmd_mtx;
std::deque<std::string> g_cmds;
std::atomic<bool> g_running{ true };

void stdin_reader() {
    std::string line;
    char buf[512];
    while (g_running.load()) {
        if (!std::fgets(buf, sizeof(buf), stdin)) {
            // EOF: let the main loop finish, then stop.
            std::lock_guard<std::mutex> lk(g_cmd_mtx);
            g_cmds.emplace_back("quit");
            return;
        }
        line = buf;
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
            line.pop_back();
        if (line.empty()) continue;
        std::lock_guard<std::mutex> lk(g_cmd_mtx);
        g_cmds.push_back(line);
    }
}

bool pop_cmd(std::string& out) {
    std::lock_guard<std::mutex> lk(g_cmd_mtx);
    if (g_cmds.empty()) return false;
    out = g_cmds.front();
    g_cmds.pop_front();
    return true;
}

// ── Screenshot: build a surface from the RGB565 FB and save as BMP ────────────
void save_shot(const char* path) {
    SDL_Surface* surf = SDL_CreateRGBSurfaceWithFormatFrom(
        const_cast<uint16_t*>(emu_fb_ptr()), kFbW, kFbH, 16, kFbW * 2, SDL_PIXELFORMAT_RGB565);
    if (!surf) {
        std::printf("error: surface: %s\n", SDL_GetError());
        std::fflush(stdout);
        return;
    }
    const int rc = SDL_SaveBMP(surf, path);
    SDL_FreeSurface(surf);
    std::printf(rc == 0 ? "ok shot %s\n" : "error: save %s\n", path);
    std::fflush(stdout);
}

void print_state() {
    const char* name = "?";
    int cursor = 0, channel = 0;
#ifdef PIXFROG_EMULATOR
    det::menu_debug_state(&name, &cursor, &channel);
#endif
    // What the UI task would play for the next press / step: click and long
    // press kinds (+1 confirm, -1 cancel, 0 none), the gauge level and the
    // fingerprint a knob step compares (tick vs bump).
    std::printf("{\"screen\":\"%s\",\"cursor\":%d,\"channel\":%d,\"backlight\":%d,"
                "\"click\":%d,\"long\":%d,\"gauge\":%.3f,\"fp\":%u}\n",
                name, cursor, channel, emu_backlight_pct(), det::menu_press_kind(det::Event::Click),
                det::menu_press_kind(det::Event::LongPress), det::menu_gauge_level(),
                static_cast<unsigned>(det::menu_fingerprint()));
    std::fflush(stdout);
}

uint32_t parse_ip(const char* s) {
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (std::sscanf(s, "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return 0;
    return (a << 24) | (b << 16) | (c << 8) | d;
}

// Execute one agent command. Returns false on "quit".
bool exec_cmd(const std::string& line) {
    if (line == "left") {
        emu_push_event(EmuEvent::RotateLeft);
    } else if (line == "right") {
        emu_push_event(EmuEvent::RotateRight);
    } else if (line == "click") {
        emu_push_event(EmuEvent::Click);
    } else if (line == "idle") {
        // Nobody touched the knob for a while: back HOME, as ui.cpp does it.
        det::menu_on_idle_timeout();
    } else if (line == "longclick") {
        emu_push_event(EmuEvent::LongPress);
    } else if (line.rfind("shot", 0) == 0) {
        const char* p = line.c_str() + 4;
        while (*p == ' ')
            ++p;
        save_shot(*p ? p : "shot.bmp");
    } else if (line.rfind("splash", 0) == 0) {
        // splash <ms> [path] — render the boot animation at t=ms and shot it.
        // Rendered + captured here because the menu loop repaints every frame.
        const char* p = line.c_str() + 6;
        while (*p == ' ')
            ++p;
        char* end           = nullptr;
        const uint32_t t_ms = static_cast<uint32_t>(std::strtoul(p, &end, 10));
        p                   = end;
        while (*p == ' ')
            ++p;
        det::splash_render(t_ms, false);
        save_shot(*p ? p : "splash.bmp");
    } else if (line == "state") {
        print_state();
    } else if (line.rfind("set ip ", 0) == 0) {
        ui::set_ip(parse_ip(line.c_str() + 7));
    } else if (line.rfind("set fps ", 0) == 0) {
        emu_dmx_set_stats(static_cast<uint32_t>(std::strtoul(line.c_str() + 8, nullptr, 10)), 0);
    } else if (line.rfind("set cpu ", 0) == 0) {
        // set cpu <core0> <core1> — fake per-core load in % (HOME).
        char* end     = nullptr;
        const long c0 = std::strtol(line.c_str() + 8, &end, 10);
        const long c1 = std::strtol(end, nullptr, 10);
        emu_dmx_set_cpu(static_cast<int>(c0), static_cast<int>(c1));
    } else if (line.rfind("set pkts ", 0) == 0) {
        emu_dmx_set_pkts(std::strtoull(line.c_str() + 9, nullptr, 10));
    } else if (line.rfind("set active ", 0) == 0) {
        int ch = std::atoi(line.c_str() + 11);
        emu_dmx_set_active(ch, true);
    } else if (line.rfind("set failsafe ", 0) == 0) {
        // set failsafe <ch> — mark a channel as held in signal-loss failsafe.
        emu_dmx_set_failsafe(std::atoi(line.c_str() + 13), true);
    } else if (line.rfind("set shield ", 0) == 0) {
        // set shield <1|2> — the shield under the controller
        pixfrog::config::set_shield(std::atoi(line.c_str() + 11) == 2
                                        ? pixfrog::config::Shield::V2
                                        : pixfrog::config::Shield::V1);
    } else if (line.rfind("set chan ", 0) == 0) {
        // set chan <idx> <proto_enum> <universe_start> <leds> — seed a channel
        // directly, one fixture of that many LEDs, so HOME/MENU renders can be exercised on rich
        // state without driving the whole editor by hand.
        int idx = 0, proto = 0;
        unsigned uni = 0, pix = 0;
        if (std::sscanf(line.c_str() + 9, "%d %d %u %u", &idx, &proto, &uni, &pix) == 4 &&
            idx >= 0 && idx < static_cast<int>(pixfrog::config::kNumChannels)) {
            auto cc           = pixfrog::config::get_channel(static_cast<size_t>(idx));
            cc.protocol       = static_cast<pixfrog::led::Protocol>(proto);
            cc.universe_start = static_cast<uint16_t>(uni);
            pixfrog::config::set_one_fixture(cc, static_cast<uint16_t>(pix));
            pixfrog::config::set_channel(static_cast<size_t>(idx), cc);
        } else {
            std::printf("error: usage: set chan <idx> <proto> <uni> <leds>\n");
            std::fflush(stdout);
        }
    } else if (line.rfind("set patch ", 0) == 0) {
        // set patch <idx> <pixel_map> <fixture_ctl> [<fix_uni> [<fix_dmx>]] —
        // what drives a channel from the network, and its fixtures' address.
        int idx = 0, pm = 1, fc = 0;
        unsigned fu = 0, fd = 1;
        const int got = std::sscanf(line.c_str() + 10, "%d %d %d %u %u", &idx, &pm, &fc, &fu, &fd);
        if (got >= 3 && idx >= 0 && idx < static_cast<int>(pixfrog::config::kNumChannels)) {
            auto cc = pixfrog::config::get_channel(static_cast<size_t>(idx));
            pixfrog::config::set_dmx_modes(cc, pm != 0, fc != 0);
            if (got >= 4)
                pixfrog::config::set_fix_address(cc, static_cast<uint16_t>(fu),
                                                 static_cast<uint16_t>(fd));
            pixfrog::config::set_channel(static_cast<size_t>(idx), cc);
        } else {
            std::printf(
                "error: usage: set patch <idx> <pixel_map> <fixture_ctl> [<uni> [<dmx>]]\n");
            std::fflush(stdout);
        }
    } else if (line.rfind("set gaps ", 0) == 0) {
        // set gaps <idx> [<pos0>:<len> ...] — replace a channel's dead-pixel gaps
        // (0-based physical positions); no pairs clears them.
        char* p  = nullptr;
        long idx = std::strtol(line.c_str() + 9, &p, 10);
        if (idx >= 0 && idx < static_cast<long>(pixfrog::config::kNumChannels)) {
            auto cc = pixfrog::config::get_channel(static_cast<size_t>(idx));
            for (auto& g : cc.gaps)
                g = {};
            unsigned pos = 0, len = 0;
            int used = 0;
            for (size_t k = 0; k < pixfrog::led::kMaxPixelGaps &&
                               std::sscanf(p, " %u:%u%n", &pos, &len, &used) == 2;
                 ++k, p += used)
                cc.gaps[k] = { static_cast<uint16_t>(pos), static_cast<uint16_t>(len) };
            pixfrog::config::set_channel(static_cast<size_t>(idx), cc);
        } else {
            std::printf("error: usage: set gaps <idx> [<pos0>:<len> ...]\n");
            std::fflush(stdout);
        }
    } else if (line.rfind("set fixtures ", 0) == 0) {
        // set fixtures <idx> [<pos0>:<len>[:r][:p<n>] ...] — replace a channel's
        // fixtures (0-based physical positions, r = mounted the other way
        // round, p<n> = DMX profile n).
        char* p  = nullptr;
        long idx = std::strtol(line.c_str() + 13, &p, 10);
        if (idx >= 0 && idx < static_cast<long>(pixfrog::config::kNumChannels)) {
            auto cc = pixfrog::config::get_channel(static_cast<size_t>(idx));
            for (auto& f : cc.fixtures)
                f = {};
            unsigned pos = 0, len = 0;
            int used = 0;
            for (size_t k = 0; k < pixfrog::config::kMaxFixtures &&
                               std::sscanf(p, " %u:%u%n", &pos, &len, &used) == 2;
                 ++k) {
                p              += used;
                const bool rev  = p[0] == ':' && p[1] == 'r';
                if (rev) p += 2;
                unsigned profile = 0;
                if (p[0] == ':' && p[1] == 'p') profile = std::strtoul(p + 2, &p, 10);
                cc.fixtures[k] = pixfrog::config::make_fixture(static_cast<uint16_t>(pos),
                                                               static_cast<uint16_t>(len), rev,
                                                               static_cast<uint8_t>(profile));
            }
            pixfrog::config::set_channel(static_cast<size_t>(idx), cc);
        } else {
            std::printf("error: usage: set fixtures <idx> [<pos0>:<len>[:r][:p<n>] ...]\n");
            std::fflush(stdout);
        }
    } else if (line.rfind("set speaker ", 0) == 0) {
        // set speaker <0|1> — a board with the speaker mod (Settings → Volume)
        ui::set_speaker_present(std::atoi(line.c_str() + 12) != 0);
    } else if (line.rfind("set sd ", 0) == 0) {
        // set sd <n> — fake a microSD holding n .fseq files (0 = no card)
        emu_fseq_set_files(std::atoi(line.c_str() + 7));
    } else if (line.rfind("set net ", 0) == 0) {
        // set net <disconnected|acquiring|connected|error>
        const char* p = line.c_str() + 8;
        if (std::strcmp(p, "disconnected") == 0)
            ui::set_net_state(ui::NetState::Disconnected);
        else if (std::strcmp(p, "acquiring") == 0)
            ui::set_net_state(ui::NetState::Acquiring);
        else if (std::strcmp(p, "connected") == 0)
            ui::set_net_state(ui::NetState::Connected);
        else if (std::strcmp(p, "error") == 0)
            ui::set_net_state(ui::NetState::Error);
        else
            std::printf("error: unknown net state '%s'\n", p);
    } else if (line.rfind("set global ", 0) == 0) {
        // set global <web|sacn|osc|cap> <value> — toggle opt-in services / fps cap so
        // the HOME header status strip can be exercised.
        char field[16] = {};
        int val        = 0;
        if (std::sscanf(line.c_str() + 11, "%15s %d", field, &val) == 2) {
            auto g = pixfrog::config::get_global();
            if (std::strcmp(field, "web") == 0)
                g.web_enabled = (val != 0);
            else if (std::strcmp(field, "sacn") == 0)
                g.sacn_enabled = (val != 0);
            else if (std::strcmp(field, "osc") == 0)
                g.osc_enabled = (val != 0);
            else if (std::strcmp(field, "cap") == 0)
                g.refresh_rate_hz = static_cast<uint8_t>(val);
            else
                std::printf("error: unknown global field '%s'\n", field);
            pixfrog::config::set_global(g);
        } else {
            std::printf("error: usage: set global <web|sacn|osc|cap> <value>\n");
        }
        std::fflush(stdout);
    } else if (line.rfind("set scenes ", 0) == 0) {
        // set scenes <n> — cut the scene list down to n (as a delete from the
        // web would, under a menu that has a later scene open).
        const size_t keep = static_cast<size_t>(std::atoi(line.c_str() + 11));
        while (pixfrog::config::num_scenes() > keep)
            pixfrog::config::delete_scene(pixfrog::config::num_scenes() - 1);
    } else if (line.rfind("set across ", 0) == 0) {
        // set across <scene> <part> <shape> <turn> — as the web screen would.
        unsigned scene = 0, part = 0, shape = 0, turn = 0;
        if (std::sscanf(line.c_str(), "set across %u %u %u %u", &scene, &part, &shape, &turn) ==
            4) {
            auto sc = pixfrog::config::get_scene(scene);
            if (part < sc.num_parts)
                sc.parts[part].across = pixfrog::config::make_across(static_cast<uint8_t>(shape),
                                                                     static_cast<int>(turn));
            pixfrog::config::set_scene(scene, sc);
        } else {
            std::printf("error: usage: set across <scene> <part> <shape> <turn>\n");
        }
        std::fflush(stdout);
    } else if (line.rfind("dump chan ", 0) == 0) {
        // dump chan <idx> — what the menu stored: protocol, pixels, universe, layout,
        // the two switches, the fixtures' address and the fixtures as
        // [pos0, len, reversed, profile, brightness, grouping, white].
        const auto& cc = pixfrog::config::get_channel(
            static_cast<size_t>(std::atoi(line.c_str() + 10)));
        std::printf("{\"proto\":%u,\"pixels\":%u,\"uni\":%u,\"packing\":%u,\"pixel_map\":%d,"
                    "\"fixture_ctl\":%d,"
                    "\"fix\":[%u,%u],\"fixtures\":[",
                    static_cast<unsigned>(cc.protocol), cc.pixel_count, cc.universe_start,
                    pixfrog::config::pixel_layout(cc), pixfrog::config::pixel_mapped(cc) ? 1 : 0,
                    pixfrog::config::fixture_controlled(cc) ? 1 : 0,
                    pixfrog::config::fix_universe(cc), pixfrog::config::fix_dmx_start(cc));
        const size_t nf = pixfrog::config::fixture_count(cc.fixtures,
                                                         pixfrog::config::kMaxFixtures);
        for (size_t k = 0; k < nf; ++k)
            std::printf("%s[%u,%u,%d,%u,%u,%u,%u]", k ? "," : "", cc.fixtures[k].pos,
                        static_cast<unsigned>(cc.fixtures[k].len), cc.fixtures[k].reversed ? 1 : 0,
                        static_cast<unsigned>(cc.fixtures[k].profile), cc.fixtures[k].brightness,
                        cc.fixtures[k].grouping, cc.fixtures[k].white);
        std::printf("]}\n");
        std::fflush(stdout);
    } else if (line.rfind("dump scene ", 0) == 0) {
        // dump scene <idx> — the list's length, then that scene: name, parts as
        // [group, layer, effect, mode, reversed, palette] (group -1 = everything;
        // effect -1 = steady, -2 = black, -3 = as everything; palette -1 = the
        // effect's colours), and what each does over the stage, [shape, turn,
        // phaser alone].
        const auto& sc = pixfrog::config::get_scene(
            static_cast<size_t>(std::atoi(line.c_str() + 11)));
        std::printf("{\"count\":%u,\"name\":\"%s\",\"parts\":[",
                    static_cast<unsigned>(pixfrog::config::num_scenes()), sc.name);
        for (size_t k = 0; k < sc.num_parts; ++k)
            std::printf("%s[%d,%d,%d,%u,%d,%d]", k ? "," : "",
                        pixfrog::config::part_group(sc.parts[k]),
                        pixfrog::config::part_layer(sc.parts[k]),
                        sc.parts[k].effect == pixfrog::config::kSteadyEffect  ? -1
                        : sc.parts[k].effect == pixfrog::config::kBlackEffect ? -2
                        : sc.parts[k].effect == pixfrog::config::kSameEffect  ? -3
                                                                              : sc.parts[k].effect,
                        pixfrog::config::scene_mode_of(sc.parts[k].fixture_mode),
                        pixfrog::config::scene_reverse_of(sc.parts[k].fixture_mode) ? 1 : 0,
                        pixfrog::config::part_palette(sc.parts[k]));
        std::printf("],\"across\":[");
        for (size_t k = 0; k < sc.num_parts; ++k) {
            const auto& a = sc.parts[k].across;
            std::printf("%s[%u,%u,%d]", k ? "," : "", pixfrog::config::across_shape(a),
                        pixfrog::config::across_turn(a),
                        pixfrog::config::across_phaser_only(a) ? 1 : 0);
        }
        std::printf("]}\n");
        std::fflush(stdout);
    } else if (line == "dump show") {
        // What the SHOW menu drives: the levels, the live [effect, palette] (-3 and
        // -1 = the scene's), the scene that plays and the triggers that are on.
        emu_dmx_dump_show();
    } else if (line == "quit") {
        return false;
    } else {
        std::printf("error: unknown cmd '%s'\n", line.c_str());
        std::fflush(stdout);
    }
    return true;
}

void map_key(SDL_Keycode k) {
    switch (k) {
    case SDLK_UP:
    case SDLK_LEFT: emu_push_event(EmuEvent::RotateLeft); break;
    case SDLK_DOWN:
    case SDLK_RIGHT: emu_push_event(EmuEvent::RotateRight); break;
    case SDLK_RETURN:
    case SDLK_SPACE: emu_push_event(EmuEvent::Click); break;
    case SDLK_BACKSPACE: emu_push_event(EmuEvent::LongPress); break;
    default: break;
    }
}

}  // namespace

int main(int argc, char** argv) {
    bool headless = false;
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--headless") == 0) headless = true;
    if (headless) SDL_SetHint(SDL_HINT_VIDEODRIVER, "dummy");

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }

    SDL_Window* win   = nullptr;
    SDL_Renderer* ren = nullptr;
    SDL_Texture* tex  = nullptr;
    if (!headless) {
        win = SDL_CreateWindow("pixfrog emulator", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                               kFbW * kZoom, kFbH * kZoom, 0);
        ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, kFbW,
                                kFbH);
    }

    pixfrog::config::init();
    det::TftConfig tcfg{};
    tcfg.width  = kFbW;
    tcfg.height = kFbH;
    det::tft_init(tcfg);
    det::menu_init();

    std::thread reader(stdin_reader);

    auto present = [&]() {
        if (headless) return;
        // Backlight level as a whole-texture tint — the framebuffer (and so
        // `shot`) stays at full brightness, exactly like the panel's GRAM.
        const Uint8 bl = static_cast<Uint8>(emu_backlight_pct() * 255 / 100);
        SDL_SetTextureColorMod(tex, bl, bl, bl);
        SDL_UpdateTexture(tex, nullptr, emu_fb_ptr(), kFbW * 2);
        SDL_RenderClear(ren);
        SDL_RenderCopy(ren, tex, nullptr, nullptr);
        SDL_RenderPresent(ren);
    };

    // ── Splash phase (mirrors ui.cpp task_main) ───────────────────────────────
    // Skipped in headless so agent/CI runs start deterministically at HOME.
    if (!headless) {
        const auto t0 = clock_t_::now();
        bool done     = false;
        while (g_running.load() && !done) {
            SDL_Event ev;
            while (SDL_PollEvent(&ev)) {
                if (ev.type == SDL_QUIT)
                    g_running = false;
                else if (ev.type == SDL_KEYDOWN)
                    map_key(ev.key.keysym.sym);
            }
            std::string cmd;
            while (pop_cmd(cmd))
                if (!exec_cmd(cmd)) g_running = false;

            const bool clicked  = (det::encoder_poll() == det::Event::Click);
            const uint32_t t_ms = static_cast<uint32_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(clock_t_::now() - t0)
                    .count());
            done = det::splash_render(t_ms, clicked);
            det::backlight_on();
            present();
            std::this_thread::sleep_for(std::chrono::milliseconds(headless ? 1 : 16));
        }
    }

    // ── Main menu loop ─────────────────────────────────────────────────────────
    const uint32_t idle_ms = pixfrog::config::get_global().home_timeout_s * 1000u;
    auto last_event        = clock_t_::now();
    bool idle              = false;
    det::backlight_on();  // headless skips the splash phase above

    while (g_running.load()) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT)
                g_running = false;
            else if (ev.type == SDL_KEYDOWN)
                map_key(ev.key.keysym.sym);
            else if (ev.type == SDL_MOUSEWHEEL)
                emu_push_event(ev.wheel.y > 0 ? EmuEvent::RotateLeft : EmuEvent::RotateRight);
        }
        // One command per iteration: input commands push an encoder event that
        // is dispatched + rendered below in the SAME iteration, so a following
        // `shot`/`state` (next iteration) observes the up-to-date screen.
        std::string cmd;
        if (pop_cmd(cmd))
            if (!exec_cmd(cmd)) g_running = false;

        det::Event e;
        while ((e = det::encoder_poll()) != det::Event::None) {
            last_event = clock_t_::now();
            if (det::backlight_is_dimmed()) {  // first event only wakes the screen
                det::backlight_tick(0);
                continue;
            }
            idle = false;
            det::menu_dispatch(e);
        }

        const uint32_t since_event = static_cast<uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(clock_t_::now() - last_event)
                .count());
        if (!idle && idle_ms && since_event > idle_ms) {
            det::menu_on_idle_timeout();
            idle = true;
        }
        det::backlight_tick(since_event);  // own delay: tft_dim_delay_s

        det::menu_render();
        det::canvas_flush();
        present();
        std::this_thread::sleep_for(std::chrono::milliseconds(headless ? 1 : 16));
    }

    g_running = false;
    if (reader.joinable()) reader.detach();  // fgets may block; don't hang on exit

    if (tex) SDL_DestroyTexture(tex);
    if (ren) SDL_DestroyRenderer(ren);
    if (win) SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
