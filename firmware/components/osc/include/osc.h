#pragma once

#include <stddef.h>
#include <stdint.h>

namespace pixfrog::osc {

// Start the OSC receiver task (UDP, config::osc_port). No-op if already
// running. A port changed meanwhile is taken up within a second.
void start();

// Stop the receiver and close its socket. No-op if not running.
void stop();

bool is_running();

// One or the other, as the setting says.
inline void run(bool on) {
    if (on)
        start();
    else
        stop();
}

// Since the box started, on any task.
struct Counts {
    uint32_t messages;  // done as they asked
    uint32_t refused;   // no such address, value or scene, or no OSC at all
};
Counts counts();

// Does what one datagram asks: a message, or a bundle of them, at once whatever
// its time tag. The addresses are in docs/NETWORK.md. The receiver task only.
void receive(const uint8_t* packet, size_t len);

}  // namespace pixfrog::osc
