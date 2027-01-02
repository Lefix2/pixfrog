#include "dmx_ports.h"

#include <atomic>
#include <cstring>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_log.h"

#include "dmx512.h"

namespace pixfrog::output {

namespace {
namespace dmx512 = led::dmx512;

constexpr const char* TAG = "DMX_PORTS";

std::atomic<uint32_t> g_packets{ 0 };  // gone out

bool IRAM_ATTR on_packet(esp_lcd_panel_handle_t, const esp_lcd_rgb_panel_event_data_t*, void*) {
    g_packets.fetch_add(1, std::memory_order_relaxed);
    return false;
}
}  // namespace

bool DmxPorts::open() {
    esp_lcd_rgb_panel_config_t cfg{};
    cfg.clk_src        = LCD_CLK_SRC_DEFAULT;
    cfg.data_width     = 8;
    cfg.num_fbs        = kBuffers;
    cfg.hsync_gpio_num = cfg.vsync_gpio_num = cfg.de_gpio_num = GPIO_NUM_NC;
    cfg.pclk_gpio_num = cfg.disp_gpio_num = GPIO_NUM_NC;
    for (int& pin : cfg.data_gpio_nums)  // the GPIO matrix is the caller's
        pin = GPIO_NUM_NC;
    cfg.timings.pclk_hz           = dmx512::kBaud;
    cfg.timings.h_res             = dmx512::kLineSamples;
    cfg.timings.v_res             = dmx512::kLines;
    cfg.timings.hsync_pulse_width = 1;
    cfg.timings.hsync_back_porch  = 1;
    cfg.timings.hsync_front_porch = 1;
    cfg.timings.vsync_pulse_width = 1;
    // Without it the peripheral leaves every other frame empty, and counts them all.
    cfg.timings.vsync_front_porch = 1;
    cfg.flags.fb_in_psram         = 1;

    esp_err_t err = esp_lcd_new_rgb_panel(&cfg, &panel_);
    if (err == ESP_OK) {
        void *a = nullptr, *b = nullptr, *c = nullptr;
        esp_lcd_rgb_panel_event_callbacks_t cb{};
        cb.on_vsync = on_packet;
        err         = esp_lcd_rgb_panel_get_frame_buffer(panel_, kBuffers, &a, &b, &c);
        if (err == ESP_OK) err = esp_lcd_rgb_panel_register_event_callbacks(panel_, &cb, nullptr);
        if (err == ESP_OK) {
            buffers_[0] = static_cast<uint8_t*>(a);
            buffers_[1] = static_cast<uint8_t*>(b);
            buffers_[2] = static_cast<uint8_t*>(c);
            std::memset(a, 0, dmx512::kSamples);  // the ports rest until the first packet
            err = give(0);
        }
        if (err == ESP_OK) err = esp_lcd_panel_reset(panel_);
        if (err == ESP_OK) err = esp_lcd_panel_init(panel_);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "the LCD peripheral: %s", esp_err_to_name(err));
        close();
        return false;
    }
    turn_   = 1;
    packet_ = g_packets.load(std::memory_order_relaxed);
    ESP_LOGI(TAG, "DMX512 ports up");
    return true;
}

esp_err_t DmxPorts::give(size_t buffer) {
    return esp_lcd_panel_draw_bitmap(panel_, 0, 0, dmx512::kLineSamples, dmx512::kLines,
                                     buffers_[buffer]);
}

void DmxPorts::close() {
    if (!panel_) return;
    esp_lcd_panel_del(panel_);
    panel_ = nullptr;
    ESP_LOGI(TAG, "DMX512 ports down");
}

uint8_t DmxPorts::show(uint8_t mask, const uint8_t* const* slots) {
    if (!mask) {
        close();
        refused_ = 0;
        return 0;
    }
    if (!panel_) {
        if (refused_ == mask) return 0;
        refused_ = mask;
        if (!open()) return 0;
        refused_ = 0;
    }
    // One a packet: the buffer written here left the peripheral a packet ago.
    const uint32_t now = g_packets.load(std::memory_order_relaxed);
    if (now == packet_) return mask;
    dmx512::encode(slots, mask, buffers_[turn_]);
    if (give(turn_) == ESP_OK) {
        turn_   = static_cast<uint8_t>((turn_ + 1) % kBuffers);
        packet_ = now;
    }
    return mask;
}

}  // namespace pixfrog::output
