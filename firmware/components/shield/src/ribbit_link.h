// The pair of one output of the V2 shield through a UART, both ways in turn: one
// question, one answer. Only for the search for the cards: the images go out by
// the LED bus (led_output), eight lines at a time and faster than a UART.

#pragma once

#include "ribbit_logic.h"

namespace pixfrog::shield {

class UartLink final : public ribbit::Wire {
  public:
    // The LED bus must have let go of the pin (output::held()).
    bool open(int data_gpio, int transmit_gpio, void (*progress)(size_t cards));
    void close();

    void send(const uint8_t* frame, size_t n) override;
    ribbit::Reply ask(const uint8_t* frame, size_t n, uint8_t out[ribbit::kAnswerBytes]) override;
    void wait_ms(uint32_t ms) override;
    void found(size_t cards) override;

  private:
    void drive();
    void let_go();

    int data_                 = -1;
    int transmit_             = -1;
    void (*progress_)(size_t) = nullptr;
};

}  // namespace pixfrog::shield
