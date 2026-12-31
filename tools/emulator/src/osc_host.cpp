// Host stub for the OSC receiver, as sacn_host.cpp: the menu toggles it, the
// emulator has no network.

#include "osc.h"

namespace pixfrog::osc {

namespace {
bool g_running = false;
}

void start() {
    g_running = true;
}

void stop() {
    g_running = false;
}

bool is_running() {
    return g_running;
}

}  // namespace pixfrog::osc
