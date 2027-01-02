// lwIP AutoIP → a search for a link-local address that shim::autoip_found()
// ends (tests/shims/src/boot.cpp). As in lwIP, it is the ACD client that puts
// the address on the netif: autoip_stop() alone does not hold it back.
#pragma once
#include "esp_err.h"

struct netif;
struct acd {
    bool running;
};
struct autoip {
    struct acd acd;
};
struct autoip* netif_autoip_data(struct netif* netif);
int autoip_stop(struct netif* netif);
int acd_stop(struct acd* acd);
