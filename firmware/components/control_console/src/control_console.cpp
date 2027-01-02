#include "control_console.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>

#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "audio.h"
#include "config_store.h"
#include "dmx_manager.h"
#include "fpp_sync.h"
#include "fseq_player.h"
#include "led_output.h"
#include "led_protocols.h"
#include "net.h"
#include "osc.h"
#include "sacn.h"
#include "shield.h"
#include "ui.h"
#include "web_config.h"

namespace pixfrog::console {

namespace {

constexpr const char* TAG = "CONSOLE";

// ── response helpers ────────────────────────────────────────────────────────
// Handlers always return 0 (via ok/err) so esp_console never appends its own
// "command returned non-zero" line and the OK/ERR terminator stays the last
// word of every response.

int ok() {
    printf("OK\n");
    return 0;
}

int err(const char* msg) {
    printf("ERR %s\n", msg);
    return 0;
}

// ── parse / format helpers ──────────────────────────────────────────────────

bool parse_u32(const char* s, uint32_t& out) {
    char* end             = nullptr;
    const unsigned long v = strtoul(s, &end, 0);
    if (end == s || *end != '\0') return false;
    out = static_cast<uint32_t>(v);
    return true;
}

bool parse_u32_in(const char* s, uint32_t lo, uint32_t hi, uint32_t& out) {
    return parse_u32(s, out) && out >= lo && out <= hi;
}

bool parse_bool(const char* s, bool& out) {
    uint32_t v = 0;
    if (!parse_u32(s, v) || v > 1) return false;
    out = (v != 0);
    return true;
}

bool parse_ip(const char* s, uint32_t& out) {
    unsigned a, b, c, d;
    char tail;
    if (sscanf(s, "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4) return false;
    if (a > 255 || b > 255 || c > 255 || d > 255) return false;
    out = (a << 24) | (b << 16) | (c << 8) | d;
    return true;
}

void fmt_ip(uint32_t ip, char* buf, size_t cap) {
    snprintf(buf, cap, "%u.%u.%u.%u", static_cast<unsigned>((ip >> 24) & 0xFFu),
             static_cast<unsigned>((ip >> 16) & 0xFFu), static_cast<unsigned>((ip >> 8) & 0xFFu),
             static_cast<unsigned>(ip & 0xFFu));
}

// Accepts the enum name (case-insensitive) or its numeric value.
int lookup_name(const char* const* names, size_t count, const char* s) {
    uint32_t v = 0;
    if (parse_u32(s, v)) return v < count ? static_cast<int>(v) : -1;
    for (size_t i = 0; i < count; ++i) {
        if (strcasecmp(names[i], s) == 0) return static_cast<int>(i);
    }
    return -1;
}

void copy_str(char* dst, size_t cap, const char* src) {
    memset(dst, 0, cap);
    const size_t n = strlen(src);
    memcpy(dst, src, n < cap - 1 ? n : cap - 1);
}

int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Decodes `hex` into `out` (cap bytes). Returns decoded length, or 0 on
// odd-length/non-hex/overflow input.
size_t parse_hex(const char* hex, uint8_t* out, size_t cap) {
    const size_t hl = strlen(hex);
    if (hl == 0 || (hl % 2) != 0 || hl / 2 > cap) return 0;
    for (size_t i = 0; i < hl / 2; ++i) {
        const int hi = hex_nibble(hex[2 * i]);
        const int lo = hex_nibble(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return 0;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return hl / 2;
}

void print_hex_line(const char* key, const uint8_t* data, size_t len) {
    printf("%s=", key);
    for (size_t i = 0; i < len; ++i)
        printf("%02x", data[i]);
    printf("\n");
}

// ── version / status / stats ────────────────────────────────────────────────

int cmd_version(int, char**) {
    const esp_app_desc_t* app = esp_app_get_description();
    printf("project=%s\n", app->project_name);
    printf("version=%s\n", app->version);
    printf("idf=%s\n", esp_get_idf_version());
    printf("compile=%s %s\n", app->date, app->time);
    printf("partition=%s\n", esp_ota_get_running_partition()->label);
    config::RollbackRecord rb{};
    if (config::get_rollback(rb)) {
        printf("last_rollback=%s on %s rejected, running %s, reset_reason=%u, acknowledged=%u\n",
               rb.rejected_version, rb.rejected_slot, rb.running_version, rb.reset_reason,
               rb.acknowledged);
    } else {
        printf("last_rollback=none\n");
    }
    return ok();
}

// rollback ack — mark the recorded OTA rollback as seen (clears the web banner).
int cmd_rollback(int argc, char** argv) {
    if (argc != 2 || strcmp(argv[1], "ack") != 0) return err("usage: rollback ack");
    config::RollbackRecord rb{};
    if (!config::get_rollback(rb)) return err("no rollback recorded");
    rb.acknowledged = 1;
    if (!config::set_rollback(rb)) printf("warn=not_persisted\n");
    return ok();
}

int cmd_status(int, char**) {
    char ip[16];
    fmt_ip(ui::get_ip(), ip, sizeof(ip));
    uint8_t mac[6] = {};
    esp_read_mac(mac, ESP_MAC_ETH);

    printf("uptime_ms=%lld\n", esp_timer_get_time() / 1000);
    printf("link=%d\n", ui::is_link_up() ? 1 : 0);
    printf("ip=%s\n", ip);
    printf("mac=%02x:%02x:%02x:%02x:%02x:%02x\n", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    printf("fps=%lu\n", static_cast<unsigned long>(dmx::get_stats().current_fps));
    printf("cal=%d\n", static_cast<int>(output::get_calibration_mode()));
    printf("persist_ok=%d\n", config::is_persistence_ok() ? 1 : 0);
    printf("fb_bytes=%u\n", static_cast<unsigned>(output::fb_bytes()));
    printf("heap_free=%u\n", static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
    // The output's DMA lists come from here, in one block each, at every
    // frame-length change: the largest block is what matters.
    printf("dma_free=%u dma_largest=%u\n",
           static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)),
           static_cast<unsigned>(
               heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)));
    printf("psram_free=%u\n", static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
    return ok();
}

int cmd_stats(int, char**) {
    const dmx::Stats s = dmx::get_stats();
    printf("frames_emitted=%llu\n", static_cast<unsigned long long>(s.frames_emitted));
    printf("artnet_packets_rx=%llu\n", static_cast<unsigned long long>(s.artnet_packets_rx));
    printf("artnet_bad_packets=%llu\n", static_cast<unsigned long long>(s.artnet_bad_packets));
    printf("artnet_ctrl_rx=%llu\n", static_cast<unsigned long long>(s.artnet_ctrl_rx));
    printf("sacn_packets_rx=%llu\n", static_cast<unsigned long long>(s.sacn_packets_rx));
    const osc::Counts o = osc::counts();
    printf("osc_messages=%lu\n", static_cast<unsigned long>(o.messages));
    printf("osc_refused=%lu\n", static_cast<unsigned long>(o.refused));
    printf("dma_underruns=%lu\n", static_cast<unsigned long>(s.dma_underruns));
    printf("current_fps=%lu\n", static_cast<unsigned long>(s.current_fps));
    const output::DebugCounters d = output::get_debug_counters();
    printf("lcd_trans_done=%lu\n", static_cast<unsigned long>(d.trans_done));
    printf("lcd_vsync=%lu\n", static_cast<unsigned long>(d.vsync));
    printf("lcd_msync_err=%lu\n", static_cast<unsigned long>(d.msync_err));
    printf("render_wait_us=%lu\n", static_cast<unsigned long>(d.wait_us));
    printf("render_encode_us=%lu\n", static_cast<unsigned long>(d.encode_us));
    printf("render_submit_us=%lu\n", static_cast<unsigned long>(d.submit_us));
    printf("render_decode_us=%lu\n", static_cast<unsigned long>(s.decode_us));
    printf("render_decode_max_us=%lu\n", static_cast<unsigned long>(s.decode_max_us));
    for (int core = 0; core < 2; ++core)
        if (s.cpu_load[core] == dmx::kCpuLoadUnknown)
            printf("cpu%d_load=-\n", core);
        else
            printf("cpu%d_load=%u\n", core, static_cast<unsigned>(s.cpu_load[core]));
    return ok();
}

// tasks — each task's share of a core over half a second, like top, and the
// least stack it ever had free (bytes): "task=render core=1 prio=20 cpu=46
// stack_free=2100" (core -1: either core).
int cmd_tasks(int argc, char**) {
    if (argc != 1) return err("usage: tasks");
#if configUSE_TRACE_FACILITY && configGENERATE_RUN_TIME_STATS
    constexpr UBaseType_t kMax = 40;
    // In PSRAM, for the call only: internal RAM is what the DMA lists need.
    auto* before = static_cast<TaskStatus_t*>(
        heap_caps_malloc(2 * kMax * sizeof(TaskStatus_t), MALLOC_CAP_SPIRAM));
    if (!before) return err("out of memory");
    TaskStatus_t* after            = before + kMax;
    configRUN_TIME_COUNTER_TYPE t0 = 0, t1 = 0;
    const UBaseType_t n0 = uxTaskGetSystemState(before, kMax, &t0);
    vTaskDelay(pdMS_TO_TICKS(500));
    const UBaseType_t n1 = uxTaskGetSystemState(after, kMax, &t1);
    const auto window    = static_cast<uint32_t>(t1 - t0);
    if (window == 0) {
        heap_caps_free(before);
        return err("no run time measured");
    }
    for (UBaseType_t i = 0; i < n1; ++i) {
        uint32_t ran = 0;
        for (UBaseType_t j = 0; j < n0; ++j)
            if (before[j].xHandle == after[i].xHandle)
                ran = static_cast<uint32_t>(after[i].ulRunTimeCounter - before[j].ulRunTimeCounter);
#if configTASKLIST_INCLUDE_COREID
        const int core = after[i].xCoreID == tskNO_AFFINITY ? -1
                                                            : static_cast<int>(after[i].xCoreID);
#else
        const int core = -1;
#endif
        printf("task=%s core=%d prio=%u cpu=%lu stack_free=%lu\n", after[i].pcTaskName, core,
               static_cast<unsigned>(after[i].uxCurrentPriority),
               static_cast<unsigned long>(static_cast<uint64_t>(ran) * 100u / window),
               static_cast<unsigned long>(after[i].usStackHighWaterMark));
    }
    heap_caps_free(before);
    return ok();
#else
    return err("run time stats not built in");
#endif
}

int cmd_chstat(int, char**) {
    for (size_t ch = 0; ch < config::kNumChannels; ++ch) {
        const auto& c = config::get_channel(ch);
        printf("ch%u protocol=%s universe=%u pixels=%u active=%d capacity_ok=%d failsafe=%d "
               "merge=%d\n",
               static_cast<unsigned>(ch), led::protocol_name(c.protocol), c.universe_start,
               c.pixel_count, dmx::is_channel_active(ch) ? 1 : 0,
               dmx::is_channel_capacity_ok(ch) ? 1 : 0, dmx::is_channel_failsafe(ch) ? 1 : 0,
               dmx::is_channel_merging(ch) ? 1 : 0);
    }
    return ok();
}

// ── global config ───────────────────────────────────────────────────────────

void print_global(const config::GlobalConfig& g) {
    char ip[16], mask[16], gw[16];
    fmt_ip(g.static_ip, ip, sizeof(ip));
    fmt_ip(g.static_mask, mask, sizeof(mask));
    fmt_ip(g.static_gateway, gw, sizeof(gw));
    printf("dhcp=%d\n", g.use_dhcp ? 1 : 0);
    printf("ip_fallback=%s\n", config::ip_fallback_id(g.ip_fallback));
    printf("ip=%s\n", ip);
    printf("mask=%s\n", mask);
    printf("gw=%s\n", gw);
    printf("short_name=%s\n", g.short_name);
    printf("long_name=%s\n", g.long_name);
    printf("reply_unicast=%d\n", g.artnet_poll_reply_unicast ? 1 : 0);
    printf("refresh_hz=%u\n", g.refresh_rate_hz);
    printf("home_timeout_s=%u\n", g.home_timeout_s);
    printf("tft_brightness=%u\n", config::tft_brightness_pct(g));
    printf("tft_idle_dim=%u\n", config::tft_idle_dim_pct(g));
    printf("tft_dim_delay_s=%u\n", config::tft_dim_delay_s(g));
    printf("web_enabled=%d\n", g.web_enabled ? 1 : 0);
    printf("sacn_enabled=%d\n", g.sacn_enabled ? 1 : 0);
    printf("osc_enabled=%d\n", g.osc_enabled ? 1 : 0);
    printf("osc_port=%u\n", config::osc_port(g));
    printf("priority=%s\n", config::kPriorityIds[config::priority_order(g)]);
    printf("fpp_remote=%d\n", g.fpp_remote ? 1 : 0);
    printf("follow_live=%d\n", g.follow_live ? 1 : 0);
    printf("web_auth=%d\n", config::web_password_set() ? 1 : 0);
    static const char* const kFailsafeNames[] = { "hold", "blackout", "color", "scene" };
    printf("failsafe_mode=%s\n", kFailsafeNames[g.failsafe_mode <= 3 ? g.failsafe_mode : 0]);
    printf("failsafe_timeout_s=%u\n", g.failsafe_timeout_s);
    printf("failsafe_color=%02x%02x%02x\n", g.failsafe_r, g.failsafe_g, g.failsafe_b);
    printf("failsafe_scene=%u\n", g.failsafe_scene);
    printf("boot_scene=%u\n", g.boot_scene);
    printf("merge_mode=%s\n", g.merge_mode == config::kMergeLtp ? "LTP" : "HTP");
    printf("language=%s\n", g.language == config::kLangFrench ? "fr" : "en");
    printf("hub_preferred=%d\n", g.hub_preferred ? 1 : 0);
    printf("fseq_universe=%u\n", config::fseq_universe(g));
    printf("speaker_volume=%u\n", config::speaker_volume_pct(g));
}

int cmd_global(int argc, char** argv) {
    if (argc == 1) {
        print_global(config::get_global());
        return ok();
    }
    if (argc != 3) return err("usage: global [<key> <value>]");

    config::GlobalConfig g = config::get_global();
    const char* key        = argv[1];
    const char* val        = argv[2];
    bool network_changed   = false;
    uint32_t u             = 0;

    if (strcmp(key, "dhcp") == 0) {
        if (!parse_bool(val, g.use_dhcp)) return err("dhcp: 0|1");
        network_changed = true;
    } else if (strcmp(key, "language") == 0) {  // web UI language
        if (strcmp(val, "en") == 0 || strcmp(val, "0") == 0)
            g.language = config::kLangEnglish;
        else if (strcmp(val, "fr") == 0 || strcmp(val, "1") == 0)
            g.language = config::kLangFrench;
        else
            return err("language: en|fr");
    } else if (strcmp(key, "hub_preferred") == 0) {  // answers pixfrog.local first
        bool b = false;
        if (!parse_bool(val, b)) return err("hub_preferred: 0|1");
        g.hub_preferred = b ? 1 : 0;
    } else if (strcmp(key, "fseq_universe") == 0) {  // universe of FSEQ byte 0
        if (!parse_u32_in(val, 1, dmx::kMaxUniverseNumber, u))
            return err("fseq_universe: 1..32767");
        g.fseq_universe = static_cast<uint16_t>(u);
    } else if (strcmp(key, "speaker_volume") == 0) {  // 0 = off
        if (!parse_u32_in(val, 0, 100, u)) return err("speaker_volume: 0..100 (0=off)");
        g.speaker_volume = static_cast<uint8_t>(u);
    } else if (strcmp(key, "ip_fallback") == 0) {
        const int fb = config::ip_fallback_from_id(val);
        if (fb < 0) return err("ip_fallback: linklocal|artnet");
        g.ip_fallback = static_cast<uint8_t>(fb);
    } else if (strcmp(key, "ip") == 0) {
        if (!parse_ip(val, g.static_ip)) return err("ip: a.b.c.d");
        network_changed = true;
    } else if (strcmp(key, "mask") == 0) {
        if (!parse_ip(val, g.static_mask)) return err("mask: a.b.c.d");
        network_changed = true;
    } else if (strcmp(key, "gw") == 0) {
        if (!parse_ip(val, g.static_gateway)) return err("gw: a.b.c.d");
        network_changed = true;
    } else if (strcmp(key, "short_name") == 0) {
        copy_str(g.short_name, sizeof(g.short_name), val);
    } else if (strcmp(key, "long_name") == 0) {
        copy_str(g.long_name, sizeof(g.long_name), val);
    } else if (strcmp(key, "reply_unicast") == 0) {
        if (!parse_bool(val, g.artnet_poll_reply_unicast)) return err("reply_unicast: 0|1");
    } else if (strcmp(key, "refresh_hz") == 0) {
        if (!parse_u32_in(val, config::kMinRefreshHz, config::kMaxRefreshHz, u))
            return err("refresh_hz: 20..120");
        g.refresh_rate_hz = static_cast<uint8_t>(u);
    } else if (strcmp(key, "home_timeout_s") == 0) {
        if (!parse_u32_in(val, 0, 65535, u)) return err("home_timeout_s: 0..65535");
        g.home_timeout_s = static_cast<uint16_t>(u);
    } else if (strcmp(key, "tft_brightness") == 0) {
        if (!parse_u32_in(val, config::kTftBrightnessMin, 100, u))
            return err("tft_brightness: 10..100 (%)");
        g.tft_brightness = static_cast<uint8_t>(u);
    } else if (strcmp(key, "tft_idle_dim") == 0) {
        if (!parse_u32_in(val, 0, 100, u)) return err("tft_idle_dim: 0..100 (0=never dim)");
        g.tft_idle_dim = static_cast<uint8_t>(u);
    } else if (strcmp(key, "tft_dim_delay_s") == 0) {
        if (!parse_u32_in(val, 0, config::kTftDimDelayMaxS, u))
            return err("tft_dim_delay_s: 0..3600 (0=never dim)");
        g.tft_dim_delay_s = static_cast<uint16_t>(u);
    } else if (strcmp(key, "web_enabled") == 0) {
        if (!parse_bool(val, g.web_enabled)) return err("web_enabled: 0|1");
    } else if (strcmp(key, "sacn_enabled") == 0) {
        if (!parse_bool(val, g.sacn_enabled)) return err("sacn_enabled: 0|1");
    } else if (strcmp(key, "osc_enabled") == 0) {
        if (!parse_bool(val, g.osc_enabled)) return err("osc_enabled: 0|1");
    } else if (strcmp(key, "osc_port") == 0) {  // a running receiver takes it up by itself
        if (!parse_u32_in(val, 1, 65535, u)) return err("osc_port: 1..65535");
        g.osc_port = static_cast<uint16_t>(u);
    } else if (strcmp(key, "priority") == 0) {  // who wins first (config::Source)
        const int order = config::priority_from_id(val);
        if (order < 0) return err("priority: dmx, osc and pixels in any order, as dmx,osc,pixels");
        g.priority = static_cast<uint8_t>(order);
    } else if (strcmp(key, "fpp_remote") == 0) {
        if (!parse_bool(val, g.fpp_remote)) return err("fpp_remote: 0|1");
    } else if (strcmp(key, "follow_live") == 0) {  // another pixfrog's Live screen (ArtCommand)
        if (!parse_bool(val, g.follow_live)) return err("follow_live: 0|1");
    } else if (strcmp(key, "failsafe_mode") == 0) {
        static const char* const kFailsafeNames[] = { "hold", "blackout", "color", "scene" };
        const int m                               = lookup_name(kFailsafeNames, 4, val);
        if (m < 0) return err("failsafe_mode: hold|blackout|color|scene or 0..3");
        g.failsafe_mode = static_cast<uint8_t>(m);
    } else if (strcmp(key, "failsafe_scene") == 0) {
        if (config::num_scenes() == 0 || !parse_u32_in(val, 0, config::num_scenes() - 1, u))
            return err("failsafe_scene: an existing scene index (see `scene`)");
        g.failsafe_scene = static_cast<uint8_t>(u);
    } else if (strcmp(key, "boot_scene") == 0) {
        if (!parse_u32_in(val, 0, config::num_scenes(), u))
            return err("boot_scene: 0=none, N = scene N-1");
        g.boot_scene = static_cast<uint8_t>(u);
    } else if (strcmp(key, "failsafe_timeout_s") == 0) {
        if (!parse_u32_in(val, 0, 3600, u)) return err("failsafe_timeout_s: 0..3600 (0=off)");
        g.failsafe_timeout_s = static_cast<uint16_t>(u);
    } else if (strcmp(key, "failsafe_color") == 0) {
        uint8_t rgb[3];
        if (parse_hex(val, rgb, 3) != 3) return err("failsafe_color: rrggbb");
        g.failsafe_r = rgb[0];
        g.failsafe_g = rgb[1];
        g.failsafe_b = rgb[2];
    } else if (strcmp(key, "merge_mode") == 0) {
        static const char* const kMergeNames[] = { "HTP", "LTP" };
        const int m                            = lookup_name(kMergeNames, 2, val);
        if (m < 0) return err("merge_mode: HTP|LTP or 0..1");
        g.merge_mode = static_cast<uint8_t>(m);
    } else if (strcmp(key, "web_password") == 0) {
        // UART = the trusted physical recovery channel. `-` clears (auth off).
        const bool cleared = (strcmp(val, "-") == 0);
        if (!cleared && strlen(val) > config::kMaxWebPasswordLen)
            return err("web_password: at most 63 characters");
        if (!config::set_web_password(cleared ? "" : val)) printf("warn=not_persisted\n");
        printf("web_auth=%d\n", config::web_password_set() ? 1 : 0);
        return ok();
    } else {
        return err("unknown key (dhcp ip_fallback language hub_preferred fseq_universe "
                   "speaker_volume ip mask gw "
                   "net subnet "
                   "short_name long_name "
                   "reply_unicast "
                   "refresh_hz home_timeout_s tft_brightness tft_idle_dim tft_dim_delay_s "
                   "web_enabled "
                   "sacn_enabled osc_enabled osc_port priority fpp_remote follow_live "
                   "web_password "
                   "failsafe_mode failsafe_timeout_s failsafe_color failsafe_scene boot_scene "
                   "merge_mode)");
    }

    const bool persisted = config::set_global(g);
    dmx::mark_global_dirty();
    if (!persisted) printf("warn=not_persisted\n");
    if (network_changed) {  // live: the box re-addresses itself now
        net::apply(g);
        printf("note=network_applied\n");
    }

    // Apply server states immediately (no reboot needed).
    if (strcmp(key, "web_enabled") == 0) {
        if (g.web_enabled)
            web::start();
        else
            web::stop();
    }
    if (strcmp(key, "sacn_enabled") == 0) {
        if (g.sacn_enabled)
            sacn::start();
        else
            sacn::stop();
    }
    if (strcmp(key, "osc_enabled") == 0) osc::run(g.osc_enabled);
    if (strcmp(key, "fpp_remote") == 0) {
        if (g.fpp_remote)
            fpp::start();
        else
            fpp::stop();
    }

    return ok();
}

// ── per-channel config ──────────────────────────────────────────────────────

void print_channel(size_t ch, const config::ChannelConfig& c) {
    printf("channel=%u\n", static_cast<unsigned>(ch));
    printf("protocol=%s\n", led::protocol_name(c.protocol));
    printf("order=%s\n", led::kColorOrderNames[static_cast<size_t>(c.color_order)]);
    printf("universe=%u\n", c.universe_start);
    printf("dmx_start=%u\n", c.dmx_start);
    printf("pixels=%u\n", c.pixel_count);  // what its fixtures add up to
    printf("clock_hz=%lu\n", static_cast<unsigned long>(c.clock_hz));
    printf("gamma_x10=%u\n", c.gamma_x10);
    // first dead LED (1-based):count, comma-separated; "-" = none
    const size_t ng = led::gap_count(c.gaps, led::kMaxPixelGaps);
    printf("gaps=");
    for (size_t k = 0; k < ng; ++k)
        printf("%s%u:%u", k ? "," : "", c.gaps[k].pos + 1u, static_cast<unsigned>(c.gaps[k].len));
    printf("%s\n", ng ? "" : "-");
    // What drives it from the network: pixel mapping (packing = its layout, from
    // universe / dmx_start) and fixture control (from fix_universe / fix_dmx).
    printf("pixel_map=%d\n", config::pixel_mapped(c) ? 1 : 0);
    printf("packing=%s\n", config::packing_id(config::pixel_layout(c)));
    printf("fixture_ctl=%d\n", config::fixture_controlled(c) ? 1 : 0);
    printf("fix_universe=%u\n", config::fix_universe(c));
    printf("fix_dmx=%u\n", config::fix_dmx_start(c));
    printf("universes=%u\n", static_cast<unsigned>(dmx::channel_universe_span(c)));
    // first LED (1-based):count, comma-separated; their settings: fix <n> all
    const size_t nf = config::fixture_count(c.fixtures, config::kMaxFixtures);
    printf("fixtures=");
    for (size_t k = 0; k < nf; ++k)
        printf("%s%u:%u", k ? "," : "", c.fixtures[k].pos + 1u, c.fixtures[k].len);
    printf("\n");
    // Fixture control — the patch sheet: universe.address+channels per fixture
    if (config::fixture_controlled(c)) {
        static dmx::FixtureAddress at[config::kMaxFixtures];  // off the console task's stack
        const size_t n = dmx::fixture_patch(c, at, config::kMaxFixtures);
        printf("patch=");
        for (size_t k = 0; k < n; ++k)
            printf("%s%u.%u+%u", k ? "," : "", at[k].universe, at[k].address, at[k].footprint);
        printf("\n");
    }
}

// "pos:len[,pos:len…]" (pos 1-based) or "-" → gaps; false on a malformed list.
bool parse_gaps(const char* arg, led::PixelGap out[led::kMaxPixelGaps]) {
    for (size_t k = 0; k < led::kMaxPixelGaps; ++k)
        out[k] = led::PixelGap{ 0, 0 };
    if (strcmp(arg, "-") == 0) return true;
    char buf[led::kMaxPixelGaps * 10 + 1];
    if (strlen(arg) >= sizeof(buf)) return false;
    copy_str(buf, sizeof(buf), arg);
    size_t n   = 0;
    char* save = nullptr;
    for (char* tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(nullptr, ",", &save)) {
        char* colon = strchr(tok, ':');
        if (!colon || n == led::kMaxPixelGaps) return false;
        *colon       = '\0';
        uint32_t pos = 0;
        uint32_t len = 0;
        if (!parse_u32_in(tok, 1, led::kMaxPixelsPerChannel, pos) ||
            !parse_u32_in(colon + 1, 1, led::kMaxPixelsPerChannel, len))
            return false;
        out[n++] = led::PixelGap{ static_cast<uint16_t>(pos - 1), static_cast<uint16_t>(len) };
    }
    return n > 0;
}

// "first:count,…" (first 1-based) → the fixture list, each with the settings of
// the one it replaces at its rank. False on an empty one, a malformed entry, a
// fixture past the wire's last LED or two fixtures sharing an LED.
bool parse_fixtures(const char* arg, config::Fixture out[config::kMaxFixtures]) {
    static config::Fixture parsed[config::kMaxFixtures];  // off the console task's stack
    static char buf[config::kMaxFixtures * 10];
    memset(parsed, 0, sizeof(parsed));
    size_t n = 0;
    if (strlen(arg) >= sizeof(buf)) return false;
    copy_str(buf, sizeof(buf), arg);
    char* save = nullptr;
    for (char* tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(nullptr, ",", &save)) {
        char* colon = strchr(tok, ':');
        if (!colon || n == config::kMaxFixtures) return false;
        *colon         = '\0';
        uint32_t first = 0, count = 0;
        if (!parse_u32_in(tok, 1, led::kMaxPixelsPerChannel, first) ||
            !parse_u32_in(colon + 1, 1, led::kMaxPixelsPerChannel, count) ||
            first + count - 1 > led::kMaxPixelsPerChannel)
            return false;
        parsed[n] = out[n].len ? config::moved_fixture(out[n], first - 1, count)
                               : config::make_fixture(static_cast<uint16_t>(first - 1),
                                                      static_cast<uint16_t>(count));
        ++n;
    }
    for (size_t a = 0; a < n; ++a)
        for (size_t b = a + 1; b < n; ++b)
            if (parsed[a].pos < parsed[b].pos + parsed[b].len &&
                parsed[b].pos < parsed[a].pos + parsed[a].len)
                return false;
    if (n == 0) return false;
    memcpy(out, parsed, sizeof(parsed));
    return true;
}

// Stores an output that a command changed, and writes in its bars what they keep.
int commit_channel(size_t ch, const config::ChannelConfig& c) {
    if (const char* why = config::refuse_fixtures(ch, c)) return err(why);
    const bool persisted = config::set_channel(ch, c);
    dmx::mark_channel_dirty(ch);
    if (!persisted) printf("warn=not_persisted\n");
    if (const char* why = shield::write_bars(ch, c)) printf("warn=white_led:%s\n", why);
    return ok();
}

int cmd_ch(int argc, char** argv) {
    if (argc != 2 && argc != 4) return err("usage: ch <n> [<key> <value>]");
    uint32_t ch = 0;
    if (!parse_u32_in(argv[1], 0, config::kNumChannels - 1, ch)) return err("channel: 0..7");

    if (argc == 2) {
        print_channel(ch, config::get_channel(ch));
        return ok();
    }

    config::ChannelConfig c = config::get_channel(ch);
    const char* key         = argv[2];
    const char* val         = argv[3];
    uint32_t u              = 0;

    if (strcmp(key, "protocol") == 0) {
        const bool v2 = config::shield_v2();
        int p         = led::protocol_from_name(val, v2);
        if (p < 0 && parse_u32_in(val, 0, static_cast<uint32_t>(led::Protocol::COUNT) - 1, u) &&
            led::offered(static_cast<led::Protocol>(u), v2))
            p = static_cast<int>(u);
        if (p < 0)
            return err(v2 ? "protocol: Off|WS2815|WS2812B|WS2811|SK6812|WS2814|APA102|SK9822|"
                            "LPD8806|DMX512|RibBit or its number"
                          : "protocol: Off|WS2815|WS2812B|WS2811|SK6812|WS2814|APA102|SK9822|"
                            "LPD8806 or 0..8");
        c.protocol = static_cast<led::Protocol>(p);
    } else if (strcmp(key, "order") == 0) {
        const int o = lookup_name(led::kColorOrderNames,
                                  static_cast<size_t>(led::ColorOrder::COUNT), val);
        if (o < 0) return err("order: RGB..BGR, RGBW..BGRW, WRGB..WBGR or 0..17");
        const auto order = static_cast<led::ColorOrder>(o);
        if (led::order_has_white(order) && led::has_leds(c.protocol) && !led::is_rgbw(c.protocol))
            return err("order: a W order needs an RGBW protocol (SK6812, WS2814)");
        c.color_order = order;
    } else if (strcmp(key, "universe") == 0) {
        if (!parse_u32_in(val, 0, 32767, u)) return err("universe: 0..32767");
        c.universe_start = static_cast<uint16_t>(u);
    } else if (strcmp(key, "dmx_start") == 0) {
        if (!parse_u32_in(val, 1, 512, u)) return err("dmx_start: 1..512");
        c.dmx_start = static_cast<uint16_t>(u);
    } else if (strcmp(key, "pixels") == 0) {
        return err("pixels: read-only, what the fixtures add up to (ch <n> fixtures 1:<count>)");
    } else if (strcmp(key, "gamma_x10") == 0) {
        if (!parse_u32_in(val, 10, 40, u)) return err("gamma_x10: 10 (linear)..40");
        c.gamma_x10 = static_cast<uint8_t>(u);
    } else if (strcmp(key, "clock_hz") == 0) {
        if (!parse_u32_in(val, led::kMinClockHz, led::kMaxClockHz, u))
            return err("clock_hz: 500000..8000000");
        c.clock_hz = u;
    } else if (strcmp(key, "gaps") == 0) {
        if (!parse_gaps(val, c.gaps))
            return err("gaps: pos:len[,pos:len...] (pos 1-based, max 8) or -");
    } else if (strcmp(key, "packing") == 0) {
        const int p = config::packing_from_id(val);
        if (p < 0) return err("packing: continuous|whole|fixture|colour");
        config::set_pixel_layout(c, static_cast<uint8_t>(p));
    } else if (strcmp(key, "pixel_map") == 0 || strcmp(key, "fixture_ctl") == 0) {
        if (!parse_u32_in(val, 0, 1, u)) return err("pixel_map, fixture_ctl: 0|1");
        if (key[0] == 'p')
            config::set_dmx_modes(c, u != 0, config::fixture_controlled(c));
        else
            config::set_dmx_modes(c, config::pixel_mapped(c), u != 0);
    } else if (strcmp(key, "fix_universe") == 0) {
        if (!parse_u32_in(val, 0, 32767, u)) return err("fix_universe: 0..32767");
        config::set_fix_address(c, static_cast<uint16_t>(u), config::fix_dmx_start(c));
    } else if (strcmp(key, "fix_dmx") == 0) {
        if (!parse_u32_in(val, 1, 512, u)) return err("fix_dmx: 1..512");
        config::set_fix_address(c, config::fix_universe(c), static_cast<uint16_t>(u));
    } else if (strcmp(key, "fixtures") == 0) {
        if (!parse_fixtures(val, c.fixtures))
            return err("fixtures: first:count,... (first 1-based; 1 to 32 of them, no overlap)");
    } else {
        return err("unknown key (protocol order universe dmx_start clock_hz gamma_x10 gaps "
                   "packing fixtures pixel_map fixture_ctl fix_universe fix_dmx)");
    }
    return commit_channel(ch, c);
}

// fix <ch> <n|all> [<key> <value>] — the settings of a fixture (n from 1), of all
int cmd_fix(int argc, char** argv) {
    const char* usage = "usage: fix <ch> <n|all> [<key> <value>]";
    if (argc != 3 && argc != 5) return err(usage);
    uint32_t ch = 0, n = 0, u = 0;
    if (!parse_u32_in(argv[1], 0, config::kNumChannels - 1, ch)) return err("channel: 0..7");
    config::ChannelConfig c = config::get_channel(ch);
    const size_t count      = config::fixture_count(c.fixtures, config::kMaxFixtures);
    const bool all          = strcmp(argv[2], "all") == 0;
    if (!all && !parse_u32_in(argv[2], 1, static_cast<uint32_t>(count), n))
        return err("fixture: from 1, or all");
    const size_t from = all ? 0 : n - 1, to = all ? count : n;

    if (argc == 3) {
        for (size_t k = from; k < to; ++k) {
            const config::Fixture& f = c.fixtures[k];
            printf("f%u first=%u count=%u reversed=%d brightness=%u wb=%02x%02x%02x grouping=%u "
                   "white=%s profile=%u\n",
                   static_cast<unsigned>(k + 1), f.pos + 1u, f.len, f.reversed ? 1 : 0,
                   f.brightness, f.wb[0], f.wb[1], f.wb[2], f.grouping,
                   config::has_white_led(c, config::get_line(ch), k)
                       ? config::white_mode_id(f.white)
                       : "-",
                   f.profile);
        }
        return ok();
    }

    const char* key = argv[3];
    const char* val = argv[4];
    config::Fixture to_set{};
    bool config::Fixture::* flag    = nullptr;
    uint8_t config::Fixture::* byte = nullptr;
    if (strcmp(key, "reversed") == 0) {
        if (!parse_bool(val, to_set.reversed)) return err("reversed: 0|1");
        flag = &config::Fixture::reversed;
    } else if (strcmp(key, "brightness") == 0) {
        if (!parse_u32_in(val, 0, 255, u)) return err("brightness: 0..255");
        byte = &config::Fixture::brightness;
    } else if (strcmp(key, "grouping") == 0) {
        if (!parse_u32_in(val, 1, config::kMaxGrouping, u)) return err("grouping: 1..8");
        byte = &config::Fixture::grouping;
    } else if (strcmp(key, "profile") == 0) {
        if (!parse_u32_in(val, 0, config::kMaxProfiles - 1, u)) return err("profile: 0..7");
        byte = &config::Fixture::profile;
    } else if (strcmp(key, "white") == 0) {
        const int m = config::white_mode_from_id(val);
        if (m < 0) return err("white: substitute|off|add");
        u    = static_cast<uint32_t>(m);
        byte = &config::Fixture::white;
    } else if (strcmp(key, "wb") == 0) {
        if (parse_hex(val, to_set.wb, 3) != 3) return err("wb: rrggbb (ffffff = full)");
    } else {
        return err("unknown key (reversed brightness wb grouping white profile)");
    }
    for (size_t k = from; k < to; ++k) {
        config::Fixture& f = c.fixtures[k];
        if (flag)
            f.*flag = to_set.*flag;
        else if (byte)
            f.*byte = static_cast<uint8_t>(u);
        else
            memcpy(f.wb, to_set.wb, sizeof(f.wb));
    }
    return commit_channel(ch, c);
}

// autopatch <base> [compact] [continuous|whole|fixture|colour] [fix <universe>]
int cmd_autopatch(int argc, char** argv) {
    const char* usage = "usage: autopatch <base_universe> [compact] "
                        "[continuous|whole|fixture|colour] [fix <universe>]";
    if (argc < 2 || argc > 6) return err(usage);
    uint32_t base = 0;
    if (!parse_u32_in(argv[1], 0, 32767, base)) return err("base_universe: 0..32767");
    dmx::AutoPatch o;
    o.base = static_cast<uint16_t>(base);
    for (int i = 2; i < argc; ++i) {
        const int p = config::packing_from_id(argv[i]);
        uint32_t fb = 0;
        if (strcmp(argv[i], "compact") == 0)
            o.compact = true;
        else if (strcmp(argv[i], "fix") == 0 && i + 1 < argc &&
                 parse_u32_in(argv[i + 1], 0, 32767, fb))
            o.fix_base = static_cast<int32_t>(fb), ++i;  // where the fixtures' block starts
        else if (p >= 0)
            o.packing = static_cast<int8_t>(p);
        else
            return err(usage);
    }

    uint16_t next        = 0;
    size_t universes     = 0;
    const bool persisted = dmx::auto_patch(o, &next, &universes);
    for (size_t i = 0; i < config::kNumChannels; ++i) {
        const auto& c = config::get_channel(i);
        printf("ch%u=universe %u dmx %u %s", static_cast<unsigned>(i),
               static_cast<unsigned>(c.universe_start), static_cast<unsigned>(c.dmx_start),
               led::has_leds(c.protocol) && config::pixel_mapped(c)
                   ? config::packing_id(config::pixel_layout(c))
                   : "-");
        if (led::has_leds(c.protocol) && config::fixture_controlled(c))
            printf(" fixtures %u.%u", config::fix_universe(c), config::fix_dmx_start(c));
        printf("\n");
    }
    printf("next_free=%u\n", static_cast<unsigned>(next));
    printf("universes=%u/%u\n", static_cast<unsigned>(universes),
           static_cast<unsigned>(dmx::kNumUniverses));
    if (universes > dmx::kNumUniverses) printf("warn=pool_full\n");
    if (!persisted) printf("warn=not_persisted\n");
    return ok();
}

// overlaps — the ranges of the patch that share DMX channels, as the box
// computes them: "overlap=ch0 pixels,ch1 fixtures,U3.1+170" per pair (the
// first shared channel and how many they share).
void print_patch_owner(uint8_t owner) {
    if (owner >= dmx::kPatchControl)
        printf("control");
    else
        printf("ch%u %s", static_cast<unsigned>(owner % config::kNumChannels),
               owner < config::kNumChannels ? "pixels" : "fixtures");
}

int cmd_overlaps(int argc, char**) {
    if (argc != 1) return err("usage: overlaps");
    static dmx::PatchClash clashes[dmx::kMaxPatchClashes];  // off the console task's stack
    const size_t n = dmx::patch_clashes(clashes, dmx::kMaxPatchClashes);
    printf("overlaps=%u\n", static_cast<unsigned>(n));
    for (size_t i = 0; i < n; ++i) {
        printf("overlap=");
        print_patch_owner(clashes[i].a);
        printf(",");
        print_patch_owner(clashes[i].b);
        printf(",U%u.%u+%u\n", clashes[i].universe, clashes[i].address, clashes[i].channels);
    }
    return ok();
}

// ── DMX injection & buffer readback ─────────────────────────────────────────

int cmd_dmxw(int argc, char** argv) {
    if (argc != 4) return err("usage: dmxw <universe> <start_slot> <hexbytes>");
    uint32_t uni = 0, start = 0;
    if (!parse_u32_in(argv[1], 0, 32767, uni)) return err("universe: 0..32767");
    if (!parse_u32_in(argv[2], 1, dmx::kUniverseSize, start)) return err("start_slot: 1..512");

    uint8_t buf[dmx::kUniverseSize];
    const size_t len = parse_hex(argv[3], buf, sizeof(buf));
    if (len == 0) return err("hexbytes: even-length hex string, max 1024 chars");
    if (start - 1 + len > dmx::kUniverseSize) return err("write overflows universe");

    if (!dmx::inject_universe(static_cast<uint16_t>(uni), start - 1, buf, len)) {
        return err("universe not mapped to any channel (check ch <n> universe)");
    }
    printf("written=%u\n", static_cast<unsigned>(len));
    return ok();
}

int cmd_dmxr(int argc, char** argv) {
    if (argc != 2 && argc != 4) return err("usage: dmxr <universe> [<start_slot> <len>]");
    uint32_t uni = 0, start = 1, len = dmx::kUniverseSize;
    if (!parse_u32_in(argv[1], 0, 32767, uni)) return err("universe: 0..32767");
    if (argc == 4) {
        if (!parse_u32_in(argv[2], 1, dmx::kUniverseSize, start)) return err("start_slot: 1..512");
        if (!parse_u32_in(argv[3], 1, dmx::kUniverseSize, len)) return err("len: 1..512");
    }
    if (start - 1 + len > dmx::kUniverseSize) return err("read overflows universe");

    const uint8_t* front = dmx::universe_front_buffer_for(static_cast<uint16_t>(uni));
    if (!front) return err("universe not mapped to any channel");
    print_hex_line("data", front + start - 1, len);
    return ok();
}

int cmd_pixr(int argc, char** argv) {
    if (argc != 2 && argc != 4) return err("usage: pixr <ch> [<start_byte> <len>]");
    uint32_t ch = 0;
    if (!parse_u32_in(argv[1], 0, config::kNumChannels - 1, ch)) return err("channel: 0..7");

    const auto& c     = config::get_channel(ch);
    const size_t used = c.pixel_count * led::bytes_per_pixel(c.protocol);
    uint32_t start = 0, len = used;
    if (argc == 4) {
        if (!parse_u32(argv[2], start)) return err("start_byte: number");
        if (!parse_u32(argv[3], len)) return err("len: number");
    }
    if (used == 0) return err("channel is Off");
    if (start + len > used) return err("read past decoded region");

    const uint8_t* front = dmx::pixel_front_buffer(ch);
    if (!front) return err("pixel buffer unavailable");
    printf("bytes_used=%u\n", static_cast<unsigned>(used));
    print_hex_line("data", front + start, len);
    return ok();
}

// ── calibration / logs / lifecycle ──────────────────────────────────────────

int cmd_cal(int argc, char** argv) {
    if (argc == 1) {
        printf("cal=%d\n", static_cast<int>(output::get_calibration_mode()));
        return ok();
    }
    if (argc != 2) return err("usage: cal [-1|0|1|2|3]");
    char* end    = nullptr;
    const long v = strtol(argv[1], &end, 10);
    if (end == argv[1] || *end != '\0' || v < -1 || v > 3) return err("mode: -1..3");
    output::set_calibration_mode(static_cast<int8_t>(v));
    printf("cal=%d\n", static_cast<int>(v));
    return ok();
}

int cmd_loglevel(int argc, char** argv) {
    if (argc != 2) return err("usage: loglevel <none|error|warn|info|debug|verbose>");
    esp_log_level_t lvl;
    if (strcmp(argv[1], "none") == 0)
        lvl = ESP_LOG_NONE;
    else if (strcmp(argv[1], "error") == 0)
        lvl = ESP_LOG_ERROR;
    else if (strcmp(argv[1], "warn") == 0)
        lvl = ESP_LOG_WARN;
    else if (strcmp(argv[1], "info") == 0)
        lvl = ESP_LOG_INFO;
    else if (strcmp(argv[1], "debug") == 0)
        lvl = ESP_LOG_DEBUG;
    else if (strcmp(argv[1], "verbose") == 0)
        lvl = ESP_LOG_VERBOSE;
    else
        return err("level: none|error|warn|info|debug|verbose");
    esp_log_level_set("*", lvl);
    printf("loglevel=%s\n", argv[1]);
    return ok();
}

int cmd_factory_reset(int, char**) {
    config::reset_to_defaults();
    dmx::mark_global_dirty();
    for (size_t ch = 0; ch < config::kNumChannels; ++ch)
        dmx::mark_channel_dirty(ch);
    // The defaults turn the opt-in services off and the box back on DHCP:
    // follow them now rather than at the next reboot.
    sacn::stop();
    osc::stop();
    fpp::stop();
    web::stop();
    net::apply(config::get_global());
    printf("note=network_applied\n");
    return ok();
}

int cmd_reboot(int, char**) {
    printf("OK\n");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
    return 0;
}

// Deliberate panic so the flash-coredump path can be exercised end to end
// (UART-only: physical access is the trust boundary, same as web_password).
int cmd_crash(int argc, char** argv) {
    if (argc != 2 || strcmp(argv[1], "confirm") != 0)
        return err("usage: crash confirm — abort() to test the coredump");
    printf("OK\n");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(100));
    abort();
}

// ── channel identify ────────────────────────────────────────────────────────

int cmd_audio(int argc, char** argv) {
    if (argc == 2 && strcmp(argv[1], "regs") == 0)  // in the log: the codec, the bus errors
        return audio::dump_regs() ? ok() : err("no speaker");
    if (argc == 2 && strcmp(argv[1], "test") == 0)
        return audio::start_test() ? ok() : err("no sound: no speaker, volume off, or busy");
    uint32_t hz = 0, ms = 500;
    if (argc >= 3 && argc <= 4 && strcmp(argv[1], "tone") == 0 &&
        parse_u32_in(argv[2], 20, 8000, hz) && (argc == 3 || parse_u32_in(argv[3], 10, 5000, ms)))
        return audio::play_tone(static_cast<uint16_t>(hz), static_cast<uint16_t>(ms))
                 ? ok()
                 : err("no sound: no speaker, volume off, or busy");
    return err("usage: audio test | audio tone <20..8000 Hz> [10..5000 ms] | audio regs");
}

int cmd_identify(int argc, char** argv) {
    if (argc == 2 && strcmp(argv[1], "stop") == 0) {
        dmx::identify_stop();
        return ok();
    }
    uint32_t blinks = dmx::kIdentifyBlinks;
    if (argc == 3 && !parse_u32_in(argv[2], 1, 60, blinks)) return err("blinks: 1..60");
    if (argc >= 2 && argc <= 3 &&
        strcmp(argv[1], "all") == 0) {  // every configured output, in turn
        const uint8_t mask = dmx::identify_configured_outputs();
        dmx::identify_outputs(mask, static_cast<uint8_t>(blinks));
        printf("identify=0x%02x x%u\n", mask, static_cast<unsigned>(blinks));
        return ok();
    }
    uint32_t ch = 0;
    if (argc < 2 || argc > 3 || !parse_u32_in(argv[1], 0, config::kNumChannels - 1, ch))
        return err("usage: identify <ch 0..7>|all [blinks] | identify stop");
    dmx::identify_start(ch, static_cast<uint8_t>(blinks));
    printf("identify=ch%u x%u\n", static_cast<unsigned>(ch), static_cast<unsigned>(blinks));
    return ok();
}

// ── effect bank ─────────────────────────────────────────────────────────────

const char* const kSceneFxNames[] = { "solid",   "chase", "rainbow", "blobs", "gradient", "fade",
                                      "twinkle", "fire",  "scanner", "wave",  "stripes" };
static_assert(sizeof(kSceneFxNames) / sizeof(kSceneFxNames[0]) == config::kSceneFxCount,
              "one console name per generator");

// "rrggbb[,rrggbb…]" → up to kSceneColorsMax colours; returns the count, 0 on error.
size_t parse_scene_colors(const char* arg, uint8_t out[][3]) {
    char buf[config::kSceneColorsMax * 7 + 1];
    copy_str(buf, sizeof(buf), arg);
    if (strlen(arg) >= sizeof(buf)) return 0;
    size_t n   = 0;
    char* save = nullptr;
    for (char* tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(nullptr, ",", &save)) {
        if (n == config::kSceneColorsMax || parse_hex(tok, out[n], 3) != 3) return 0;
        ++n;
    }
    return n;
}

void print_colors(const uint8_t (*rgb)[3], size_t n) {
    for (size_t k = 0; k < n; ++k)
        printf("%s%02x%02x%02x", k ? "," : "", rgb[k][0], rgb[k][1], rgb[k][2]);
}

bool parse_effect_index(const char* s, uint32_t& out) {
    return config::num_effects() > 0 && parse_u32_in(s, 0, config::num_effects() - 1, out);
}

// The same, or `steady`: the colours alone.
// What stands for an effect, next to those of the bank.
const char* look_word(int effect) {
    return effect == config::kSteadyEffect ? "steady"
         : effect == config::kSameEffect   ? "same"
         : effect == config::kBlackEffect  ? "black"
                                           : nullptr;
}
bool parse_look_effect(const char* s, uint32_t& out) {
    for (const uint8_t e : { config::kSteadyEffect, config::kSameEffect, config::kBlackEffect })
        if (strcmp(s, look_word(e)) == 0) {
            out = e;
            return true;
        }
    return parse_effect_index(s, out);
}

bool parse_palette_index(const char* s, uint32_t& out) {
    return config::num_palettes() > 0 && parse_u32_in(s, 0, config::num_palettes() - 1, out);
}

int cmd_fx(int argc, char** argv) {
    if (argc == 1) {
        for (size_t i = 0; i < config::num_effects(); ++i) {
            const auto& e = config::get_effect(i);
            printf("fx%u name=%s generator=%s color=", static_cast<unsigned>(i), e.name,
                   kSceneFxNames[e.generator < config::kSceneFxCount ? e.generator : 0]);
            print_colors(e.colors, config::effect_num_colors(e));
            // phaser: wave,rate,spread,width,low[,reverse]
            // matricks: block,groups,wings
            // envelope: attack,decay (of a PWM phaser)
            printf(" speed=%u param=%u phaser=%s,%u,%u,%u,%u%s invert=%d matricks=%u,%u,%u "
                   "used=%d envelope=%u,%u\n",
                   e.speed, e.param, config::phaser_wave_id(e.ph_wave), e.ph_rate, e.ph_spread,
                   e.ph_width, e.ph_low, (e.flags & config::kEffectPhaserReverse) ? ",reverse" : "",
                   (e.flags & config::kEffectDimmerInvert) != 0, e.block, e.groups, e.wings,
                   config::effect_in_use(i), e.ph_attack, e.ph_decay);
        }
        return ok();
    }

    uint32_t n = 0;
    if (strcmp(argv[1], "name") == 0) {
        if (argc != 4 || !parse_effect_index(argv[2], n))
            return err("usage: fx name <index> <text>");
        config::ScopedLock lock;
        auto e = config::get_effect(n);
        copy_str(e.name, sizeof(e.name), argv[3]);
        if (!config::set_effect(n, e)) printf("warn=not_persisted\n");
        return ok();
    }
    if (strcmp(argv[1], "set") == 0) {
        // fx set <n> <generator> <rrggbb[,rrggbb…]> <speed> <param>
        if (argc != 7)
            return err("usage: fx set <n> <generator> <rrggbb[,rrggbb...]> "
                       "<speed 0..255> <param 0..255>");
        if (!parse_effect_index(argv[2], n)) return err("fx: an existing index");
        const int gen = lookup_name(kSceneFxNames, config::kSceneFxCount, argv[3]);
        if (gen < 0)
            return err("generator: solid|chase|rainbow|blobs|gradient|fade|twinkle|fire|scanner|"
                       "wave|stripes or 0..10");
        uint8_t cols[config::kSceneColorsMax][3] = {};
        const size_t ncols                       = parse_scene_colors(argv[4], cols);
        if (ncols == 0) return err("colors: rrggbb[,rrggbb...] (1..4)");
        uint32_t speed = 0, param = 0;
        if (!parse_u32_in(argv[5], 0, 255, speed)) return err("speed: 0..255");
        if (!parse_u32_in(argv[6], 0, 255, param)) return err("param: 0..255");
        config::ScopedLock lock;
        auto e      = config::get_effect(n);
        e.generator = static_cast<uint8_t>(gen);
        memcpy(e.colors, cols, sizeof(e.colors));
        e.num_colors = static_cast<uint8_t>(ncols);
        e.speed      = static_cast<uint8_t>(speed);
        e.param      = static_cast<uint8_t>(param);
        if (!config::set_effect(n, e)) printf("warn=not_persisted\n");
        return ok();
    }
    if (strcmp(argv[1], "phaser") == 0) {
        // fx phaser <n> <wave> [<rate> <spread> [<width> <low> [reverse|forward]]] — the
        // dimmer phaser; what is left out keeps its value.
        if (argc < 4 || argc == 5 || argc == 7 || argc > 9 || !parse_effect_index(argv[2], n))
            return err("usage: fx phaser <n> <wave> [<rate> <spread> [<width> <low> "
                       "[reverse|forward]]]");
        const int wave = config::phaser_wave_from_id(argv[3]);
        if (wave < 0) return err("wave: none|sin|cos|ramp_up|ramp_down|triangle|pwm|bump");
        uint32_t v[4] = {};
        for (int k = 4; k < argc && k < 8; ++k)
            if (!parse_u32_in(argv[k], 0, 255, v[k - 4]))
                return err("rate, spread, width, low: 0..255");
        const bool reverse = argc == 9 && strcmp(argv[8], "reverse") == 0;
        if (argc == 9 && !reverse && strcmp(argv[8], "forward") != 0)
            return err("direction: reverse|forward");
        config::ScopedLock lock;
        auto e    = config::get_effect(n);
        e.ph_wave = static_cast<uint8_t>(wave);
        if (argc >= 6) {
            e.ph_rate   = static_cast<uint8_t>(v[0]);
            e.ph_spread = static_cast<uint8_t>(v[1]);
        }
        if (argc >= 8) {
            e.ph_width = static_cast<uint8_t>(v[2]);
            e.ph_low   = static_cast<uint8_t>(v[3]);
        }
        if (argc == 9)
            e.flags = static_cast<uint8_t>(reverse ? e.flags | config::kEffectPhaserReverse
                                                   : e.flags & ~config::kEffectPhaserReverse);
        if (!config::set_effect(n, e)) printf("warn=not_persisted\n");
        return ok();
    }
    if (strcmp(argv[1], "envelope") == 0) {
        // fx envelope <n> <attack> <decay> — a PWM phaser's fade in and out, each a
        // share of its lit part (0..255; 0 = a hard edge).
        uint32_t a = 0, d = 0;
        if (argc != 5 || !parse_effect_index(argv[2], n))
            return err("usage: fx envelope <n> <attack> <decay>");
        if (!parse_u32_in(argv[3], 0, 255, a) || !parse_u32_in(argv[4], 0, 255, d))
            return err("attack, decay: 0..255");
        config::ScopedLock lock;
        auto e      = config::get_effect(n);
        e.ph_attack = static_cast<uint8_t>(a);
        e.ph_decay  = static_cast<uint8_t>(d);
        if (!config::set_effect(n, e)) printf("warn=not_persisted\n");
        return ok();
    }
    if (strcmp(argv[1], "matricks") == 0) {
        // fx matricks <n> <block> <groups> <wings> — on the pixels of the run; 0 = off
        uint32_t v[3] = {};
        if (argc != 6 || !parse_effect_index(argv[2], n))
            return err("usage: fx matricks <n> <block> <groups> <wings>");
        for (int k = 0; k < 3; ++k)
            if (!parse_u32_in(argv[3 + k], 0, 255, v[k]))
                return err("block, groups, wings: 0..255 (0 = off)");
        config::ScopedLock lock;
        auto e   = config::get_effect(n);
        e.block  = static_cast<uint8_t>(v[0]);
        e.groups = static_cast<uint8_t>(v[1]);
        e.wings  = static_cast<uint8_t>(v[2]);
        if (!config::set_effect(n, e)) printf("warn=not_persisted\n");
        return ok();
    }
    if (strcmp(argv[1], "invert") == 0) {
        // fx invert <n> 0|1 — the intensity negative of the whole effect
        bool on = false;
        if (argc != 4 || !parse_effect_index(argv[2], n) || !parse_bool(argv[3], on))
            return err("usage: fx invert <n> 0|1");
        config::ScopedLock lock;
        auto e  = config::get_effect(n);
        e.flags = static_cast<uint8_t>(on ? e.flags | config::kEffectDimmerInvert
                                          : e.flags & ~config::kEffectDimmerInvert);
        if (!config::set_effect(n, e)) printf("warn=not_persisted\n");
        return ok();
    }
    if (strcmp(argv[1], "add") == 0) {
        // fx add [name] — a solid white effect, appended.
        config::Effect e{};
        copy_str(e.name, sizeof(e.name), argc >= 3 ? argv[2] : "New effect");
        e.num_colors = 1;
        memset(e.colors[0], 255, 3);
        const int idx = config::add_effect(e);
        if (idx < 0) return err("effect bank full (31)");
        printf("index=%d\n", idx);
        return ok();
    }
    if (strcmp(argv[1], "del") == 0) {
        if (argc != 3 || !parse_effect_index(argv[2], n)) return err("usage: fx del <index>");
        if (!config::delete_effect(n)) return err("effect in use by a scene");
        dmx::effect_list_edited(config::SceneEdit::Delete, n);
        return ok();
    }
    if (strcmp(argv[1], "move") == 0) {
        uint32_t to = 0;
        if (argc != 4 || !parse_effect_index(argv[2], n) || !parse_effect_index(argv[3], to))
            return err("usage: fx move <from> <to>");
        config::move_effect(n, to);
        dmx::effect_list_edited(config::SceneEdit::Move, n, to);
        return ok();
    }
    return err("usage: fx [name <n> <text> | set <n> ... | phaser <n> ... | invert <n> 0|1 | "
               "matricks <n> <block> <groups> <wings> | add [name] | del <n> | move <from> <to>]");
}

// ── palette bank ────────────────────────────────────────────────────────────

int cmd_palette(int argc, char** argv) {
    if (argc == 1) {
        for (size_t i = 0; i < config::num_palettes(); ++i) {
            const auto& p = config::get_palette(i);
            printf("palette%u name=%s color=", static_cast<unsigned>(i), p.name);
            print_colors(p.colors, config::palette_num_colors(p));
            printf(" used=%d\n", config::palette_in_use(i));
        }
        return ok();
    }
    uint32_t n = 0, to = 0;
    if (strcmp(argv[1], "set") == 0) {
        // palette set <n> <rrggbb[,rrggbb…]>
        if (argc != 4 || !parse_palette_index(argv[2], n))
            return err("usage: palette set <index> <rrggbb[,rrggbb...]>");
        uint8_t cols[config::kSceneColorsMax][3] = {};
        const size_t ncols                       = parse_scene_colors(argv[3], cols);
        if (ncols == 0) return err("colors: rrggbb[,rrggbb...] (1..4)");
        config::ScopedLock lock;
        auto p = config::get_palette(n);
        memcpy(p.colors, cols, sizeof(p.colors));
        p.num_colors = static_cast<uint8_t>(ncols);
        if (!config::set_palette(n, p)) printf("warn=not_persisted\n");
        return ok();
    }
    if (strcmp(argv[1], "name") == 0) {
        if (argc != 4 || !parse_palette_index(argv[2], n))
            return err("usage: palette name <index> <text>");
        config::ScopedLock lock;
        auto p = config::get_palette(n);
        copy_str(p.name, sizeof(p.name), argv[3]);
        if (!config::set_palette(n, p)) printf("warn=not_persisted\n");
        return ok();
    }
    if (strcmp(argv[1], "add") == 0) {
        // palette add [name] — one white, appended.
        config::Palette p{};
        copy_str(p.name, sizeof(p.name), argc >= 3 ? argv[2] : "New palette");
        p.num_colors = 1;
        memset(p.colors[0], 255, 3);
        const int idx = config::add_palette(p);
        if (idx < 0) return err("palette bank full (31)");
        printf("index=%d\n", idx);
        return ok();
    }
    if (strcmp(argv[1], "del") == 0) {
        if (argc != 3 || !parse_palette_index(argv[2], n)) return err("usage: palette del <index>");
        if (!config::delete_palette(n)) return err("palette in use by a scene");
        dmx::palette_list_edited(config::SceneEdit::Delete, n);
        return ok();
    }
    if (strcmp(argv[1], "move") == 0) {
        if (argc != 4 || !parse_palette_index(argv[2], n) || !parse_palette_index(argv[3], to))
            return err("usage: palette move <from> <to>");
        config::move_palette(n, to);
        dmx::palette_list_edited(config::SceneEdit::Move, n, to);
        return ok();
    }
    return err("usage: palette [set <n> <rrggbb,...> | name <n> <text> | add [name] | del <n> | "
               "move <from> <to>]");
}

// ── standalone scenes ───────────────────────────────────────────────────────

bool parse_scene_index(const char* s, uint32_t& out) {
    return config::num_scenes() > 0 && parse_u32_in(s, 0, config::num_scenes() - 1, out);
}

// `all`, everything for itself, or `g<n>`, one fixture group → its row.
bool parse_row(const char* s, uint8_t& row) {
    uint32_t g = 0;
    if (strcmp(s, "all") == 0) {
        row = config::kRowEverything;
        return true;
    }
    if (s[0] != 'g' || !parse_u32_in(s + 1, 0, config::kMaxGroups - 1, g)) return false;
    row = config::row_of_group(static_cast<int>(g));
    return true;
}

// Trailing `[all|g<n>] [layer=<0..3>]`; everywhere when absent.
bool parse_targets(int argc, char** argv, int at, dmx::Targets& on) {
    for (bool placed = false; at < argc; ++at) {
        uint32_t l  = 0;
        uint8_t row = 0;
        if (strncmp(argv[at], "layer=", 6) == 0) {
            if (on.layer >= 0 || !parse_u32_in(argv[at] + 6, 0, config::kLayers - 1, l))
                return false;
            on.layer = static_cast<int8_t>(l);
        } else if (!placed && parse_row(argv[at], row)) {
            placed  = true;
            on.rows = 1u << row;
        } else {
            return false;
        }
    }
    return true;
}

const char* row_name(size_t row, char (&buf)[8]) {
    if (row == config::kRowEverything) return "all";
    snprintf(buf, sizeof(buf), "g%d", config::group_of_row(static_cast<uint8_t>(row)));
    return buf;
}

int cmd_scene(int argc, char** argv) {
    char where[8];
    if (argc == 1) {
        printf("active=%d\n", dmx::active_scene());
        printf("plays=");  // <layer>:<all|g<n>>:<scene>, -2 = a live look (`show look`)
        const char* sep = "";
        for (size_t l = 0; l < config::kLayers; ++l)
            for (size_t r = 0; r < config::kRows; ++r)
                if (const int s = dmx::place_view(l, r).scene; s != -1) {
                    printf("%s%u:%s:%d", sep, static_cast<unsigned>(l), row_name(r, where), s);
                    sep = ",";
                }
        printf("\n");
        for (size_t i = 0; i < config::num_scenes(); ++i) {
            const auto& sc = config::get_scene(i);
            // parts: <all|g<group>>:<effect>:<fixture mode>[:rev][:layer=<layer>]
            // [:pal=<palette>][:across=<shape>:turn=<degrees>:x=<x>:y=<y>[:phaser_only]],
            // comma-separated; the effect `steady` = the colours alone, `same` = that of
            // everything, `black` = none. layers: <blend>:<level 0..255>, to the last one
            // it plays on.
            printf("scene%u name=%s layers=", static_cast<unsigned>(i), sc.name);
            sep = "";
            for (size_t l = 0; l < config::kLayers; ++l)
                if (config::scene_rows(sc, static_cast<int>(l))) {
                    printf("%s%u:%s:%u", sep, static_cast<unsigned>(l),
                           config::blend_id(sc.layers[l].blend), 255u - sc.layers[l].dim);
                    sep = ",";
                }
            printf(" parts=");
            for (size_t k = 0; k < sc.num_parts; ++k) {
                const auto& p = sc.parts[k];
                printf("%s%s", k ? "," : "", row_name(p.row, where));
                if (const char* word = look_word(p.effect))
                    printf(":%s", word);
                else
                    printf(":%u", p.effect);
                printf(":%s%s", config::fixture_mode_id(config::scene_mode_of(p.fixture_mode)),
                       config::scene_reverse_of(p.fixture_mode) ? ":rev" : "");
                if (const int l = config::part_layer(p)) printf(":layer=%d", l);
                if (config::part_palette(p) >= 0) printf(":pal=%d", config::part_palette(p));
                if (const uint8_t shape = config::across_shape(p.across))
                    printf(":across=%s:turn=%d:x=%u:y=%u%s", config::across_id(shape),
                           config::across_turn(p.across), config::across_x(p.across),
                           config::across_y(p.across),
                           config::across_phaser_only(p.across) ? ":phaser_only" : "");
            }
            printf("\n");
        }
        return ok();
    }

    uint32_t n = 0;
    if (strcmp(argv[1], "play") == 0) {
        // scene play <n> [all|g<group>] [layer=<0..3>] — where its parts go, or there
        dmx::Targets on;
        if (argc < 3 || !parse_scene_index(argv[2], n) || !parse_targets(argc, argv, 3, on) ||
            on.groups() >> config::get_groups().count)
            return err("usage: scene play <index> [all|g<group>] [layer=<0..3>]");
        dmx::scene_start_at(static_cast<uint8_t>(n), on);
        printf("active=%u\n", static_cast<unsigned>(n));
        return ok();
    }
    if (strcmp(argv[1], "stop") == 0) {
        // scene stop [n] — everything, or only what plays scene n
        if (argc == 3) {
            if (!parse_scene_index(argv[2], n)) return err("usage: scene stop [index]");
            dmx::scene_stop_scene(static_cast<uint8_t>(n));
        } else {
            dmx::scene_stop();
        }
        return ok();
    }
    if (strcmp(argv[1], "name") == 0) {
        if (argc != 4 || !parse_scene_index(argv[2], n))
            return err("usage: scene name <index> <text>");
        config::ScopedLock lock;
        auto sc = config::get_scene(n);
        copy_str(sc.name, sizeof(sc.name), argv[3]);
        if (!config::set_scene(n, sc)) printf("warn=not_persisted\n");
        return ok();
    }
    if (strcmp(argv[1], "part") == 0) {
        // scene part <n> <all|g<group>> <effect|steady|same|black> [mode] [rev]
        // [layer=<0..3>] [pal=<palette>] [across=<shape>] [turn=<degrees>] [x=<x>]
        // [y=<y>] [phaser_only] — everything, or that fixture group, plays that effect on
        // that layer. `steady`: the colours alone. `rev`: from the far end. `pal`: in that
        // palette. `across`: over the stage plan rather than along the fixtures, or only
        // its phaser.
        config::ScenePart part{};
        uint32_t fx = 0, turn = 0, x = 128, y = 128, layer = 0;
        int mode = config::kFixtureModeEach, shape = config::kAcrossOff;
        if (argc < 5 || !parse_scene_index(argv[2], n))
            return err("usage: scene part <n> <all|g<group>> <effect|steady|same|black> "
                       "[each|chain|mirror|step] [rev] [layer=<0..3>] [pal=<palette>] "
                       "[across=<sweep|circles|radar> [turn=<0..359>] [x=<0..255>] "
                       "[y=<0..255>] [phaser_only]]");
        if (!parse_row(argv[3], part.row)) return err("place: all or g0..g15");
        if (!parse_look_effect(argv[4], fx))
            return err("effect: an existing index (see `fx`), steady, same or black");
        bool rev = false, phaser_only = false;
        for (int a = 5; a < argc; ++a) {
            const char* v   = nullptr;  // of `<key>=<value>`
            const auto is   = [&](const char* word) { return strcmp(argv[a], word) == 0; };
            const auto with = [&](const char* key) {
                const size_t len = strlen(key);
                v = strncmp(argv[a], key, len) == 0 && argv[a][len] == '=' ? argv[a] + len + 1
                                                                           : nullptr;
                return v != nullptr;
            };
            if (is("rev")) {
                rev = true;
            } else if (is("phaser_only")) {
                phaser_only = true;
            } else if (with("pal")) {
                uint32_t p = 0;
                if (!parse_palette_index(v, p))
                    return err("pal: an existing index (see `palette`)");
                part.palette = static_cast<uint8_t>(p + 1);
            } else if (with("layer")) {
                if (!parse_u32_in(v, 0, config::kLayers - 1, layer)) return err("layer: 0..3");
            } else if (with("across")) {
                shape = -1;
                for (uint8_t k = 0; k < config::kAcrossCount; ++k)
                    if (strcmp(v, config::across_id(k)) == 0) shape = k;
                if (shape < 0) return err("across: off|sweep|circles|radar");
            } else if (with("turn")) {
                if (!parse_u32_in(v, 0, config::kAcrossTurns - 1, turn))
                    return err("turn: 0..359 degrees, clockwise from the right");
            } else if (with("x")) {
                if (!parse_u32_in(v, 0, 255, x)) return err("x: 0..255, left to right");
            } else if (with("y")) {
                if (!parse_u32_in(v, 0, 255, y)) return err("y: 0..255, top to bottom");
            } else {
                mode = -1;
                for (uint8_t m = 0; m < config::kFixtureModeCount; ++m)
                    if (is(config::fixture_mode_id(m))) mode = m;
                if (mode < 0) return err("mode: each|chain|mirror|step");
            }
        }
        part.effect       = static_cast<uint8_t>(fx);
        part.fixture_mode = config::pack_scene_mode(static_cast<uint8_t>(mode), rev,
                                                    static_cast<uint8_t>(layer));
        part.across       = config::make_across(static_cast<uint8_t>(shape), static_cast<int>(turn),
                                                static_cast<uint8_t>(x), static_cast<uint8_t>(y),
                                                phaser_only);
        config::ScopedLock lock;
        auto sc   = config::get_scene(n);
        size_t at = 0;  // in place of the one it had there
        while (at < sc.num_parts && (sc.parts[at].row != part.row ||
                                     config::part_layer(sc.parts[at]) != static_cast<int>(layer)))
            ++at;
        if (config::scene_set_part(sc, at, part) < 0) return err("scene parts full (12)");
        if (!config::set_scene(n, sc)) printf("warn=not_persisted\n");
        return ok();
    }
    if (strcmp(argv[1], "clear") == 0) {
        // scene clear <n> — no part left: the scene plays nowhere
        if (argc != 3 || !parse_scene_index(argv[2], n)) return err("usage: scene clear <index>");
        config::ScopedLock lock;
        auto sc      = config::get_scene(n);
        sc.num_parts = 0;
        if (!config::set_scene(n, sc)) printf("warn=not_persisted\n");
        return ok();
    }
    if (strcmp(argv[1], "add") == 0) {
        // scene add [name] — the first effect everywhere, appended.
        const int idx = config::add_scene(config::make_scene(argc >= 3 ? argv[2] : "New scene", 0));
        if (idx < 0) return err("scene list full (30)");
        printf("index=%d\n", idx);
        return ok();
    }
    if (strcmp(argv[1], "store") == 0) {
        // scene store <name> — what plays now, live looks included, appended.
        if (argc != 3) return err("usage: scene store <name>");
        const char* why = nullptr;
        const int idx   = dmx::live_store(argv[2], &why);
        if (idx < 0) return err(why);
        printf("index=%d\n", idx);
        return ok();
    }
    if (strcmp(argv[1], "del") == 0) {
        if (argc != 3 || !parse_scene_index(argv[2], n)) return err("usage: scene del <index>");
        config::delete_scene(n);
        dmx::scene_list_edited(config::SceneEdit::Delete, n);
        return ok();
    }
    if (strcmp(argv[1], "move") == 0) {
        uint32_t to = 0;
        if (argc != 4 || !parse_scene_index(argv[2], n) || !parse_scene_index(argv[3], to))
            return err("usage: scene move <from> <to>");
        config::move_scene(n, to);
        dmx::scene_list_edited(config::SceneEdit::Move, n, to);
        return ok();
    }
    return err("usage: scene [play <n> | stop | name <n> <text> | part <n> ... | clear <n> | "
               "add [name] | store <name> | del <n> | move <from> <to>]");
}

// ── fixture DMX profiles ────────────────────────────────────────────────────

// One slot as "fn", "fn:colour" (red:1 = colour 2) or "dimmer+fine".
bool parse_profile_slot(char* tok, config::ProfileSlot& out) {
    uint8_t arg = 0;
    if (char* plus = strchr(tok, '+')) {
        if (strcmp(plus, "+fine") != 0) return false;
        arg   |= config::kProfileArgFine;
        *plus  = '\0';
    }
    if (char* colon = strchr(tok, ':')) {
        uint32_t k = 0;
        if (!parse_u32_in(colon + 1, 0, config::kSceneColorsMax - 1, k)) return false;
        arg    |= static_cast<uint8_t>(k);
        *colon  = '\0';
    }
    const int fn = config::fix_fn_from_id(tok);
    if (fn < 0) return false;
    out = config::ProfileSlot{ static_cast<uint8_t>(fn), arg };
    return true;
}

void print_profiles(const config::ProfileBank& b) {
    printf("profiles=%u\n", b.count);
    for (size_t i = 0; i < b.count; ++i) {
        const auto& p = b.profiles[i];
        printf("profile%u name=%s footprint=%u slots=", static_cast<unsigned>(i), p.name,
               static_cast<unsigned>(config::profile_footprint(p)));
        for (size_t k = 0; k < p.count; ++k) {
            const auto& sl = p.slots[k];
            printf("%s%s", k ? "," : "", config::fix_fn_id(sl.fn));
            if (sl.arg & config::kProfileArgColor) printf(":%u", sl.arg & config::kProfileArgColor);
            if (sl.arg & config::kProfileArgFine) printf("+fine");
        }
        printf("\n");
    }
}

int cmd_profile(int argc, char** argv) {
    static config::ProfileBank b;  // 548 B: off the console task's stack
    config::ScopedLock lock;       // read-modify-write
    b = config::get_profiles();
    if (argc == 1) {
        print_profiles(b);
        return ok();
    }
    const char* sub = argv[1];
    uint32_t n      = 0;
    if (strcmp(sub, "add") == 0) {
        // profile add [name] — plain RGB, appended
        if (b.count >= config::kMaxProfiles) return err("profile bank full (8)");
        config::Profile& p = b.profiles[b.count];
        config::profile_apply_preset(p, config::ProfilePreset::Rgb);
        if (argc >= 3) copy_str(p.name, sizeof(p.name), argv[2]);
        printf("index=%u\n", b.count++);
    } else if (argc < 3 || !parse_u32_in(argv[2], 0, b.count - 1u, n)) {
        return err("usage: profile [add [name] | del <n> | name <n> <text> | "
                   "preset <n> rgb|dim_rgb|rgb_fx|full | slots <n> <fn[:colour][+fine],...>]");
    } else if (strcmp(sub, "del") == 0) {
        // The last profile stays: every fixture points at one.
        if (argc != 3 || b.count == 1) return err("usage: profile del <n> (one profile must stay)");
        for (size_t i = n; i + 1 < b.count; ++i)
            b.profiles[i] = b.profiles[i + 1];
        --b.count;
    } else if (strcmp(sub, "name") == 0) {
        if (argc != 4) return err("usage: profile name <n> <text>");
        copy_str(b.profiles[n].name, sizeof(b.profiles[n].name), argv[3]);
    } else if (strcmp(sub, "preset") == 0) {
        int preset = -1;
        for (uint8_t k = 0; argc == 4 && k < static_cast<uint8_t>(config::ProfilePreset::Count);
             ++k)
            if (strcmp(argv[3], config::profile_preset_id(static_cast<config::ProfilePreset>(k))) ==
                0)
                preset = k;
        if (preset < 0) return err("usage: profile preset <n> rgb|dim_rgb|rgb_fx|full");
        config::profile_apply_preset(b.profiles[n], static_cast<config::ProfilePreset>(preset));
    } else if (strcmp(sub, "slots") == 0) {
        if (argc != 4) return err("usage: profile slots <n> <fn[:colour][+fine],...>");
        config::Profile& p = b.profiles[n];
        static char list[config::kMaxProfileSlots * 16];
        if (strlen(argv[3]) >= sizeof(list)) return err("slots: too long");
        copy_str(list, sizeof(list), argv[3]);
        config::ProfileSlot slots[config::kMaxProfileSlots] = {};
        size_t count                                        = 0;
        char* save                                          = nullptr;
        for (char* tok = strtok_r(list, ",", &save); tok; tok = strtok_r(nullptr, ",", &save)) {
            if (count == config::kMaxProfileSlots) return err("slots: at most 24");
            if (!parse_profile_slot(tok, slots[count++]))
                return err(
                    "slot: dimmer[+fine]|red[:n]|green[:n]|blue[:n]|white|shutter|bank|"
                    "speed|param|ph_wave|ph_rate|ph_spread|ph_width|ph_attack|ph_decay|block|"
                    "groups|wings|fx_fade|strobe|none");
        }
        if (count == 0) return err("slots: at least one");
        memcpy(p.slots, slots, sizeof(slots));
        p.count = static_cast<uint8_t>(count);
    } else {
        return err("usage: profile [add [name] | del <n> | name <n> <text> | "
                   "preset <n> rgb|dim_rgb|rgb_fx|full | slots <n> <fn[:colour][+fine],...>]");
    }
    if (!config::set_profiles(b)) printf("warn=not_persisted\n");
    dmx::mark_global_dirty();  // footprints moved: the universe map follows
    print_profiles(config::get_profiles());
    return ok();
}

// ── FSEQ player ─────────────────────────────────────────────────────────────

// fseq playlist [play | clear | add <file> [repeat] | loop on|off | autostart on|off]
int cmd_fseq_playlist(int argc, char** argv) {
    config::FseqPlaylist p = config::get_playlist();
    if (argc == 1) {
        printf("count=%u loop=%u autostart=%u playing=%d\n", p.count, p.loop, p.autostart,
               fseq::playlist_index());
        for (size_t i = 0; i < p.count; ++i)
            printf("item%u=%s x%u\n", static_cast<unsigned>(i), p.items[i].name, p.items[i].repeat);
        return ok();
    }
    const char* sub = argv[1];
    if (strcmp(sub, "play") == 0 && argc == 2) {
        if (!fseq::start_playlist()) {
            return err(fseq::error_string());  // OK/ERR only, no non-zero code
        }
        return ok();
    }
    if (strcmp(sub, "clear") == 0 && argc == 2) {
        p.count = 0;
    } else if (strcmp(sub, "add") == 0 && (argc == 3 || argc == 4)) {
        if (p.count >= config::kPlaylistMax) return err("playlist full (16)");
        uint32_t repeat = 1;
        if (argc == 4 && !parse_u32_in(argv[3], 1, 255, repeat)) return err("repeat: 1..255");
        if (strlen(argv[2]) >= config::kPlaylistNameLen || strchr(argv[2], '/'))
            return err("bad filename");
        config::PlaylistItem& it = p.items[p.count++];
        it                       = config::PlaylistItem{};
        strncpy(it.name, argv[2], sizeof(it.name) - 1);
        it.repeat = static_cast<uint8_t>(repeat);
    } else if ((strcmp(sub, "loop") == 0 || strcmp(sub, "autostart") == 0) && argc == 3 &&
               (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "off") == 0)) {
        const uint8_t on                                  = strcmp(argv[2], "on") == 0;
        (strcmp(sub, "loop") == 0 ? p.loop : p.autostart) = on;
    } else {
        return err("usage: fseq playlist [play | clear | add <file> [repeat] | loop on|off | "
                   "autostart on|off]");
    }
    config::set_playlist(p);
    printf("count=%u loop=%u autostart=%u\n", config::get_playlist().count,
           config::get_playlist().loop, config::get_playlist().autostart);
    return ok();
}

int cmd_fseq(int argc, char** argv) {
    EXT_RAM_BSS_ATTR static char names[fseq::kMaxFiles][fseq::kMaxNameLen];
    if (argc == 1) {
        const char* f = fseq::active_file();
        // One key per line, as every other command: tools parse key=value lines.
        printf("status=%s\nactive=%s\n",
               fseq::status() == fseq::Status::Playing ? "playing" : "idle", f ? f : "none");
        if (fseq::status() == fseq::Status::Playing)
            printf("position_ms=%u\nduration_ms=%u\n", static_cast<unsigned>(fseq::position_ms()),
                   static_cast<unsigned>(fseq::duration_ms()));
        if (fseq::status() == fseq::Status::Error) printf("error=%s\n", fseq::error_string());
        // List available files
        const size_t n = fseq::list_files(names, fseq::kMaxFiles);
        for (size_t i = 0; i < n; ++i)
            printf("file%u=%s\n", static_cast<unsigned>(i), names[i]);
        return ok();
    }
    if (strcmp(argv[1], "play") == 0) {
        const bool loop = argc == 4 && strcmp(argv[3], "loop") == 0;
        if (argc != 3 && !loop) return err("usage: fseq play <filename> [loop]");
        if (!fseq::start(argv[2], loop)) {
            return err(fseq::error_string());  // OK/ERR only, no non-zero code
        }
        printf("active=%s\n", argv[2]);
        return ok();
    }
    if (strcmp(argv[1], "stop") == 0) {
        fseq::stop();
        return ok();
    }
    if (strcmp(argv[1], "seek") == 0) {
        uint32_t ms = 0;
        if (argc != 3 || !parse_u32(argv[2], ms)) return err("usage: fseq seek <ms>");
        if (!fseq::seek_ms(ms)) return err("nothing playing");
        printf("position_ms=%u\n", static_cast<unsigned>(ms));
        return ok();
    }
    if (strcmp(argv[1], "list") == 0) {
        const size_t n = fseq::list_files(names, fseq::kMaxFiles);
        printf("count=%u\n", static_cast<unsigned>(n));
        for (size_t i = 0; i < n; ++i)
            printf("file%u=%s\n", static_cast<unsigned>(i), names[i]);
        return ok();
    }
    if (strcmp(argv[1], "playlist") == 0) return cmd_fseq_playlist(argc - 1, argv + 1);
    return err("usage: fseq [list | play <filename> [loop] | stop | seek <ms> | playlist ...]");
}

// ── show / ctrl ─────────────────────────────────────────────────────────────

unsigned percent_of(uint16_t level) {
    return (static_cast<unsigned>(level) * 100u + 32767u) / 65535u;
}

// What the live controls ask of a place, as `show look` takes it: nothing when
// they leave it alone.
void print_ride(size_t layer, const char* place, const dmx::EffectOverride& o) {
    if (!dmx::override_asks(o)) return;
    printf("look_%u_%s=", static_cast<unsigned>(layer), place);
    const char* sep = "";
    for (const auto& f : dmx::kOverrideFields) {
        const int v = o.*f.at;
        if (v < 0) continue;
        if (const char* word = f.at == &dmx::EffectOverride::bank ? look_word(v) : nullptr)
            printf("%s%s:%s", sep, f.id, word);
        else if (f.name)
            printf("%s%s:%s", sep, f.id, f.name(static_cast<uint8_t>(v)));
        else
            printf("%s%s:%d", sep, f.id, v);
        sep = " ";
    }
    if (o.num_colors > 0) printf("%scolors:", sep);
    for (int k = 0; k < o.num_colors; ++k)
        printf("%s%02x%02x%02x", k ? "," : "", o.color[k][0], o.color[k][1], o.color[k][2]);
    printf("\n");
}

// show look <field> <value|off> [all|g<group>] [layer=<0..3>]: the live controls,
// one field at a time.
int cmd_show_look(int argc, char** argv) {
    constexpr const char* kUsage = "usage: show look clear | <effect|palette|colors|speed|param|"
                                   "generator|wave|...> <value|off> [all|g<group>] "
                                   "[layer=<0..3>]";
    if (argc == 3 && strcmp(argv[2], "clear") == 0) {
        dmx::live_clear(dmx::Targets{});
        return ok();
    }
    dmx::Targets on;
    uint32_t v = 0;
    if (argc < 4 || !parse_targets(argc, argv, 4, on)) return err(kUsage);
    dmx::OverrideEdit e;
    const bool off = strcmp(argv[3], "off") == 0;
    if (strcmp(argv[2], "colors") == 0) {
        uint8_t cols[config::kSceneColorsMax][3] = {};
        const size_t n                           = off ? 0 : parse_scene_colors(argv[3], cols);
        if (!off && !n) return err("colors: rrggbb[,rrggbb...] (1..4), or off");
        e.colors = true;
        if (n) e.to.num_colors = static_cast<int16_t>(n);
        for (size_t k = 0; n && k < config::kSceneColorsMax; ++k)
            for (size_t j = 0; j < 3; ++j)
                e.to.color[k][j] = cols[k % n][j];
        dmx::live_ride(on, e);
        return ok();
    }
    size_t n = 0;
    while (n < dmx::kNumOverrideFields && strcmp(argv[2], dmx::kOverrideFields[n].id) != 0)
        ++n;
    if (n == dmx::kNumOverrideFields) return err(kUsage);
    const auto& f = dmx::kOverrideFields[n];
    int at        = -1;
    if (!off && f.name) {
        for (int k = 0; k <= f.max && at < 0; ++k)
            if (strcmp(argv[3], f.name(static_cast<uint8_t>(k))) == 0) at = k;
        if (at < 0) return err("value: a name of that field, or off");
    } else if (!off) {
        const bool good = f.at == &dmx::EffectOverride::bank ? parse_look_effect(argv[3], v)
                        : f.at == &dmx::EffectOverride::palette
                            ? parse_palette_index(argv[3], v)
                            : parse_u32_in(argv[3], 0, f.max, v);
        if (!good)
            return err("value: out of range (0..255, 0..359 for a turn, or an existing "
                       "index)");
        at = static_cast<int>(v);
    }
    e.fields   = 1u << n;
    e.to.*f.at = static_cast<int16_t>(at);
    dmx::live_ride(on, e);
    return ok();
}

// `g<n>` or nothing: one fixture group, or the whole show (0).
bool parse_group(int argc, char** argv, int at, uint32_t& groups) {
    uint32_t g = 0;
    groups     = 0;
    if (argc <= at) return true;
    if (argc != at + 1 || argv[at][0] != 'g' ||
        !parse_u32_in(argv[at] + 1, 0, config::kMaxGroups - 1, g))
        return false;
    groups = 1u << g;
    return true;
}

// show — levels / blackout / strobe / tempo / layers / live looks / scene fade (+
// control state)
bool parse_on_off(const char* s, bool& on) {
    on = strcmp(s, "on") == 0;
    return on || strcmp(s, "off") == 0;
}
int cmd_show(int argc, char** argv) {
    uint32_t v = 0, groups = 0;
    if (argc == 1) {
        printf("grand=%u\n", percent_of(dmx::grand_effective()));
        printf("grand_local=%u\n", percent_of(dmx::grand_master()));
        printf("blackout=%d\nblackout_local=%d\n", dmx::blackout_effective(),
               dmx::blackout_local());
        printf("strobe_hz10=%u\nstrobe_hz10_local=%u\n", dmx::strobe_effective(),
               dmx::strobe_local());
        for (size_t g = 0; g < config::get_groups().count; ++g)
            printf("group%u level=%u blackout=%d strobe_hz10=%u\n", static_cast<unsigned>(g),
                   percent_of(dmx::group_master_local(g)),
                   static_cast<int>((dmx::group_blackout_local() >> g) & 1),
                   dmx::group_strobe_local(g));
        for (size_t l = 0; l < config::kLayers; ++l)
            printf("layer%u blend=%s level=%u\n", static_cast<unsigned>(l),
                   config::blend_id(dmx::layer(l).blend), 255u - dmx::layer(l).dim);
        printf("triggers=%08lx\nfade_ms=%lu\nfade_ms_config=%u\n",
               static_cast<unsigned long>(dmx::triggers_on()),
               static_cast<unsigned long>(dmx::scene_fade_ms()),
               config::get_global().scene_fade_ms);
        printf("bpm10=%u\nfreeze=%d\n", dmx::tempo(), dmx::frozen());
        if (const auto o = dmx::outline(); o.count) {  // a part of a larger stage
            printf("within=");
            for (size_t k = 0; k < o.count; ++k)
                printf("%s%g,%g", k ? "," : "", o.corner[k][0] * 0.25, o.corner[k][1] * 0.25);
            printf("\n");
        }
        char where[8];
        for (size_t l = 0; l < config::kLayers; ++l)
            for (size_t r = 0; r < config::kRows; ++r)
                print_ride(l, row_name(r, where), dmx::place_view(l, r).ride);
        printf("control=%s\n", !config::get_control().enabled ? "off"
                               : dmx::control_live()          ? "live"
                                                              : "idle");
        return ok();
    }
    if (strcmp(argv[1], "master") == 0) {
        if (argc < 3 || !parse_u32_in(argv[2], 0, 100, v) || !parse_group(argc, argv, 3, groups))
            return err("usage: show master <0..100> [g<group>]");
        const auto level = static_cast<uint16_t>(v * 65535u / 100u);
        if (groups)
            dmx::group_master_set(groups, level);
        else
            dmx::grand_set(level);
        return ok();
    }
    if (strcmp(argv[1], "layer") == 0) {
        // show layer <0..3> <level 0..255> [blend]
        uint32_t level = 0;
        int blend      = -1;
        for (uint8_t b = 0; argc == 5 && b < config::kBlendCount; ++b)
            if (strcmp(argv[4], config::blend_id(b)) == 0) blend = b;
        if ((argc != 4 && argc != 5) || !parse_u32_in(argv[2], 0, config::kLayers - 1, v) ||
            !parse_u32_in(argv[3], 0, 255, level) || (argc == 5 && blend < 0))
            return err("usage: show layer <0..3> <0..255> [cover|add|max|mask]");
        dmx::layer_level_set(v, static_cast<uint8_t>(level));
        if (blend >= 0) dmx::layer_blend_set(v, static_cast<uint8_t>(blend));
        return ok();
    }
    if (strcmp(argv[1], "tempo") == 0) {
        // The pace of every effect: 120 = the speeds as stored, 0 = still.
        if (argc != 3 || !parse_u32_in(argv[2], 0, dmx::kTempoMax / 10, v))
            return err("usage: show tempo <0..480 BPM>");
        dmx::tempo_set(static_cast<uint16_t>(v * 10));
        return ok();
    }
    if (strcmp(argv[1], "freeze") == 0) {
        bool on = false;
        if (argc != 3 || !parse_bool(argv[2], on)) return err("usage: show freeze 0|1");
        dmx::freeze_set(on);
        return ok();
    }
    if (strcmp(argv[1], "look") == 0) return cmd_show_look(argc, argv);
    if (strcmp(argv[1], "blackout") == 0) {
        constexpr const char* kUsage = "usage: show blackout on|off|toggle [g<group>]";
        if (argc < 3 || !parse_group(argc, argv, 3, groups)) return err(kUsage);
        const bool was = groups ? (dmx::group_blackout_local() & groups) != 0
                                : dmx::blackout_local();
        bool on        = !was;
        if (strcmp(argv[2], "toggle") != 0 && !parse_on_off(argv[2], on)) return err(kUsage);
        if (groups)
            dmx::group_blackout_set(groups, on);
        else
            dmx::blackout_set(on);
        printf("blackout=%d\n", on);
        return ok();
    }
    if (strcmp(argv[1], "strobe") == 0) {
        if (argc < 3 || !parse_u32_in(argv[2], 0, 25, v) || !parse_group(argc, argv, 3, groups))
            return err("usage: show strobe <0..25 Hz> [g<group>]");
        if (groups)
            dmx::group_strobe_set(groups, static_cast<uint8_t>(v * 10));
        else
            dmx::strobe_set(static_cast<uint8_t>(v * 10));
        return ok();
    }
    if (strcmp(argv[1], "fade") == 0) {
        if (argc != 3 || !parse_u32_in(argv[2], 0, config::kMaxSceneFadeMs, v))
            return err("usage: show fade <0..25500 ms>");
        auto g          = config::get_global();
        g.scene_fade_ms = static_cast<uint16_t>(v);
        if (!config::set_global(g)) printf("warn=not_persisted\n");
        return ok();
    }
    return err("usage: show [master|layer|blackout|strobe|tempo|freeze|look|fade ...]");
}

// trigger — the buttons: their list, and a press
int cmd_trigger(int argc, char** argv) {
    if (argc == 1) {
        printf("on=%08lx\n", static_cast<unsigned long>(dmx::triggers_on()));
        for (size_t i = 0; i < config::num_triggers(); ++i) {
            const config::Trigger& t = config::get_trigger(i);
            printf("trigger%u name=%s mode=%s ", static_cast<unsigned>(i), t.name,
                   config::trigger_mode_id(t.mode));
            if (t.scene)
                printf("scene=%u", t.scene - 1u);
            else if (const char* word = look_word(t.effect))
                printf("effect=%s", word);
            else
                printf("effect=%u", t.effect);
            printf(" groups=%x blend=%s level=%u strobe_hz10=%u fade=%u,%u length=%u\n",
                   static_cast<unsigned>(t.groups), config::blend_id(t.blend), 255u - t.dim,
                   t.strobe_hz10, t.fade_in, t.fade_out, t.length);
        }
        return ok();
    }
    uint32_t n         = 0;
    const bool press   = strcmp(argv[1], "press") == 0;
    const bool release = strcmp(argv[1], "release") == 0;
    if (argc != 3 || (!press && !release && strcmp(argv[1], "off") != 0) ||
        !config::num_triggers() || !parse_u32_in(argv[2], 0, config::num_triggers() - 1, n))
        return err("usage: trigger [press|release|off <index>]");
    if (press)  // held for as long as the console does not say otherwise
        dmx::trigger_press(static_cast<uint8_t>(n), true);
    else
        dmx::trigger_release(static_cast<uint8_t>(n), !release);
    printf("on=%08lx\n", static_cast<unsigned long>(dmx::triggers_on()));
    return ok();
}

void print_control(const config::ControlConfig& c) {
    printf("enabled=%u\nuniverse=%u\naddress=%u\nslots=%u\nfootprint=%u\nlive=%d\n", c.enabled,
           c.universe, c.address, c.count, static_cast<unsigned>(config::control_footprint(c)),
           dmx::control_live() ? 1 : 0);
    printf("pool_slot=%d\nlast_rx_ms=%lld\n", dmx::control_pool_slot(),
           static_cast<long long>(dmx::control_last_rx_ms_ago()));
    unsigned at = c.address;
    for (size_t i = 0; i < c.count; ++i) {
        const auto& s    = c.slots[i];
        const unsigned w = config::control_slot_width(s);
        char where[8];
        printf("slot%u dmx=%u%s fn=%s place=%s layer=%u index=%u fine=%u\n",
               static_cast<unsigned>(i), at, w == 2 ? "+1" : "", config::ctl_fn_id(s.fn),
               row_name(s.row, where), config::control_slot_layer(s), s.index,
               (s.flags & config::kCtlFlagFine) ? 1u : 0u);
        at += w;
    }
}

// <fn> [all|g<group>] [index=<n>] [layer=<0..3>] [fine] → slot
bool parse_ctl_slot(int argc, char** argv, int at, config::ControlSlot& out) {
    if (argc <= at) return false;
    const int fn = config::ctl_fn_from_id(argv[at]);
    if (fn < 0) return false;
    uint8_t row = config::kRowEverything, flags = 0;
    uint32_t index = 0, layer = 0;
    const uint32_t most = static_cast<config::CtlFn>(fn) == config::CtlFn::Trigger
                            ? config::kMaxTriggers
                            : config::kSceneColorsMax;
    while (++at < argc) {
        if (strcmp(argv[at], "fine") == 0)
            flags = config::kCtlFlagFine;
        else if (strncmp(argv[at], "index=", 6) == 0) {
            if (!parse_u32_in(argv[at] + 6, 0, most - 1, index)) return false;
        } else if (strncmp(argv[at], "layer=", 6) == 0) {
            if (!parse_u32_in(argv[at] + 6, 0, config::kLayers - 1, layer)) return false;
        } else if (!parse_row(argv[at], row)) {
            return false;
        }
    }
    out = config::control_slot(static_cast<config::CtlFn>(fn), row, static_cast<uint8_t>(index),
                               static_cast<uint8_t>(flags | (layer << 4)));
    return true;
}

int apply_control(const config::ControlConfig& c) {
    if (!config::set_control(c)) printf("warn=not_persisted\n");
    dmx::mark_global_dirty();  // maps (or drops) the control universe
    print_control(config::get_control());
    return ok();
}

// ctrl — the DMX control universe ("personality")
int cmd_ctrl(int argc, char** argv) {
    config::ControlConfig c = config::get_control();
    uint32_t v              = 0;
    if (argc == 1) {
        print_control(c);
        return ok();
    }
    const char* sub = argv[1];
    if (strcmp(sub, "enable") == 0) {
        if (argc != 3 || !parse_u32_in(argv[2], 0, 1, v)) return err("usage: ctrl enable 0|1");
        c.enabled = static_cast<uint8_t>(v);
    } else if (strcmp(sub, "universe") == 0) {
        if (argc != 3 || !parse_u32_in(argv[2], 0, 32767, v))
            return err("usage: ctrl universe <0..32767>");
        c.universe = static_cast<uint16_t>(v);
    } else if (strcmp(sub, "address") == 0) {
        if (argc != 3 || !parse_u32_in(argv[2], 1, 512, v))
            return err("usage: ctrl address <1..512>");
        c.address = static_cast<uint16_t>(v);
    } else if (strcmp(sub, "preset") == 0) {
        if (argc == 3 && strcmp(argv[2], "simple") == 0)
            config::control_apply_preset(c, config::ControlPreset::Simple);
        else if (argc == 3 && strcmp(argv[2], "full") == 0)
            config::control_apply_preset(c, config::ControlPreset::Full);
        else
            return err("usage: ctrl preset simple|full");
    } else if (strcmp(sub, "clear") == 0) {
        c.count = 0;
    } else if (strcmp(sub, "add") == 0) {
        config::ControlSlot s{};
        if (!parse_ctl_slot(argc, argv, 2, s))
            return err("usage: ctrl add <fn> [all|g<group>] [index=<n>] [layer=<0..3>] [fine]");
        if (c.count >= config::kMaxControlSlots) return err("control mode full (32 slots)");
        c.slots[c.count++] = s;
    } else if (strcmp(sub, "set") == 0) {
        config::ControlSlot s{};
        if (argc < 4 || !parse_u32_in(argv[2], 0, c.count ? c.count - 1u : 0u, v) || !c.count ||
            !parse_ctl_slot(argc, argv, 3, s))
            return err("usage: ctrl set <slot> <fn> [all|g<group>] [index=<n>] [layer=<0..3>] "
                       "[fine]");
        c.slots[v] = s;
    } else if (strcmp(sub, "del") == 0) {
        if (argc != 3 || !c.count || !parse_u32_in(argv[2], 0, c.count - 1u, v))
            return err("usage: ctrl del <slot>");
        for (size_t i = v; i + 1 < c.count; ++i)
            c.slots[i] = c.slots[i + 1];
        --c.count;
    } else {
        return err("usage: ctrl [enable|universe|address|preset|clear|add|set|del ...]");
    }
    const size_t before         = c.count;
    config::ControlConfig check = c;
    config::sanitize_control(check);
    if (check.count < before) return err("mode would end past DMX channel 512");
    return apply_control(c);
}

// ribbit — the RibBit lines. Registered with the V2 shield only.
int cmd_ribbit(int argc, char** argv) {
    uint32_t ch = 0;
    if (argc == 3 && strcmp(argv[1], "detect") == 0) {
        if (!parse_u32_in(argv[2], 0, config::kNumChannels - 1, ch))
            return err("usage: ribbit detect <0..7>");
        if (const char* why = shield::detect(ch)) return err(why);
        return ok();
    }
    if (argc != 1) return err("usage: ribbit [detect <0..7>]");
    const shield::Search s = shield::last_search();
    char text[96];
    shield::describe(s, text, sizeof(text));
    printf("search=%s\n", text);
    for (size_t i = 0; i < config::kNumChannels; ++i) {
        if (!led::is_line(config::get_channel(i).protocol)) continue;
        const ribbit::Line& l = config::get_line(i);
        for (size_t k = 0; k < l.count; ++k) {
            const ribbit::Card& c = l.cards[k];
            printf("ch%u card=%u model=%u pixels=%u white=%s most=%u fw=%u.%u "
                   "serial=%02x%02x%02x%02x%02x\n",
                   static_cast<unsigned>(i), static_cast<unsigned>(k + 1), c.model, c.pixels,
                   ribbit::has_white(c) ? config::white_mode_id(ribbit::white_mode(c)) : "-",
                   c.most, c.fw[0], c.fw[1], c.serial[0], c.serial[1], c.serial[2], c.serial[3],
                   c.serial[4]);
        }
    }
    return ok();
}

void register_cmd(const char* name, const char* help, esp_console_cmd_func_t fn) {
    const esp_console_cmd_t cmd = {
        .command        = name,
        .help           = help,
        .hint           = nullptr,
        .func           = fn,
        .argtable       = nullptr,
        .func_w_context = nullptr,
        .context        = nullptr,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&cmd));
}

}  // namespace

void start() {
    esp_console_repl_t* repl           = nullptr;
    esp_console_repl_config_t repl_cfg = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl_cfg.prompt                    = "pixfrog>";
    // A full-universe dmxw is "dmxw 32767 1 " + 1024 hex chars ≈ 1040 bytes.
    repl_cfg.max_cmdline_length = 1152;
    repl_cfg.task_stack_size    = 6144;

    // The board's USB port is a USB-UART bridge into UART0 (the RTS→EN reset
    // circuit gives it away), so the REPL rides the default UART console.
    esp_console_dev_uart_config_t hw_cfg = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    if (esp_console_new_repl_uart(&hw_cfg, &repl_cfg, &repl) != ESP_OK) {
        ESP_LOGE(TAG, "UART REPL init failed");
        return;
    }

    esp_console_register_help_command();
    register_cmd("version", "Firmware/IDF version", cmd_version);
    register_cmd("rollback", "Acknowledge the recorded OTA rollback: rollback ack", cmd_rollback);
    register_cmd("status", "Link, IP, MAC, FPS, cal mode, heap", cmd_status);
    register_cmd("stats", "DMX/ArtNet/DMA telemetry counters", cmd_stats);
    register_cmd("tasks", "Each task's share of a core over half a second (like top)", cmd_tasks);
    register_cmd("chstat", "Per-channel activity + capacity flags", cmd_chstat);
    register_cmd("global", "global [<key> <value>] — get/set GlobalConfig", cmd_global);
    register_cmd("ch", "ch <n> [<key> <value>] — get/set ChannelConfig", cmd_ch);
    register_cmd("fix", "fix <ch> <n|all> [<key> <value>] — the settings of its fixtures", cmd_fix);
    register_cmd(
        "autopatch",
        "autopatch <base> [compact] [continuous|whole|fixture|colour] — re-address all channels",
        cmd_autopatch);
    register_cmd("overlaps", "overlaps — the patch's ranges that share DMX channels", cmd_overlaps);
    register_cmd("dmxw", "dmxw <universe> <start_slot> <hex> — inject DMX data", cmd_dmxw);
    register_cmd("dmxr", "dmxr <universe> [start len] — read universe buffer", cmd_dmxr);
    register_cmd("pixr", "pixr <ch> [start len] — read decoded pixel buffer", cmd_pixr);
    register_cmd("identify", "identify <ch>|all [blinks] — blink strips white to locate them",
                 cmd_identify);
    register_cmd("audio", "audio test | audio tone <Hz> [ms] | audio regs — the speaker",
                 cmd_audio);
    register_cmd("fx", "fx [name|set|phaser|invert|matricks|add|del|move] — the effect bank",
                 cmd_fx);
    register_cmd("palette", "palette [set|name|add|del|move] — the palette bank", cmd_palette);
    register_cmd("scene",
                 "scene [play <n> [all|g<group>]|stop [n]|name|part|clear|add|store|del|move] "
                 "— standalone scenes",
                 cmd_scene);
    register_cmd("profile", "profile [add|del|name|preset|slots] — fixture DMX profiles",
                 cmd_profile);
    register_cmd("show",
                 "show [master|layer|blackout|strobe|tempo|freeze|look|fade] — grand master & "
                 "live controls",
                 cmd_show);
    register_cmd("trigger", "trigger [press|release|off <n>] — the buttons", cmd_trigger);
    register_cmd("ctrl", "ctrl [enable|universe|address|preset|add|set|del|clear] — DMX control",
                 cmd_ctrl);
    register_cmd(
        "fseq",
        "fseq [list | play <file> [loop] | stop | seek <ms> | playlist ...] — FSEQ show player",
        cmd_fseq);
    if (config::shield_v2())
        register_cmd("ribbit",
                     "ribbit [detect <0..7>] — the cards of the RibBit lines: list them, find "
                     "those of one",
                     cmd_ribbit);
    register_cmd("cal", "cal [-1|0|1|2|3] — get/set calibration pattern (3 = GPIO bit-bang probe)",
                 cmd_cal);
    register_cmd("loglevel", "loglevel <none..verbose> — set global log level", cmd_loglevel);
    register_cmd("factory-reset", "Restore default config (no reboot)", cmd_factory_reset);
    register_cmd("reboot", "Restart the device", cmd_reboot);
    register_cmd("crash", "crash confirm — deliberate abort() to test the coredump", cmd_crash);

    if (esp_console_start_repl(repl) != ESP_OK) {
        ESP_LOGE(TAG, "REPL start failed");
        return;
    }
    ESP_LOGI(TAG, "control console up on UART0");
}

}  // namespace pixfrog::console
