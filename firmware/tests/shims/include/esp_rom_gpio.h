// Host shim: the GPIO matrix, recorded (shim::gpio_out, shim::gpio_in_signal).
#pragma once
#include <cstdint>

void esp_rom_gpio_connect_out_signal(uint32_t pin, uint32_t signal, bool out_inv, bool oen_inv);
void esp_rom_gpio_connect_in_signal(uint32_t pin, uint32_t signal, bool inv);
