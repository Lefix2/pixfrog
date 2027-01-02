#include "line_job.h"

#include "config_store.h"
#include "dmx_manager.h"

namespace pixfrog::shield {

namespace {

// 560 bytes: not for the stack. One job at a time.
ribbit::Line g_line;

Search outcome(const Job& job, Step step, ribbit::Found found, const char* why) {
    Search s{};
    s.step    = step;
    s.output  = job.output;
    s.cards   = g_line.count;
    s.setting = job.kind != Job::Detect;
    s.found   = found;
    s.why     = why;
    return s;
}

Search detect_cards(const Job& job, ribbit::Wire& wire) {
    Search s = outcome(job, Step::Done, ribbit::find_cards(wire, g_line), nullptr);
    s.cards  = g_line.count;
    if (!g_line.count) return s;
    config::ScopedLock lock;
    config::ChannelConfig c = config::get_channel(job.output);
    // Changed in the meantime: the cards are not written over a strip.
    if (!led::is_line(c.protocol)) return s;
    s.setup = configure(g_line, c);
    config::set_line(job.output, g_line);
    config::set_channel(job.output, c);
    dmx::mark_channel_dirty(job.output);
    return s;
}

// Calls visit(card, mode) for each bar of `line` whose white LED does not do yet
// what the job asks.
template <typename Visit> void each_change(const Job& job, const ribbit::Line& line, Visit visit) {
    for (size_t f = 0; f < config::kMaxFixtures; ++f) {
        const int i = ribbit::card_of_bar(line, f);
        if (i < 0) return;
        const ribbit::Card& c = line.cards[i];
        if (ribbit::has_white(c) && ribbit::white_mode(c) != job.mode_of(f))
            visit(static_cast<size_t>(i), job.mode_of(f));
    }
}

Search set_white(const Job& job, ribbit::Wire& wire) {
    g_line       = config::get_line(job.output);
    bool refused = false;
    each_change(job, g_line, [&](size_t card, uint8_t mode) {
        if (!ribbit::set_white(wire, g_line, card, mode)) refused = true;
    });
    config::set_line(job.output, g_line);
    return outcome(job, refused ? Step::Failed : Step::Done, ribbit::Found::Cards,
                   refused ? "a card did not take it: run Autodetect again" : nullptr);
}

}  // namespace

Job white_job(size_t output, const config::ChannelConfig& c) {
    static_assert(config::kMaxFixtures <= 32 && config::kWhiteCount <= 4, "two bits a fixture");
    Job job{ Job::White, static_cast<uint8_t>(output < 255 ? output : 255), 0 };
    for (size_t f = 0; f < config::kMaxFixtures; ++f)
        job.white |= uint64_t{ c.fixtures[f].white } << (2 * f);
    return job;
}

bool has_work(const Job& white) {
    bool any = false;
    each_change(white, config::get_line(white.output), [&](size_t, uint8_t) { any = true; });
    return any;
}

const char* refuse(const Job& job) {
    if (!config::shield_v2()) return "needs the V2 shield";
    if (job.output >= config::kNumChannels) return "no such output";
    if (!led::is_line(config::get_channel(job.output).protocol))
        return "the protocol of the output is not RibBit";
    return nullptr;
}

Search run(const Job& job, ribbit::Wire& wire) {
    return job.kind == Job::Detect ? detect_cards(job, wire) : set_white(job, wire);
}

}  // namespace pixfrog::shield
