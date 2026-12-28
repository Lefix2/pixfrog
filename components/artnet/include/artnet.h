// artnet — UDP receiver for ArtNet v4 (Art-Net II legacy compatible).
//
// Listens on UDP 6454. Parses ArtDmx, ArtPoll, ArtPollReply, ArtSync.
// ArtDmx payloads are written through dmx_manager into the active "back"
// universe bank. The render task swaps banks at frame boundary.
//
// ArtCommand carries the live controls of one pixfrog to others: send_command
// on the box that leads, set_show_handler on those that follow
// (GlobalConfig::follow_live, off by default).

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace pixfrog::artnet {

constexpr uint16_t kArtnetPort = 6454;

// Start the receiver task. Must be called after net interface is up and
// after dmx::init().
void start();

// Stop the receiver (rarely useful in v0; provided for tests).
void stop();

// Tell the ArtNet module the local IP so it can populate
// ArtPollReply correctly. Called from the network event handler.
// Pass 0 to indicate "no link".
void set_local_ip(uint32_t host_order_ip);

// An ArtCommand of pixfrog's own to the box at that address: "Command=Data&",
// at most kCommandTextMax - 1 characters. Any task. False when it is too long
// or did not leave.
constexpr size_t kCommandTextMax = 512;
bool send_command(uint32_t host_order_ip, const char* text, size_t len);

// Who does what "Show=…&" asks (not null-terminated; from another pixfrog, the
// address given), on the receive task. Set once, before start().
using ShowHandler = void (*)(const char* data, size_t len, uint32_t host_order_ip);
void set_show_handler(ShowHandler fn);

}  // namespace pixfrog::artnet
