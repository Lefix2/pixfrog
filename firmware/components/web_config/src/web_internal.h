// Internals shared by the web_config sources, one file per API area:
//   web_config.cpp  start/stop, route table, the SPA
//   web_util.cpp    log capture ring, OTA rollback record, JSON/body helpers,
//                   auth + cross-origin gates, protocol name tables
//   api_config.cpp  /api/config, /api/global, /api/channel, backup/restore,
//                   autopatch
//   api_show.cpp    DMX control universe + OFL fixture, /api/control, the
//                   fixture profiles, effects, palettes, scenes
//   api_live.cpp    /api/show: what plays, the masters, the live controls, and
//                   those of the box this one goes along with
//   api_stage.cpp   /api/stage: where the strips and the fixtures hang
//   api_midi.cpp    /api/midi: what a MIDI controller does on the Live screen
//   api_status.cpp  /api/status, /api/diag, logs, log level, core dump
//   api_ribbit.cpp  /api/ribbit: the RibBit lines, the search for their cards, their settings
//   api_fseq.cpp    FSEQ files, play/stop, upload, playlist
//   api_system.cpp  OTA, rollback acknowledge, reboot, factory reset
//   web_push.cpp    /api/ws: status + live outputs pushed over a WebSocket
//   web_mdns.cpp    unique mDNS name, elected pixfrog.local alias, /api/peers
#pragma once

#include "artnet.h"
#include "audio.h"
#include "cJSON.h"
#include "config_store.h"
#include "dmx_manager.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_core_dump.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "fpp_sync.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "fseq_player.h"
#include "hub_election.h"
#include "led_output.h"
#include "led_protocols.h"
#include "mbedtls/base64.h"
#include "mdns.h"
#include "net.h"
#include "osc.h"
#include "sacn.h"
#include "sdkconfig.h"
#include "shield.h"
#include "ui.h"
#include "web_config.h"
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace pixfrog::web::impl {

constexpr const char* TAG = "WEB";

// ── Shared state ─────────────────────────────────────────────────────────────

// Connections the server holds: every page keeps one WebSocket plus the HTTP
// connections its browser reuses, and the stage view, the live view and the
// other boxes' overview are made to be open side by side. Within
// CONFIG_LWIP_MAX_SOCKETS less httpd's own three and the Art-Net, sACN, OSC and
// FPP receivers.
constexpr size_t kMaxClients = 10;
// httpd refuses to start beyond that limit, and an sdkconfig made before it was
// in sdkconfig.defaults still has IDF's 10: the box would come up without its page.
static_assert(kMaxClients + 3 + 4 <= CONFIG_LWIP_MAX_SOCKETS,
              "CONFIG_LWIP_MAX_SOCKETS is too low: delete sdkconfig, then build again");

extern httpd_handle_t g_server;
extern SemaphoreHandle_t g_server_mux;    // g_server vs the push task's use of it
extern SemaphoreHandle_t g_peers_mux;     // the boxes web_hub_task found, for /api/peers
uint32_t now_ms();                        // since boot
extern std::atomic<uint32_t> g_ws_seen;   // a WebSocket client connected since start
extern std::atomic<uint32_t> g_push_run;  // web_push_task keeps going while 1

// Embedded SPA (web_ui.html baked in at link time).
extern const uint8_t web_ui_gz_start[] asm("_binary_web_ui_html_gz_start");
extern const uint8_t web_ui_gz_end[] asm("_binary_web_ui_html_gz_end");
// Its drawing engine: the effects' code as WebAssembly (../engine).
extern const uint8_t engine_gz_start[] asm("_binary_engine_wasm_gz_start");
extern const uint8_t engine_gz_end[] asm("_binary_engine_wasm_gz_end");

// What a handler reads a body or a file through, off the small stack of the server.
// Handlers run one at a time: they share it. In the internal memory, where the flash
// and the SD card take whole sectors.
extern char g_io_buf[4096];

// Log capture ring (web_util.cpp): a vprintf tee on esp_log, read by
// GET /api/logs.
constexpr size_t kLogRing = 8192;
extern char g_log_ring[kLogRing];
extern size_t g_log_head;
extern bool g_log_wrapped;
extern portMUX_TYPE g_log_mux;
extern vprintf_like_t g_prev_vprintf;
int log_vprintf(const char* fmt, va_list ap);

// OTA rollback record (web_util.cpp).
extern config::RollbackRecord g_rollback;
const char* reset_reason_str(esp_reset_reason_t r);
const config::RollbackRecord* rollback_record();
cJSON* rollback_json(const config::RollbackRecord& r);

// ── Handler helpers (web_util.cpp) ──────────────────────────────────────────

void fmt_ip(char* buf, size_t cap, uint32_t ip);
bool parse_ip(const char* s, uint32_t& out);
size_t read_body(httpd_req_t* req, char* buf, size_t max_len);
esp_err_t send_json(httpd_req_t* req, cJSON* root);
esp_err_t send_ok(httpd_req_t* req);
esp_err_t send_err(httpd_req_t* req, int code, const char* msg);
bool require_auth(httpd_req_t* req);
// One body buffer for the large POSTs, in PSRAM, allocated once: the server
// runs one handler at a time. nullptr when out of memory.
constexpr size_t kBigBodyMax = 12288;
char* big_body_buffer();
// A POST that replaces one of the lists below: {"<name>": [...]}, answered with
// the list as it is kept.
esp_err_t post_list(httpd_req_t* req, const char* name, bool (*set)(const cJSON*, const char**),
                    cJSON* (*build)());
int lookup(const char* const* names, size_t count, const char* s);

// ── JSON shared between areas ────────────────────────────────────────────────

cJSON* build_control_json();  // api_show.cpp
bool apply_control_json(const cJSON* jc, config::ControlConfig& c, const char** why);
cJSON* build_show_json();  // api_live.cpp
cJSON* build_layers_json(const config::SceneLayer* layers, size_t n);
// One command of the live controls: nullptr, or why nothing of it was done. One
// that comes from `afar` was written for another box: what this one does not
// have, or does not know, is left out.
const char* apply_show_json(const cJSON* j, bool afar = false);
void add_colors_json(cJSON* parent, const uint8_t (*rgb)[3], size_t n);  // api_config.cpp
// "colors" of `js`: 1 to 4 "#rrggbb", their count, 0 when there is none valid.
bool parse_hex_color(const cJSON* it, uint8_t rgb[3]);  // "#rrggbb"
int parse_colors_json(const cJSON* js, uint8_t out[config::kSceneColorsMax][3]);
void apply_effect_json(const cJSON* je, config::Effect& e);
void apply_palette_json(const cJSON* j, config::Palette& p);
bool apply_scene_json(const cJSON* js, config::Scene& sc, const char** why);
const char* apply_trigger_json(const cJSON* j, config::Trigger& t);  // nullptr, or why not
bool set_layout_json(const cJSON* j, const char** why);
// What a global update changed that the caller must act on (POST only).
struct GlobalApplied {
    bool network = false;  // reboot to apply
    bool web_off = false;  // web_enabled went false: stop this server
    bool sacn    = false;  // sacn_enabled changed: start/stop the receiver
    bool osc     = false;  // osc_enabled changed
    bool fpp     = false;  // fpp_remote changed
};
// Shared by POST /api/global|channel and restore; see api_config.cpp.
GlobalApplied apply_global_json(const cJSON* j, config::GlobalConfig& g, const char** why);
void apply_channel_json(const cJSON* j, config::ChannelConfig& c, const char** why);
cJSON* build_playlist_json();  // api_fseq.cpp
cJSON* build_groups_json();    // api_config.cpp
cJSON* build_layout_json();
cJSON* build_profiles_json();  // api_show.cpp
cJSON* build_stage_json();     // api_stage.cpp
cJSON* build_midi_json();      // api_midi.cpp
// The lists that are replaced whole: from the JSON to the configuration, all
// or nothing; `why` says what was refused.
bool set_groups_json(const cJSON* j, const char** why);
bool set_stage_json(const cJSON* j, const char** why);
bool set_midi_json(const cJSON* j, const char** why);
// `legacy_shutter`: a backup from before the Shutter was split (backup_version
// < 3), whose "shutter" slots meant today's manual "strobe".
bool set_profiles_json(const cJSON* j, const char** why, bool legacy_shutter);
bool apply_playlist_json(const cJSON* j, config::FseqPlaylist& p, const char** why);
cJSON* build_status_json();  // api_status.cpp

// ── Handlers (registered in web_config.cpp) ─────────────────────────────────

esp_err_t handle_root(httpd_req_t* req);
esp_err_t handle_engine(httpd_req_t* req);
esp_err_t handle_get_config(httpd_req_t* req);
esp_err_t handle_post_global(httpd_req_t* req);
esp_err_t handle_post_channel(httpd_req_t* req);
esp_err_t handle_backup(httpd_req_t* req);
esp_err_t handle_restore(httpd_req_t* req);
esp_err_t handle_autopatch(httpd_req_t* req);
esp_err_t handle_identify(httpd_req_t* req);
esp_err_t handle_control_fixture(httpd_req_t* req);
esp_err_t handle_post_control(httpd_req_t* req);
esp_err_t handle_post_show(httpd_req_t* req);
esp_err_t handle_post_profiles(httpd_req_t* req);
esp_err_t handle_profile_fixture(httpd_req_t* req);
esp_err_t handle_post_effect(httpd_req_t* req);
esp_err_t handle_effects_add(httpd_req_t* req);
esp_err_t handle_effects_move(httpd_req_t* req);
esp_err_t handle_post_palette(httpd_req_t* req);
esp_err_t handle_palettes_add(httpd_req_t* req);
esp_err_t handle_palettes_move(httpd_req_t* req);
esp_err_t handle_post_trigger(httpd_req_t* req);
esp_err_t handle_triggers_add(httpd_req_t* req);
esp_err_t handle_triggers_move(httpd_req_t* req);
esp_err_t handle_post_layout(httpd_req_t* req);
esp_err_t handle_post_scene(httpd_req_t* req);
esp_err_t handle_scenes_add(httpd_req_t* req);
esp_err_t handle_scenes_move(httpd_req_t* req);
esp_err_t handle_scenes_stop(httpd_req_t* req);
esp_err_t handle_get_status(httpd_req_t* req);
esp_err_t handle_get_diag(httpd_req_t* req);
esp_err_t handle_get_logs(httpd_req_t* req);
esp_err_t handle_post_loglevel(httpd_req_t* req);
esp_err_t handle_coredump_get(httpd_req_t* req);
esp_err_t handle_coredump_delete(httpd_req_t* req);
esp_err_t handle_fseq_files(httpd_req_t* req);
esp_err_t handle_fseq_play(httpd_req_t* req);
esp_err_t handle_fseq_stop(httpd_req_t* req);
esp_err_t handle_fseq_upload(httpd_req_t* req);
esp_err_t handle_get_playlist(httpd_req_t* req);
esp_err_t handle_post_playlist(httpd_req_t* req);
esp_err_t handle_post_groups(httpd_req_t* req);
esp_err_t handle_post_stage(httpd_req_t* req);
esp_err_t handle_post_midi(httpd_req_t* req);
esp_err_t handle_ota(httpd_req_t* req);
esp_err_t handle_rollback_ack(httpd_req_t* req);
esp_err_t handle_reboot(httpd_req_t* req);
esp_err_t handle_audio_test(httpd_req_t* req);
esp_err_t handle_get_ribbit(httpd_req_t* req);  // api_ribbit.cpp
esp_err_t handle_ribbit_detect(httpd_req_t* req);
esp_err_t handle_factory_reset(httpd_req_t* req);
esp_err_t handle_ws(httpd_req_t* req);
esp_err_t handle_get_peers(httpd_req_t* req);

// ── Tasks and mDNS (web_push.cpp, web_mdns.cpp) ─────────────────────────────

void web_push_task(void*);
void start_mdns();
void stop_mdns();
const char* mdns_host();
bool alias_held();
uint32_t sibling_count();

}  // namespace pixfrog::web::impl
