// What a line of fixtures takes from its supply: the supply, a feed cable, then
// the fixtures one after the other, each fed by the one before. Worked out
// before a show, never during it. Pure math, no IDF.
#pragma once

namespace pixfrog::line {

constexpr int kFixturesMax = 64;

struct Line {
    float volts    = 48.0f;
    float ohm_km   = 9.75f;  // of one conductor
    float feeder_m = 5.0f;   // the supply to the first fixture
    float step_m   = 1.0f;   // a fixture to the next
    int fixtures   = 8;
    float full_w   = 43.2f;  // what the LEDs of a fixture take, all at full…
    float dark_w   = 5.8f;   // …and all black: their chips never sleep
    // A converter in each fixture takes constant power: the lower its volts,
    // the more amps. LEDs straight on the line take the same amps at any volts.
    bool converter   = true;
    float efficiency = 0.95f;  // of that converter
    float card_w     = 0.5f;   // of the card of the fixture, on the volts of the line
};

struct Limits {
    float supply_w  = 384.0f;
    float cable_a   = 20.0f;  // what the copper carries without heating
    float drop      = 0.10f;  // of the volts, at the last fixture
    float fixture_w = 48.0f;  // into the LEDs of one, or its converter; 0: none
};

// What stops a line, as bits: the limits, or kFails when the cable cannot carry
// that much at all and the volts collapse.
constexpr unsigned kSupply = 1, kCable = 2, kDrop = 4, kFixture = 8, kFails = 16;

struct Load {
    bool holds = false;  // the rest means nothing otherwise
    float amps = 0, source_w = 0;
    float v[kFixturesMax] = {};  // at each fixture
};

constexpr int fixtures_of(const Line& l) {
    return l.fixtures < 0 ? 0 : l.fixtures > kFixturesMax ? kFixturesMax : l.fixtures;
}

// Into a fixture with its LEDs at `level`, 0 to 1 of full, its card left out.
constexpr float fixture_watts(const Line& l, float level) {
    return (l.dark_w + level * (l.full_w - l.dark_w)) / (l.converter ? l.efficiency : 1.0f);
}

constexpr float last_volts(const Line& l, const Load& at) {
    return fixtures_of(l) > 0 ? at.v[fixtures_of(l) - 1] : l.volts;
}

// From no drop at all the volts only go down, to the ones the line settles at.
// Under half the supply there are none: past that point, more amps bring less
// power to a converter, and no LED lights.
inline Load solve(const Line& l, float level) {
    Load out;
    const int n       = fixtures_of(l);
    const float watts = fixture_watts(l, level) + (l.converter ? l.card_w : 0.0f);
    const float ohm_m = 2.0f * l.ohm_km / 1000.0f;  // there and back
    const auto takes  = [&](int i) { return watts / (l.converter ? out.v[i] : l.volts); };
    for (int i = 0; i < n; ++i)
        out.v[i] = l.volts;
    for (int round = 0; round < 500; ++round) {
        out.amps = 0;
        for (int i = 0; i < n; ++i)
            out.amps += takes(i);
        float amps = out.amps, at = l.volts, moved = 0;
        for (int i = 0; i < n; ++i) {
            const float took  = takes(i);
            at               -= amps * ohm_m * (i == 0 ? l.feeder_m : l.step_m);
            amps             -= took;
            if (!(at >= l.volts / 2)) return out;
            if (out.v[i] - at > moved) moved = out.v[i] - at;
            out.v[i] = at;
        }
        if (moved < 1e-4f) {
            out.source_w = l.volts * out.amps;
            out.holds    = true;
            return out;
        }
    }
    return out;
}

// What stops a line at `level`: 0, it holds.
inline unsigned over(const Line& l, const Limits& max, float level, const Load& at) {
    unsigned bits = max.fixture_w > 0 && fixture_watts(l, level) > max.fixture_w ? kFixture : 0;
    if (!at.holds) return bits | kFails;
    if (at.source_w > max.supply_w) bits |= kSupply;
    if (at.amps > max.cable_a) bits |= kCable;
    if (last_volts(l, at) < l.volts * (1 - max.drop)) bits |= kDrop;
    return bits;
}
inline bool fits(const Line& l, const Limits& max, float level) {
    return over(l, max, level, solve(l, level)) == 0;
}

// The highest level the line holds with every LED of every fixture at it: 1, no
// need to dim. Negative: not even black.
inline float ceiling(const Line& l, const Limits& max) {
    if (fits(l, max, 1)) return 1;
    if (!fits(l, max, 0)) return -1;
    float low = 0, high = 1;
    for (int i = 0; i < 16; ++i) {
        const float mid                  = (low + high) / 2;
        (fits(l, max, mid) ? low : high) = mid;
    }
    return low;
}

// The most fixtures like these the supply and the cable hold at full.
inline int most_fixtures(Line l, const Limits& max) {
    for (l.fixtures = 1; l.fixtures <= kFixturesMax && fits(l, max, 1); ++l.fixtures) {}
    return l.fixtures - 1;
}

// The longest feed cable with all of them at full, in metres, up to `most`.
// Negative: none, however short.
inline float longest_feeder(Line l, const Limits& max, float most = 500) {
    l.feeder_m = most;
    if (fits(l, max, 1)) return most;
    l.feeder_m = 0;
    if (!fits(l, max, 1)) return -1;
    float low = 0, high = most;
    for (int i = 0; i < 20; ++i) {
        l.feeder_m                     = (low + high) / 2;
        (fits(l, max, 1) ? low : high) = l.feeder_m;
    }
    return low;
}

}  // namespace pixfrog::line
