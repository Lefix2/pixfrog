// Host shim: the DW-GDMA copies when it is started (shim::Fault::DwGdmaNew refuses
// the channel, DwGdmaStuck starts a copy that never ends).
#pragma once
#include <cstddef>
#include <cstdint>

#include "esp_err.h"

typedef struct dw_gdma_channel_t* dw_gdma_channel_handle_t;

typedef enum { DW_GDMA_BLOCK_TRANSFER_CONTIGUOUS } dw_gdma_block_transfer_type_t;
typedef enum { DW_GDMA_ROLE_MEM } dw_gdma_role_t;
typedef enum { DW_GDMA_HANDSHAKE_HW } dw_gdma_handshake_type_t;
typedef enum { DW_GDMA_FLOW_CTRL_SELF } dw_gdma_flow_controller_t;
typedef enum { DW_GDMA_BURST_MODE_INCREMENT } dw_gdma_burst_mode_t;
typedef enum { DW_GDMA_BURST_ITEMS_16 = 3 } dw_gdma_burst_items_t;
typedef enum { DW_GDMA_TRANS_WIDTH_128 = 4 } dw_gdma_transfer_width_t;

typedef struct {
    dw_gdma_block_transfer_type_t block_transfer_type;
    dw_gdma_role_t role;
    dw_gdma_handshake_type_t handshake_type;
    uint8_t num_outstanding_requests;
} dw_gdma_channel_static_config_t;
typedef struct {
    dw_gdma_channel_static_config_t src, dst;
    dw_gdma_flow_controller_t flow_controller;
    int chan_priority;
    int intr_priority;
} dw_gdma_channel_alloc_config_t;
typedef struct {
    uintptr_t addr;  // 32 bits on the P4
    dw_gdma_transfer_width_t width;
    dw_gdma_burst_mode_t burst_mode;
    dw_gdma_burst_items_t burst_items;
    uint8_t burst_len;
} dw_gdma_block_markers_side_t;
typedef struct {
    dw_gdma_block_markers_side_t src, dst;
    size_t size;  // in units of the source's width
} dw_gdma_block_transfer_config_t;

esp_err_t dw_gdma_new_channel(const dw_gdma_channel_alloc_config_t* config,
                              dw_gdma_channel_handle_t* ret_chan);
esp_err_t dw_gdma_channel_get_id(dw_gdma_channel_handle_t chan, int* channel_id);
esp_err_t dw_gdma_channel_config_transfer(dw_gdma_channel_handle_t chan,
                                          const dw_gdma_block_transfer_config_t* config);
esp_err_t dw_gdma_channel_enable_ctrl(dw_gdma_channel_handle_t chan, bool en_or_dis);
esp_err_t dw_gdma_channel_abort(dw_gdma_channel_handle_t chan);
