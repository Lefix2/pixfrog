// Host stand-in for the shield component: the real jobs on simulated lines
// (sim_line.h), done at once.

#include "shield.h"
#include "sim_line.h"

namespace pixfrog::shield {

namespace {
Search g_search{};

const char* do_now(const Job& job) {
    if (const char* why = refuse(job)) return why;
    SimLine line(job.output, nullptr, nullptr);
    g_search = run(job, line);
    return nullptr;
}
}  // namespace

const char* detect(size_t output) {
    return do_now({ Job::Detect, static_cast<uint8_t>(output), 0 });
}

const char* write_bars(size_t output, const config::ChannelConfig& c) {
    const Job job = white_job(output, c);
    return led::is_line(c.protocol) && has_work(job) ? do_now(job) : nullptr;
}

Search last_search() {
    return g_search;
}

}  // namespace pixfrog::shield
