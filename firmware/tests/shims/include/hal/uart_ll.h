// Host shim: the few UART registers the RibBit link writes itself.
#pragma once
#include <cstdint>

struct uart_dev_t;
#define UART_LL_GET_HW(port) (static_cast<uart_dev_t*>(nullptr))
enum { UART_SIGNAL_INV_DISABLE = 0, UART_SIGNAL_TXD_INV = 1 << 5 };

void uart_ll_inverse_signal(uart_dev_t* hw, uint32_t mask);
void uart_ll_write_txfifo(uart_dev_t* hw, const uint8_t* data, uint32_t n);
bool uart_ll_is_tx_idle(uart_dev_t* hw);
