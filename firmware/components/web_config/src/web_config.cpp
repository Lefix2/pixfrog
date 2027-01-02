#include "web_config.h"

#include "lwip/sockets.h"

#include "web_internal.h"

namespace pixfrog::web::impl {

// ── GET / → SPA, GET /engine.wasm → its drawing engine ──────────────────────

// A gzipped file linked into the firmware. `etag` is its content hash (FNV-1a),
// computed once: it must change whenever the file does, including dev builds
// that keep the version. Revalidated on every load ("no-cache"): a 304 costs a
// few bytes, and a new firmware's page is picked up at once.
// The two linker symbols bound one blob, but to the compiler they are unrelated
// objects: comparing pointers across them is undefined and GCC turned a
// `p < end` walk into an infinite loop. Take the length through integers.
static esp_err_t send_embedded(httpd_req_t* req, const uint8_t* start, const uint8_t* end,
                               const char* type, char (&etag)[12]) {
    const size_t len = reinterpret_cast<uintptr_t>(end) - reinterpret_cast<uintptr_t>(start);
    if (!etag[0]) {
        uint32_t h = 2166136261u;
        for (size_t i = 0; i < len; ++i)
            h = (h ^ start[i]) * 16777619u;
        snprintf(etag, sizeof(etag), "\"%08lx\"", static_cast<unsigned long>(h));
    }
    httpd_resp_set_hdr(req, "ETag", etag);
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    char inm[16];
    if (httpd_req_get_hdr_value_str(req, "If-None-Match", inm, sizeof(inm)) == ESP_OK &&
        strcmp(inm, etag) == 0) {
        httpd_resp_set_status(req, "304 Not Modified");
        return httpd_resp_send(req, nullptr, 0);
    }
    httpd_resp_set_type(req, type);
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    return httpd_resp_send(req, reinterpret_cast<const char*>(start), static_cast<ssize_t>(len));
}

esp_err_t handle_root(httpd_req_t* req) {
    static char etag[12] = {};
    return send_embedded(req, web_ui_gz_start, web_ui_gz_end, "text/html; charset=utf-8", etag);
}

esp_err_t handle_engine(httpd_req_t* req) {
    static char etag[12] = {};
    return send_embedded(req, engine_gz_start, engine_gz_end, "application/wasm", etag);
}

}  // namespace pixfrog::web::impl

namespace pixfrog::web {

using namespace impl;

// ── Public API ───────────────────────────────────────────────────────────────

void init_log_capture() {
    if (g_prev_vprintf) return;  // already installed
    g_prev_vprintf = esp_log_set_vprintf(&log_vprintf);
    ESP_LOGI(TAG, "log capture ring installed (%u B)", static_cast<unsigned>(kLogRing));
}

// One route, every other httpd_uri_t field zero (the WebSocket build adds
// some), so the table below stays clean under -Wmissing-field-initializers.
static constexpr httpd_uri_t route(const char* uri, httpd_method_t method,
                                   esp_err_t (*handler)(httpd_req_t*), bool websocket = false) {
    httpd_uri_t r{};
    r.uri          = uri;
    r.method       = method;
    r.handler      = handler;
    r.is_websocket = websocket;
    return r;
}

// Answers leave as they are written. esp_http_server sends one in a dozen small
// pieces, and Nagle holds all but the first until the browser acknowledges it:
// up to 200 ms on some systems, for every move of a live fader.
static esp_err_t no_delay(httpd_handle_t, int fd) {
    const int on = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    return ESP_OK;
}

// A status is a few hundred nodes, a configuration thousands, small blocks that
// malloc takes from the internal RAM: several times a second under a live fader,
// next to the display's and the Ethernet's DMA buffers. In PSRAM they are in
// nobody's way.
static void json_in_psram() {
    cJSON_Hooks hooks{};
    hooks.malloc_fn = [](size_t n) {
        void* p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
        return p ? p : malloc(n);
    };
    hooks.free_fn = [](void* p) { free(p); };
    cJSON_InitHooks(&hooks);
}

void start() {
    if (g_server) return;
    json_in_psram();
    if (!g_server_mux) g_server_mux = xSemaphoreCreateMutex();
    if (!g_peers_mux) g_peers_mux = xSemaphoreCreateMutex();
    if (!g_server_mux || !g_peers_mux) return;

    init_log_capture();  // ensure capture is on even if app_main didn't call it

    httpd_config_t cfg   = HTTPD_DEFAULT_CONFIG();
    cfg.max_uri_handlers = 56;  // 52 routes today
    cfg.max_open_sockets = kMaxClients;
    cfg.uri_match_fn     = httpd_uri_match_wildcard;
    cfg.stack_size       = 8192;  // esp_ota_* calls need headroom over the 4 kB default
    cfg.open_fn          = no_delay;

    if (httpd_start(&g_server, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed");
        g_server = nullptr;
        return;
    }

    // In flash: the device's menu starts the server too, on a small stack.
    static constexpr httpd_uri_t routes[] = {
        route("/", HTTP_GET, handle_root),
        route("/engine.wasm", HTTP_GET, handle_engine),
        route("/api/config", HTTP_GET, handle_get_config),
        route("/api/global", HTTP_POST, handle_post_global),
        route("/api/channel/*", HTTP_POST, handle_post_channel),
        route("/api/identify", HTTP_POST, handle_identify),
        route("/api/audio/test", HTTP_POST, handle_audio_test),
        route("/api/ribbit", HTTP_GET, handle_get_ribbit),
        route("/api/ribbit/detect", HTTP_POST, handle_ribbit_detect),
        route("/api/ota", HTTP_POST, handle_ota),
        route("/api/backup", HTTP_GET, handle_backup),
        route("/api/restore", HTTP_POST, handle_restore),
        route("/api/effect/*", HTTP_POST, handle_post_effect),
        route("/api/effects/add", HTTP_POST, handle_effects_add),
        route("/api/effects/move", HTTP_POST, handle_effects_move),
        route("/api/palette/*", HTTP_POST, handle_post_palette),
        route("/api/palettes/add", HTTP_POST, handle_palettes_add),
        route("/api/palettes/move", HTTP_POST, handle_palettes_move),
        route("/api/trigger/*", HTTP_POST, handle_post_trigger),
        route("/api/triggers/add", HTTP_POST, handle_triggers_add),
        route("/api/triggers/move", HTTP_POST, handle_triggers_move),
        route("/api/live/layout", HTTP_POST, handle_post_layout),
        route("/api/scene/*", HTTP_POST, handle_post_scene),
        route("/api/scenes/add", HTTP_POST, handle_scenes_add),
        route("/api/scenes/move", HTTP_POST, handle_scenes_move),
        route("/api/rollback/ack", HTTP_POST, handle_rollback_ack),
        route("/api/show", HTTP_POST, handle_post_show),
        route("/api/control", HTTP_POST, handle_post_control),
        route("/api/control/fixture", HTTP_GET, handle_control_fixture),
        route("/api/scenes/stop", HTTP_POST, handle_scenes_stop),
        route("/api/reboot", HTTP_POST, handle_reboot),
        route("/api/factory-reset", HTTP_POST, handle_factory_reset),
        route("/api/autopatch", HTTP_POST, handle_autopatch),
        route("/api/fseq/files", HTTP_GET, handle_fseq_files),
        route("/api/fseq/playlist", HTTP_GET, handle_get_playlist),
        route("/api/fseq/playlist", HTTP_POST, handle_post_playlist),
        route("/api/groups", HTTP_POST, handle_post_groups),
        route("/api/stage", HTTP_POST, handle_post_stage),
        route("/api/midi", HTTP_POST, handle_post_midi),
        route("/api/profiles", HTTP_POST, handle_post_profiles),
        route("/api/profile/*", HTTP_GET, handle_profile_fixture),
        route("/api/fseq/play", HTTP_POST, handle_fseq_play),
        route("/api/fseq/stop", HTTP_POST, handle_fseq_stop),
        route("/api/fseq/upload", HTTP_POST, handle_fseq_upload),
        route("/api/status", HTTP_GET, handle_get_status),
        route("/api/ws", HTTP_GET, handle_ws, true),
        route("/api/peers", HTTP_GET, handle_get_peers),
        route("/api/coredump", HTTP_GET, handle_coredump_get),
        route("/api/coredump", HTTP_DELETE, handle_coredump_delete),
        route("/api/diag", HTTP_GET, handle_get_diag),
        route("/api/logs", HTTP_GET, handle_get_logs),
        route("/api/loglevel", HTTP_POST, handle_post_loglevel),
    };
    for (const auto& r : routes)
        httpd_register_uri_handler(g_server, &r);

    ESP_LOGI(TAG, "HTTP server started on port %u", cfg.server_port);
    start_mdns();

    g_ws_seen.store(0, std::memory_order_relaxed);
    if (!g_push_run.exchange(1, std::memory_order_acq_rel) &&
        xTaskCreate(web_push_task, "web_push", 4096, nullptr, 3, nullptr) != pdPASS) {
        g_push_run.store(0, std::memory_order_release);
        ESP_LOGW(TAG, "web_push task create failed: the SPA keeps polling");
    }
}

void stop() {
    if (!g_server) return;
    g_push_run.store(0, std::memory_order_release);  // the push task leaves at its next tick
    xSemaphoreTake(g_server_mux, portMAX_DELAY);
    httpd_stop(g_server);
    g_server = nullptr;
    xSemaphoreGive(g_server_mux);
    stop_mdns();
    ESP_LOGI(TAG, "HTTP server stopped");
}

bool is_running() {
    return g_server != nullptr;
}

}  // namespace pixfrog::web
