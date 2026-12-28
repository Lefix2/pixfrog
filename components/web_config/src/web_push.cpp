// /api/ws: status and the live outputs pushed over a WebSocket.

#include "web_internal.h"

namespace pixfrog::web::impl {

std::atomic<uint32_t> g_ws_seen{ 0 };  // 32-bit: P4 RMW rule
std::atomic<uint32_t> g_push_run{ 0 };
SemaphoreHandle_t g_server_mux = nullptr;

// A page showing the stage view wants every LED, often; the others the small
// preview. It says so with a text frame, "leds 1" (and "leds 0" when done): the
// connection is marked with this session context — an address, nothing to free.
static uint8_t g_leds_mark;
std::atomic<uint32_t> g_leds_wanted{ 0 };  // 32-bit: P4 RMW rule

// Frames handed to the httpd task and not sent yet. A client that stopped
// reading holds that task in send() until the socket times out, frame after
// frame. Unbounded, the six frames a second queued behind it ate the whole
// PSRAM and no HTTP request got through any more (bench, 2026-10-05: 14 kB
// of PSRAM left after 7 h, the web server silent, ping fine). Two in
// flight are plenty: a frame the server has no time for is dropped — the next
// one is fresher anyway.
constexpr uint32_t kMaxPending = 2;
std::atomic<uint32_t> g_ws_pending{ 0 };  // 32-bit: P4 RMW rule

esp_err_t handle_ws(httpd_req_t* req) {
    if (req->method == HTTP_GET) {  // the handshake: httpd answered it already
        g_ws_seen.store(1, std::memory_order_relaxed);
        return ESP_OK;
    }
    httpd_ws_frame_t f{};
    if (httpd_ws_recv_frame(req, &f, 0) != ESP_OK) return ESP_FAIL;
    if (f.len == 0) return ESP_OK;
    if (f.len > 128) return ESP_FAIL;  // not ours to buffer
    uint8_t buf[129];
    f.payload           = buf;
    const esp_err_t got = httpd_ws_recv_frame(req, &f, f.len);
    if (got != ESP_OK) return got;
    buf[f.len] = 0;
    if (f.type != HTTPD_WS_TYPE_TEXT || std::strncmp(reinterpret_cast<char*>(buf), "leds ", 5) != 0)
        return ESP_OK;  // nothing else is ours to read
    const bool on = buf[5] == '1';
    req->sess_ctx = on ? &g_leds_mark : nullptr;
    req->free_ctx = [](void*) {};
    if (on) g_leds_wanted.store(1, std::memory_order_relaxed);
    return ESP_OK;
}

// Who a frame is for.
enum class WsTo : uint8_t { All, Leds, NoLeds };

// A frame for the WebSocket clients; `data` comes from frame_alloc() and is
// freed by ws_broadcast. Frames live in PSRAM: under 16 KB a plain malloc
// lands in internal RAM, and 5 frames a second fragmented it until the
// display's DMA allocations failed (screen freeze, then glitches).
struct WsPush {
    httpd_handle_t server;
    uint8_t* data;
    size_t len;
    httpd_ws_type_t type;
    WsTo to;
};

static uint8_t* frame_alloc(size_t len) {
    void* p = heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
    return static_cast<uint8_t*>(p ? p : malloc(len));
}

// Runs in the httpd task: send the frame to the WebSocket clients it is for.
// With none left, the push task goes back to sleep until the next handshake
// (the LED stream: until a page asks for it again).
static void ws_broadcast(void* arg) {
    auto* p  = static_cast<WsPush*>(arg);
    size_t n = kMaxClients;
    int fds[kMaxClients];
    size_t clients = 0, leds = 0;
    if (httpd_get_client_list(p->server, &n, fds) == ESP_OK) {
        for (size_t i = 0; i < n; ++i) {
            if (httpd_ws_get_fd_info(p->server, fds[i]) != HTTPD_WS_CLIENT_WEBSOCKET) continue;
            ++clients;
            const bool wants_leds = httpd_sess_get_ctx(p->server, fds[i]) == &g_leds_mark;
            if (wants_leds) ++leds;
            if (p->to != WsTo::All && wants_leds != (p->to == WsTo::Leds)) continue;
            httpd_ws_frame_t f{};
            f.type    = p->type;
            f.payload = p->data;
            f.len     = p->len;
            // A send that failed timed out on a client that reads no more:
            // close it, or every later frame waits out the timeout again. A
            // browser that is still there reconnects.
            if (httpd_ws_send_frame_async(p->server, fds[i], &f) != ESP_OK)
                httpd_sess_trigger_close(p->server, fds[i]);
        }
    }
    if (!clients) g_ws_seen.store(0, std::memory_order_relaxed);
    if (!leds) g_leds_wanted.store(0, std::memory_order_relaxed);
    free(p->data);
    delete p;
    g_ws_pending.fetch_sub(1, std::memory_order_acq_rel);
}

// The httpd task still holds the frames it was given: no room for another.
static bool ws_backlog_full() {
    return g_ws_pending.load(std::memory_order_acquire) >= kMaxPending;
}

// Hand a frame to the httpd task; takes ownership of `data`. Dropped when the
// task is behind (ws_backlog_full) or the server is down.
static void ws_queue(uint8_t* data, size_t len, httpd_ws_type_t type, WsTo to) {
    auto* p     = ws_backlog_full() ? nullptr
                                    : new (std::nothrow) WsPush{ nullptr, data, len, type, to };
    bool queued = false;
    xSemaphoreTake(g_server_mux, portMAX_DELAY);
    if (p && g_server) {
        p->server = g_server;
        g_ws_pending.fetch_add(1, std::memory_order_acq_rel);
        queued = httpd_queue_work(g_server, ws_broadcast, p) == ESP_OK;
        if (!queued) g_ws_pending.fetch_sub(1, std::memory_order_acq_rel);
    }
    xSemaphoreGive(g_server_mux);
    if (queued) return;
    free(data);
    delete p;
}

// The live outputs, a binary frame each (dmx::output_preview: the strips in
// physical LED order). Small, for the dashboard: 'P', the output count, then
// per output its sample count n and n RGB triplets; n = 0 when Off.
constexpr size_t kPreviewSamples = 64;
constexpr size_t kPreviewBytes   = 2 + config::kNumChannels * (1 + kPreviewSamples * 3);

static void push_preview() {
    auto* buf = frame_alloc(kPreviewBytes);
    if (!buf) return;
    size_t len = 0;
    buf[len++] = 'P';
    buf[len++] = static_cast<uint8_t>(config::kNumChannels);
    for (size_t ch = 0; ch < config::kNumChannels; ++ch) {
        const size_t n  = dmx::output_preview(ch, buf + len + 1, kPreviewSamples);
        buf[len]        = static_cast<uint8_t>(n);
        len            += 1 + n * 3;
    }
    ws_queue(buf, len, HTTPD_WS_TYPE_BINARY, WsTo::NoLeds);
}

// Full, for the stage view: 'L', the output count, then each output as
// logic::put_leds writes it — every LED of a strip up to 512, a longer one
// shrunk to that.
constexpr size_t kLedSamples = 512;
constexpr size_t kLedBytes   = 2 + config::kNumChannels * (4 + kLedSamples * 3);

static void push_leds() {
    auto* buf = frame_alloc(kLedBytes);
    if (!buf) return;
    size_t len = 0;
    buf[len++] = 'L';
    buf[len++] = static_cast<uint8_t>(config::kNumChannels);
    for (size_t ch = 0; ch < config::kNumChannels; ++ch)
        len += dmx::output_leds(ch, buf + len, kLedSamples);
    ws_queue(buf, len, HTTPD_WS_TYPE_BINARY, WsTo::Leds);
}

static void push_status() {
    cJSON* root = build_status_json();
    cJSON_AddStringToObject(root, "type", "status");
    constexpr size_t kMax = 12288;  // ~1.5 KB, and 200 B per look of the live controls
    auto* text            = frame_alloc(kMax);
    const bool ok         = text && cJSON_PrintPreallocated(root, reinterpret_cast<char*>(text),
                                                            static_cast<int>(kMax), false);
    cJSON_Delete(root);
    if (ok) {
        // The name of the file that plays may be an FPP master's or the console's.
        config::make_utf8(reinterpret_cast<char*>(text));
        ws_queue(text, std::strlen(reinterpret_cast<char*>(text)), HTTPD_WS_TYPE_TEXT, WsTo::All);
    } else {
        free(text);
    }
}

// 25 Hz LEDs (asked for), 5 Hz preview, 1 Hz status — at once when the show
// changes, 5 Hz at most: every open page follows the same faders. While a
// WebSocket client is connected. The status goes first: with the server behind,
// the last of the tick is what gets dropped.
void web_push_task(void*) {
    uint32_t tick = 0, told = dmx::show_revision(), told_at = 0;
    while (g_push_run.load(std::memory_order_acquire)) {
        vTaskDelay(pdMS_TO_TICKS(40));
        if (!g_ws_seen.load(std::memory_order_relaxed)) {  // nobody listening yet
            told = dmx::show_revision();
            continue;
        }
        if (ws_backlog_full()) continue;  // the server is behind: build nothing it would drop
        ++tick;
        const uint32_t show = dmx::show_revision();
        if (tick - told_at >= (show != told ? 5u : 25u)) {
            told    = show;
            told_at = tick;
            push_status();
        }
        if (g_leds_wanted.load(std::memory_order_relaxed)) push_leds();
        if (tick % 5 == 0) push_preview();
    }
    vTaskDelete(nullptr);
}

}  // namespace pixfrog::web::impl
