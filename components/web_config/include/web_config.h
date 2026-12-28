#pragma once

#include <cstddef>
#include <cstdint>

namespace pixfrog::web {

// Begin capturing esp_log into the ring exposed by GET /api/logs (tees to UART
// too). Idempotent. Call early in app_main so boot logs are captured even when
// the web server stays disabled; start() also calls it.
void init_log_capture();

// Start the HTTP server (port 80). No-op if already running.
void start();

// Stop the HTTP server and close the listening socket. No-op if not running.
void stop();

bool is_running();

// What another pixfrog says to do with it (GlobalConfig::follow_live): the body
// of a POST /api/show, not null-terminated. The server need not run. One task
// at a time: Art-Net's (artnet::set_show_handler).
void follow_show(const char* json, size_t len, uint32_t from_ip);

}  // namespace pixfrog::web
