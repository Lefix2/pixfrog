// ESP-IDF esp_netif_net_stack.h shim: the lwIP side of a netif.
#pragma once
#include "esp_netif.h"

void* esp_netif_get_netif_impl(esp_netif_t* netif);
