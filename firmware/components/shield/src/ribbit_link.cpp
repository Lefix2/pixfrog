#include "ribbit_link.h"

#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_rom_gpio.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/uart_ll.h"
#include "soc/gpio_pins.h"
#include "soc/gpio_sig_map.h"

namespace pixfrog::shield {

namespace {

constexpr const char* TAG       = "RIBBIT";
constexpr uart_port_t kPort     = UART_NUM_1;
constexpr int kTxSignal         = UART1_TXD_PAD_OUT_IDX;
constexpr int kRxSignal         = UART1_RXD_PAD_IN_IDX;
constexpr uint32_t kBitsPerUs   = ribbit::kSlowBaud / 1'000'000;
constexpr uint32_t kBreakUs     = ribbit::kBreakBits / kBitsPerUs;
constexpr uint32_t kMarkUs      = ribbit::kMarkBits / kBitsPerUs;
constexpr uint32_t kListenMs    = 3;  // forty cards deep, an answer is over in 1 ms
constexpr size_t kHeardAsNoise  = 4;  // bytes: less is the line that turned round
constexpr uint32_t kLastBitUs   = 100;
constexpr uint32_t kTurnRoundUs = 3;  // the cards drive 10 us after the frame

portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;

void send_break() {
    uart_dev_t* hw = UART_LL_GET_HW(kPort);
    uart_ll_inverse_signal(hw, UART_SIGNAL_TXD_INV);
    esp_rom_delay_us(kBreakUs);
    uart_ll_inverse_signal(hw, UART_SIGNAL_INV_DISABLE);
    esp_rom_delay_us(kMarkUs);
}

}  // namespace

bool UartLink::open(int data_gpio, int transmit_gpio, void (*progress)(size_t)) {
    data_     = data_gpio;
    transmit_ = transmit_gpio;
    progress_ = progress;
    uart_config_t cfg{};
    cfg.baud_rate  = static_cast<int>(ribbit::kSlowBaud);
    cfg.data_bits  = UART_DATA_8_BITS;
    cfg.parity     = UART_PARITY_DISABLE;
    cfg.stop_bits  = UART_STOP_BITS_1;
    cfg.flow_ctrl  = UART_HW_FLOWCTRL_DISABLE;
    cfg.source_clk = UART_SCLK_DEFAULT;
    if (uart_driver_install(kPort, 256, 0, 0, nullptr, 0) != ESP_OK) {
        ESP_LOGE(TAG, "no UART for the search");
        return false;
    }
    if (uart_param_config(kPort, &cfg) != ESP_OK) {
        uart_driver_delete(kPort);
        return false;
    }
    gpio_input_enable(static_cast<gpio_num_t>(data_));
    esp_rom_gpio_connect_in_signal(GPIO_MATRIX_CONST_ONE_INPUT, kRxSignal, false);
    drive();
    return true;
}

void UartLink::close() {
    let_go();
    esp_rom_gpio_connect_in_signal(GPIO_MATRIX_CONST_ONE_INPUT, kRxSignal, false);
    uart_driver_delete(kPort);
}

// TXEN2 first: it closes the way back, which drives the same pin.
void UartLink::drive() {
    gpio_set_level(static_cast<gpio_num_t>(transmit_), 1);
    esp_rom_delay_us(1);
    esp_rom_gpio_connect_out_signal(static_cast<uint32_t>(data_), kTxSignal, false, false);
}

// The pull-up of the pin holds 1 until the way back opens.
void UartLink::let_go() {
    gpio_set_direction(static_cast<gpio_num_t>(data_), GPIO_MODE_INPUT);
    gpio_set_level(static_cast<gpio_num_t>(transmit_), 0);
}

void UartLink::send(const uint8_t* frame, size_t n) {
    drive();
    esp_rom_delay_us(ribbit::kPauseUs);
    send_break();
    uart_write_bytes(kPort, frame, n);
    uart_wait_tx_done(kPort, pdMS_TO_TICKS(10));
}

ribbit::Reply UartLink::ask(const uint8_t* frame, size_t n, uint8_t out[ribbit::kAnswerBytes]) {
    if (n > UART_HW_FIFO_LEN(kPort)) return ribbit::Reply::Silence;
    uart_dev_t* hw = UART_LL_GET_HW(kPort);
    esp_rom_gpio_connect_in_signal(GPIO_MATRIX_CONST_ONE_INPUT, kRxSignal, false);
    uart_flush_input(kPort);
    drive();
    esp_rom_delay_us(ribbit::kPauseUs);

    // From the BREAK to the release nothing may come between: about 30 us.
    portENTER_CRITICAL(&g_mux);
    send_break();
    uart_ll_write_txfifo(hw, frame, static_cast<uint32_t>(n));
    for (uint32_t us = 0; us < kLastBitUs && !uart_ll_is_tx_idle(hw); ++us)
        esp_rom_delay_us(1);
    let_go();
    esp_rom_delay_us(kTurnRoundUs);
    esp_rom_gpio_connect_in_signal(static_cast<uint32_t>(data_), kRxSignal, false);
    portEXIT_CRITICAL(&g_mux);

    // One byte for the BREAK of the answer, when the UART keeps one.
    uint8_t heard[2 * ribbit::kAnswerBytes];
    int got = uart_read_bytes(kPort, heard, ribbit::kAnswerBytes, pdMS_TO_TICKS(kListenMs));
    if (got < 0) got = 0;
    if (static_cast<size_t>(got) == ribbit::kAnswerBytes &&
        !ribbit::find_answer(heard, static_cast<size_t>(got), frame[3], out)) {
        const int more = uart_read_bytes(kPort, heard + got, sizeof(heard) - ribbit::kAnswerBytes,
                                         pdMS_TO_TICKS(1));
        if (more > 0) got += more;
    }
    if (ribbit::find_answer(heard, static_cast<size_t>(got), frame[3], out))
        return ribbit::Reply::Good;
    return static_cast<size_t>(got) >= kHeardAsNoise ? ribbit::Reply::Noise
                                                     : ribbit::Reply::Silence;
}

void UartLink::wait_ms(uint32_t ms) {
    vTaskDelay(pdMS_TO_TICKS(ms));
}

void UartLink::found(size_t cards) {
    if (progress_) progress_(cards);
}

}  // namespace pixfrog::shield
