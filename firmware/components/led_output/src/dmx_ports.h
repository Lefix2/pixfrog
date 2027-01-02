// Internal: the outputs that are DMX512 ports (V2 shield). The LCD_CAM peripheral
// makes their signal, eight ports at once, on its own: neither the bus of the strips
// nor its frame rate sees them.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_lcd_panel_ops.h"

namespace pixfrog::output {

class DmxPorts {
  public:
    // What goes out from now on: the ports of `mask`, each its 512 slots. Called at
    // every frame; the peripheral runs while there is a port. Returns those it sends.
    uint8_t show(uint8_t mask, const uint8_t* const* slots);

  private:
    bool open();
    void close();
    esp_err_t give(size_t buffer);

    // One goes out, one is next, one is free to write.
    static constexpr size_t kBuffers = 3;

    esp_lcd_panel_handle_t panel_ = nullptr;
    uint8_t* buffers_[kBuffers]   = {};
    uint8_t turn_                 = 0;
    uint8_t refused_              = 0;  // the ports asked for when it did not open
    uint32_t packet_              = 0;  // the one going out when the last was given
};

}  // namespace pixfrog::output
