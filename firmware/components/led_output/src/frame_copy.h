// Internal: the blocks of a frame, made in the internal memory, carried to the PSRAM
// by the DW-GDMA while the next one is made. The AXI-GDMA, the other controller that
// reaches the PSRAM, has its channels taken: the bus, the screen, the DMX ports.

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace pixfrog::output {

class FrameCopy {
  public:
    // The two blocks, and the channel. Without the channel the processor copies.
    bool init();

    // Where the next block is to be made.
    uint32_t* block() const { return blocks_[turn_]; }

    // It is made: `bytes` of it go to `to`, in the PSRAM. Both on a cache line.
    void send(void* to, size_t bytes);

    // Waits for the last one.
    void finish();

    // The times a copy never ended and the processor did it again.
    uint32_t late() const { return late_; }

  private:
    void start(void* to, const void* from, size_t bytes);

    uint32_t* blocks_[2] = {};
    uint8_t turn_        = 0;
    void* channel_       = nullptr;
    int id_              = 0;
    // What is on its way; to_ null when nothing is.
    void* to_         = nullptr;
    const void* from_ = nullptr;
    size_t bytes_     = 0;
    uint32_t late_    = 0;
};

// Gives the PSRAM what the cache holds of a buffer, and forgets it: a line written
// back later would land on what the DMA has put there.
bool leave_cache(void* buffer, size_t bytes);

}  // namespace pixfrog::output
