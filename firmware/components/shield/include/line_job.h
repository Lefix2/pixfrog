// What can be asked of the cards of a RibBit line, one line at a time, and what it
// changes in the configuration of its output. On the pair of a real line, or on
// cards that are simulated.

#pragma once

#include "shield_logic.h"

namespace pixfrog::shield {

struct Job {
    enum Kind : uint8_t {
        Detect,  // who is there
        White,   // what the bars do with their white LED
    } kind;
    uint8_t output;  // 0-based
    uint64_t white;  // White: config::kWhite* of each fixture, two bits, F1 the lowest
    uint8_t mode_of(size_t fixture) const {
        return static_cast<uint8_t>(white >> (2 * fixture) & 3);
    }
};
// What `c`, asked of `output`, wants of the white LED of its bars.
Job white_job(size_t output, const config::ChannelConfig& c);
// Whether a bar does something else now.
bool has_work(const Job& white);

// Why it cannot be done now; nullptr when it can.
const char* refuse(const Job& job);
// Does it. `wire` is the pair of the output.
Search run(const Job& job, ribbit::Wire& wire);

}  // namespace pixfrog::shield
