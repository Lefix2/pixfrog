#include "frame_copy.h"

#include <cstring>

#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_private/dw_gdma.h"
#include "esp_timer.h"
#include "soc/dw_gdma_struct.h"

#include "frame_encoder.h"

namespace pixfrog::output {

namespace {
constexpr const char* TAG        = "FRAME_COPY";
constexpr size_t kBlockBytes     = led::FrameEncoder::kBlockSamples * sizeof(uint16_t);
constexpr size_t kCacheLine      = 128;   // 64 or 128 B on the P4
constexpr size_t kItemBytes      = 16;    // 128 bits at a time
constexpr int64_t kLongestCopyUs = 2000;  // one takes 8 µs
static_assert(kBlockBytes % kCacheLine == 0);

dw_gdma_channel_handle_t handle(void* channel) {
    return static_cast<dw_gdma_channel_handle_t>(channel);
}
}  // namespace

bool leave_cache(void* buffer, size_t bytes) {
    return esp_cache_msync(buffer, bytes,
                           ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE) ==
           ESP_OK;
}

bool FrameCopy::init() {
    if (!blocks_[0]) {
        blocks_[0] = static_cast<uint32_t*>(heap_caps_aligned_calloc(
            kCacheLine, 2, kBlockBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
        if (!blocks_[0]) {
            ESP_LOGE(TAG, "no internal memory for the blocks");
            return false;
        }
        blocks_[1] = blocks_[0] + kBlockBytes / sizeof(uint32_t);
    }
    if (channel_) return true;

    dw_gdma_channel_alloc_config_t cfg{};
    cfg.src.block_transfer_type      = DW_GDMA_BLOCK_TRANSFER_CONTIGUOUS;
    cfg.src.role                     = DW_GDMA_ROLE_MEM;
    cfg.src.handshake_type           = DW_GDMA_HANDSHAKE_HW;
    cfg.src.num_outstanding_requests = 5;
    cfg.dst                          = cfg.src;
    cfg.flow_controller              = DW_GDMA_FLOW_CTRL_SELF;
    dw_gdma_channel_handle_t channel = nullptr;
    const esp_err_t err              = dw_gdma_new_channel(&cfg, &channel);
    if (err != ESP_OK || dw_gdma_channel_get_id(channel, &id_) != ESP_OK)
        ESP_LOGW(TAG, "no DMA channel (%s): the processor copies", esp_err_to_name(err));
    else
        channel_ = channel;
    return true;
}

void FrameCopy::start(void* to, const void* from, size_t bytes) {
    to_    = to;
    from_  = from;
    bytes_ = bytes;
    dw_gdma_block_transfer_config_t t{};
    t.src.addr        = reinterpret_cast<uintptr_t>(from);
    t.src.width       = DW_GDMA_TRANS_WIDTH_128;
    t.src.burst_mode  = DW_GDMA_BURST_MODE_INCREMENT;
    t.src.burst_items = DW_GDMA_BURST_ITEMS_16;
    t.src.burst_len   = 16;
    t.dst             = t.src;
    t.dst.addr        = reinterpret_cast<uintptr_t>(to);
    t.size            = bytes / kItemBytes;
    dw_gdma_channel_config_transfer(handle(channel_), &t);
    dw_gdma_channel_enable_ctrl(handle(channel_), true);
}

void FrameCopy::finish() {
    if (!to_) return;
    const int64_t since = esp_timer_get_time();
    while (DW_GDMA.chen0.val & (1u << id_)) {
        if (esp_timer_get_time() - since < kLongestCopyUs) continue;
        dw_gdma_channel_abort(handle(channel_));
        std::memcpy(to_, from_, bytes_);
        leave_cache(to_, bytes_);
        ++late_;
        break;
    }
    to_ = nullptr;
}

void FrameCopy::send(void* to, size_t bytes) {
    uint32_t* from  = blocks_[turn_];
    turn_          ^= 1;
    // What the processor has just written is in its cache.
    const bool ready = channel_ &&
                       esp_cache_msync(from, kBlockBytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M) == ESP_OK;
    finish();  // the block before: its memory is the next to be written
    if (ready) {
        start(to, from, bytes);
        return;
    }
    std::memcpy(to, from, bytes);
    leave_cache(to, bytes);
}

}  // namespace pixfrog::output
