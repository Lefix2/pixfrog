// The frame of the LED bus, made a block at a time.
//
// All the outputs advance together: a block is complete when it leaves, and the
// next one starts where each of them stopped. It is small enough for the internal
// memory, where a store costs a cycle, whatever the length of the frame; only
// finished samples go to the PSRAM, which takes them ten times slower
// (led_output). In a block, one sweep per timing: the first one stores, the others
// are OR-ed over it.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <optional>

#include "led_protocols.h"

namespace pixfrog::led {

constexpr size_t kMaxBusLines = 8;

// A RibBit line: what goes out on it, and where.
struct LineBytes {
    const uint8_t* bytes;
    size_t count;
    uint8_t bus_bit;
    uint32_t baud;  // ribbit::kFastBaud or kSlowBaud
};

class FrameEncoder {
  public:
    // Whole bytes of a strip at 20 samples a bit, whole steps of a line: only the
    // other timings have a byte across two blocks.
    static constexpr size_t kBlockSamples = 1920;

    // Starts a frame. The descriptions, the pixels and the bytes are read until its
    // last block. An output that is off, a line, an output without pixels (null)
    // take no part in it; the lines come with their bytes, each on a bit that no
    // strip uses.
    void begin(const ChannelDesc* descs, const uint8_t* const* pixels, size_t channels,
               const LineBytes* lines = nullptr, size_t line_count = 0);

    // The next kBlockSamples samples, two to a word, the first in the low half. Once
    // everything is said the strips stay at 0, their reset, and the lines at 1.
    void block(uint32_t* out);

  private:
    static constexpr size_t kLanes    = 8;        // outputs on the bus
    static constexpr size_t kMaxSpill = 256 / 2;  // words of the longest byte: 500 kHz

    // Where a strip has got to. Its lane is its bit in the bytes put side by side.
    struct Strip {
        const ChannelDesc* desc;
        std::optional<Walk> walk;
        const uint8_t* pixels;
        uint32_t left;  // bytes to send
        uint32_t tail;  // of which the end frame of a clocked one
        uint16_t led;   // the next one to load
        uint16_t clock;
        uint8_t lead;  // bytes of start frame left
        uint8_t at, per_led;
        uint8_t bytes[4];
    };
    struct Group;
    using Sweep = void (FrameEncoder::*)(Group&, uint32_t*);
    // The strips of one sweep: the same timing.
    struct Group {
        Sweep sweep;
        uint32_t samples;  // what it has to say, to find the longest
        uint16_t at;       // where its next byte starts, in the block to come
        uint16_t t0h, t1h, bit;
        uint8_t n;
        uint8_t of[kLanes];
    };
    // The bits of a line, 20 ticks at a time (encoder_ribbit.cpp).
    struct Line {
        const uint8_t* p;
        const uint8_t* end;
        uint8_t lane;
        uint8_t lead, leads;
        bool slow;
        uint32_t next();
    };

    void add(const ChannelDesc& d, const uint8_t* pixels);
    void load(Strip& s);
    uint8_t next_byte(Strip& s);
    uint8_t next_clocked_byte(Strip& s);
    template <typename Next>
    uint32_t side_by_side(Group& g, Next next, uint32_t& first, uint32_t& last);
    template <unsigned kT0, unsigned kT1, unsigned kBit, bool kStore>
    void sweep_strips(Group& g, uint32_t* out);
    template <bool kStore> void sweep_clocked(Group& g, uint32_t* out);
    template <bool kStore>
    void put_across(uint32_t* out, size_t at, const uint32_t* byte, size_t samples);
    static Sweep sweep_for(const Group& g, bool store);
    void sweep_lines(uint32_t* out);
    void start_line(Line& line, const LineBytes& l);

    Strip strips_[kLanes];
    Group groups_[kLanes];
    Line lines_[kMaxBusLines];
    size_t n_strips_ = 0, n_groups_ = 0, n_lines_ = 0;
    uint16_t word_[256];  // the bus, for the lanes that are at 1
    // The end of a byte that the block had no room for. Two, for a block reads the
    // one of the block before and fills its own; all 0 when read.
    uint32_t spill_[2][kMaxSpill] = {};
    uint8_t turn_                 = 0;
};

}  // namespace pixfrog::led
