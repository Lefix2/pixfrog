// PARLIO TX + GPIO on the host: record what the LED output backend asks of the
// hardware. One TX unit exists at a time, like on the P4.
#include <cstring>
#include <map>
#include <vector>

#include "driver/gpio.h"
#include "driver/parlio_tx.h"
#include "driver/uart.h"
#include "esp_private/dw_gdma.h"
#include "esp_rom_gpio.h"
#include "hal/uart_ll.h"
#include "shim_control.h"
#include "soc/dw_gdma_struct.h"
#include "soc/gpio_pins.h"
#include "soc/gpio_sig_map.h"

dw_gdma_dev_t DW_GDMA{};
DwGdmaChannels::operator uint32_t() const {
    if (busy) shim::advance_us(10);
    return busy;
}
struct dw_gdma_channel_t {
    dw_gdma_block_transfer_config_t next;
};

struct parlio_tx_unit_t {
    parlio_tx_unit_config_t cfg;
    bool enabled;
};

namespace {
parlio_tx_unit_t* g_unit = nullptr;
shim::ParlioLog g_log;
std::map<int, unsigned> g_levels;
std::map<int, unsigned> g_inputs;
int g_gpio_calls = 0;
std::map<int, shim::GpioOut> g_outs;
std::map<int, int> g_ins;  // peripheral input → pin

shim::UartDevice* g_line = nullptr;
int g_baud               = 0;
bool g_after_break       = false;
std::vector<uint8_t> g_sent, g_back;

bool listening() {
    return g_ins.count(UART1_RXD_PAD_IN_IDX) &&
           g_ins[UART1_RXD_PAD_IN_IDX] != GPIO_MATRIX_CONST_ONE_INPUT;
}
// What was sent since the BREAK goes to the line.
void deliver() {
    if (g_sent.empty()) return;
    const auto frame = g_sent;
    g_sent.clear();
    if (!g_line || !g_after_break) return;
    const auto back = g_line->heard(frame, listening());
    if (listening()) g_back.insert(g_back.end(), back.begin(), back.end());
}
}  // namespace

namespace shim {
ParlioLog& parlio_log() {
    return g_log;
}
void parlio_reset() {
    g_log = ParlioLog{};
}
int gpio_calls() {
    return g_gpio_calls;
}
unsigned gpio_level(int pin) {
    return g_levels.count(pin) ? g_levels[pin] : 2;  // 2 = never driven
}
void gpio_input(int pin, unsigned level) {
    g_inputs[pin] = level;
}
GpioOut gpio_out(int pin) {
    return g_outs.count(pin) ? g_outs[pin] : GpioOut{};
}
int gpio_in_signal(int signal) {
    const bool pin = g_ins.count(signal) && g_ins[signal] != GPIO_MATRIX_CONST_ONE_INPUT;
    return pin ? g_ins[signal] : -1;
}
void uart_attach(UartDevice* dev) {
    g_line = dev;
}
int uart_baud() {
    return g_baud;
}
}  // namespace shim

// ── GPIO matrix, UART ───────────────────────────────────────────────────────

void esp_rom_gpio_connect_out_signal(uint32_t pin, uint32_t signal, bool inv, bool) {
    g_outs[static_cast<int>(pin)] = { static_cast<int>(signal), inv, true };
}
void esp_rom_gpio_connect_in_signal(uint32_t pin, uint32_t signal, bool) {
    g_ins[static_cast<int>(signal)] = static_cast<int>(pin);
}
esp_err_t gpio_input_enable(gpio_num_t) {
    return ESP_OK;
}
esp_err_t uart_driver_install(uart_port_t, int, int, int, void*, int) {
    if (shim::should_fail(shim::Fault::UartInstall) || g_baud) return ESP_FAIL;
    g_baud = 1;
    g_sent.clear();
    g_back.clear();
    return ESP_OK;
}
esp_err_t uart_driver_delete(uart_port_t) {
    g_baud = 0;
    return ESP_OK;
}
esp_err_t uart_param_config(uart_port_t, const uart_config_t* cfg) {
    if (shim::should_fail(shim::Fault::UartConfig)) return ESP_FAIL;
    g_baud = cfg->baud_rate;
    return ESP_OK;
}
esp_err_t uart_flush_input(uart_port_t) {
    g_back.clear();
    return ESP_OK;
}
int uart_write_bytes(uart_port_t, const void* data, size_t n) {
    const auto* p = static_cast<const uint8_t*>(data);
    g_sent.insert(g_sent.end(), p, p + n);
    return static_cast<int>(n);
}
esp_err_t uart_wait_tx_done(uart_port_t, TickType_t) {
    deliver();
    return ESP_OK;
}
int uart_read_bytes(uart_port_t, void* out, uint32_t n, TickType_t ticks) {
    deliver();
    const size_t k = n < g_back.size() ? n : g_back.size();
    if (k) std::memcpy(out, g_back.data(), k);
    g_back.erase(g_back.begin(), g_back.begin() + static_cast<long>(k));
    if (k < n) shim::advance_ms(ticks);
    return static_cast<int>(k);
}
void uart_ll_inverse_signal(uart_dev_t*, uint32_t mask) {
    if (mask) {
        deliver();
        g_after_break = true;
    }
}
void uart_ll_write_txfifo(uart_dev_t*, const uint8_t* data, uint32_t n) {
    uart_write_bytes(UART_NUM_1, data, n);
}
bool uart_ll_is_tx_idle(uart_dev_t*) {
    return true;
}

// ── DW-GDMA ─────────────────────────────────────────────────────────────────

esp_err_t dw_gdma_new_channel(const dw_gdma_channel_alloc_config_t*,
                              dw_gdma_channel_handle_t* ret_chan) {
    static dw_gdma_channel_t channel;
    if (shim::should_fail(shim::Fault::DwGdmaNew)) return ESP_FAIL;
    *ret_chan = &channel;
    return ESP_OK;
}
esp_err_t dw_gdma_channel_get_id(dw_gdma_channel_handle_t, int* channel_id) {
    *channel_id = 2;
    return ESP_OK;
}
esp_err_t dw_gdma_channel_config_transfer(dw_gdma_channel_handle_t chan,
                                          const dw_gdma_block_transfer_config_t* config) {
    chan->next = *config;
    return ESP_OK;
}
esp_err_t dw_gdma_channel_enable_ctrl(dw_gdma_channel_handle_t chan, bool) {
    const auto& t = chan->next;
    if (DW_GDMA.chen0.val.busy || t.src.addr % 64 || t.dst.addr % 64) return ESP_ERR_INVALID_STATE;
    if (shim::should_fail(shim::Fault::DwGdmaStuck)) {
        DW_GDMA.chen0.val.busy = 1u << 2;
        return ESP_OK;
    }
    std::memcpy(reinterpret_cast<void*>(t.dst.addr), reinterpret_cast<const void*>(t.src.addr),
                t.size << t.src.width);
    return ESP_OK;
}
esp_err_t dw_gdma_channel_abort(dw_gdma_channel_handle_t) {
    DW_GDMA.chen0.val.busy = 0;
    return ESP_OK;
}

// ── PARLIO, GPIO ────────────────────────────────────────────────────────────

esp_err_t parlio_new_tx_unit(const parlio_tx_unit_config_t* cfg, parlio_tx_unit_handle_t* out) {
    if (shim::should_fail(shim::Fault::ParlioNew) || g_unit) return ESP_FAIL;
    g_unit = new parlio_tx_unit_t{ *cfg, false };
    ++g_log.units_created;
    g_log.max_transfer_size = cfg->max_transfer_size;
    g_log.clk_hz            = cfg->output_clk_freq_hz;
    for (int i = 0; i < 16; ++i)
        if ((g_log.data_gpios[i] = cfg->data_gpio_nums[i]) >= 0)
            g_outs[cfg->data_gpio_nums[i]] = { PARLIO_TX_DATA0_PAD_OUT_IDX + i, false, true };
    *out = g_unit;
    return ESP_OK;
}
esp_err_t parlio_del_tx_unit(parlio_tx_unit_handle_t unit) {
    if (!unit || unit != g_unit || unit->enabled) return ESP_FAIL;  // must be disabled first
    delete g_unit;
    g_unit = nullptr;
    ++g_log.units_deleted;
    return ESP_OK;
}
esp_err_t parlio_tx_unit_enable(parlio_tx_unit_handle_t unit) {
    if (shim::should_fail(shim::Fault::ParlioEnable)) return ESP_FAIL;
    unit->enabled = true;
    return ESP_OK;
}
esp_err_t parlio_tx_unit_disable(parlio_tx_unit_handle_t unit) {
    unit->enabled = false;
    return ESP_OK;
}
esp_err_t parlio_tx_unit_transmit(parlio_tx_unit_handle_t unit, const void* payload,
                                  size_t payload_bits, const parlio_transmit_config_t* cfg) {
    if (shim::should_fail(shim::Fault::ParlioTransmit)) return ESP_FAIL;
    if (!unit->enabled || payload_bits % 16 || payload_bits / 8 > unit->cfg.max_transfer_size)
        return ESP_ERR_INVALID_ARG;
    ++g_log.transmits;
    g_log.loop        = cfg->flags.loop_transmission;
    g_log.last_buffer = payload;
    const auto* s     = static_cast<const uint16_t*>(payload);
    g_log.last_samples.assign(s, s + payload_bits / 16);
    return ESP_OK;
}

esp_err_t gpio_config(const gpio_config_t*) {
    ++g_gpio_calls;
    return ESP_OK;
}
esp_err_t gpio_reset_pin(gpio_num_t) {
    ++g_gpio_calls;
    return ESP_OK;
}
esp_err_t gpio_set_direction(gpio_num_t pin, gpio_mode_t mode) {
    ++g_gpio_calls;
    if (mode == GPIO_MODE_INPUT) g_outs[pin].enabled = false;
    return ESP_OK;
}
esp_err_t gpio_set_level(gpio_num_t pin, unsigned level) {
    ++g_gpio_calls;
    g_levels[pin] = level;
    return ESP_OK;
}
int gpio_get_level(gpio_num_t pin) {
    return g_inputs.count(pin) ? static_cast<int>(g_inputs[pin]) : 1;
}
