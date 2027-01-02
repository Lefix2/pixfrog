// The blocks of a frame put end to end, as they stand in the PSRAM.

#pragma once

#include <vector>

#include "frame_encoder.h"

inline std::vector<uint16_t> whole_frame(const std::vector<pixfrog::led::ChannelDesc>& descs,
                                         const std::vector<const uint8_t*>& pixels, size_t samples,
                                         const std::vector<pixfrog::led::LineBytes>& lines = {}) {
    using pixfrog::led::FrameEncoder;
    static FrameEncoder encoder;  // one for all the frames, as in the box
    std::vector<uint16_t> out;
    encoder.begin(descs.data(), pixels.data(), descs.size(), lines.data(), lines.size());
    while (out.size() < samples) {
        std::vector<uint32_t> block(FrameEncoder::kBlockSamples / 2 + 1, 0xA5A5A5A5u);
        encoder.block(block.data());
        // A block writes all of itself and nothing else.
        if (block.back() != 0xA5A5A5A5u) return {};
        block.pop_back();
        for (const uint32_t w : block) {
            out.push_back(static_cast<uint16_t>(w));
            out.push_back(static_cast<uint16_t>(w >> 16));
        }
    }
    out.resize(samples);
    return out;
}
