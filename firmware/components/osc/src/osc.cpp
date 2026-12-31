// OSC receiver — hands each datagram to osc_commands.cpp. Opt-in
// (GlobalConfig::osc_enabled): no socket is open while disabled.

#include "osc.h"

#include <atomic>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

#include "config_store.h"

namespace pixfrog::osc {

namespace {

constexpr const char* TAG = "OSC";

// Same lifecycle as the sACN receiver: a stop() only asks, the task leaves by
// moving Stopping → Off itself, a start() landing meanwhile keeps it going.
enum : uint32_t { kOff, kRunning, kStopping };
std::atomic<uint32_t> g_state{ kOff };

bool running() {
    return g_state.load(std::memory_order_acquire) == kRunning;
}

// -1 when the port cannot be had: another receiver of the box is on it.
int open_socket(uint16_t port) {
    const int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) return -1;
    timeval tv{};
    tv.tv_sec = 1;  // recv timeout paces the look at the port and at stop()
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port        = htons(port);
    if (bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) return sock;
    close(sock);
    return -1;
}

void task_main(void*) {
    static uint8_t buf[1472];  // a datagram in one frame; off the stack
    int sock      = -1;
    uint16_t port = 0;
    for (;;) {
        while (running()) {
            const uint16_t wanted = config::osc_port(config::get_global());
            if (sock < 0 || wanted != port) {
                if (sock >= 0) close(sock);
                sock = open_socket(wanted);
                if (sock >= 0)
                    ESP_LOGI(TAG, "listening on UDP %u", wanted);
                else if (wanted != port)
                    ESP_LOGE(TAG, "UDP %u cannot be opened", wanted);
                port = wanted;
                if (sock < 0) {
                    vTaskDelay(pdMS_TO_TICKS(1000));
                    continue;
                }
            }
            const int n = recvfrom(sock, buf, sizeof(buf), 0, nullptr, nullptr);
            if (n > 0 && running()) receive(buf, static_cast<size_t>(n));
        }
        // Before saying so: a start() from then on has a task of its own open it.
        if (sock >= 0) close(sock);
        sock              = -1;
        uint32_t expected = kStopping;
        if (g_state.compare_exchange_strong(expected, kOff, std::memory_order_acq_rel)) break;
    }
    vTaskDelete(nullptr);
}

}  // namespace

void start() {
    uint32_t s = g_state.load(std::memory_order_acquire);
    for (;;) {
        if (s == kRunning) return;
        const bool leaving = s == kStopping;  // cancelled: the live task keeps serving
        if (!g_state.compare_exchange_weak(s, kRunning, std::memory_order_acq_rel)) continue;
        if (leaving) return;
        break;
    }
    if (xTaskCreatePinnedToCore(task_main, "osc_rx", 6144, nullptr, 10, nullptr, 0) != pdPASS) {
        ESP_LOGE(TAG, "task create failed");
        g_state.store(kOff, std::memory_order_release);
    }
}

void stop() {
    uint32_t expected = kRunning;
    g_state.compare_exchange_strong(expected, kStopping, std::memory_order_acq_rel);
}

bool is_running() {
    return running();
}

}  // namespace pixfrog::osc
