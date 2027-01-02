// shield — the board under the controller: which one it is, and what only the
// V2 has: the mode of each output, and the search for the cards of a RibBit line.
//
// On a V1 nothing of this runs.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "driver/i2c_master.h"

#include "config_store.h"
#include "line_job.h"
#include "shield_logic.h"

namespace pixfrog::shield {

// Reads the version on the I2C bus. To call at boot before anything drives a
// pin: V1 and V2 do not have the same ones. Opens the bus and closes it again.
// A bench build (CONFIG_PIXFROG_SHIELD_V2_SIMULATED) does not look.
config::Shield look(int i2c_port, int sda_gpio, int scl_gpio);

struct Pins {
    i2c_master_bus_handle_t i2c_bus;
    const int* bus_gpio_16;  // as the LED output: DATA of output n on bit 2n
    int transmit_gpio;       // TXEN2
};
// V2 only: sets the mode of the outputs, then keeps it in step with the config.
// A simulated one uses no pin.
bool start(const Pins& pins);

// ── One line at a time, when it is asked for ────────────────────────────────
//
// The eight outputs hold their image meanwhile: they share the direction of the
// pairs. Both return nullptr, or the reason why the job did not start.

// Who is on this line: puts its supplies on, asks each card who it is, and makes
// their bars the fixtures of the output. A second or so; the bars stay dark.
const char* detect(size_t output);
// The bars keep a setting of their own, what they do with their white LED: to call
// after config::set_channel() with the same `c`, whose fixtures say what is asked.
// Writes it in those that do something else, and starts nothing when none does.
const char* write_bars(size_t output, const config::ChannelConfig& c);
Search last_search();

}  // namespace pixfrog::shield
