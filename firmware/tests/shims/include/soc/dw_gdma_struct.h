// Host shim: the register that says which channels are busy.
#pragma once
#include <cstdint>

// Whoever waits on it spends time.
struct DwGdmaChannels {
    uint32_t busy = 0;
    operator uint32_t() const;
};
struct dw_gdma_dev_t {
    struct {
        DwGdmaChannels val;
    } chen0;
};
extern dw_gdma_dev_t DW_GDMA;
