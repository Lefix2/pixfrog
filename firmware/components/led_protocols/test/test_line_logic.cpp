// Host-side tests of the line calculator (line_logic.h). The expected figures
// come from another way to solve the same line: from the last fixture back up
// to the supply, by bisection on the volts of that fixture.

#include <cmath>
#include <cstdio>
#include <initializer_list>

#include "line_logic.h"

using namespace pixfrog::line;

static int g_pass = 0;
static int g_fail = 0;

#define EXPECT_NEAR(a, b, by)                                                                      \
    do {                                                                                           \
        double va = static_cast<double>(a);                                                        \
        double vb = static_cast<double>(b);                                                        \
        if (std::fabs(va - vb) <= (by)) {                                                          \
            g_pass++;                                                                              \
        } else {                                                                                   \
            g_fail++;                                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s = %g, not %g\n", __FILE__, __LINE__, #a, va, vb); \
        }                                                                                          \
    } while (0)
#define EXPECT_EQ(a, b) EXPECT_NEAR(a, b, 0)
#define EXPECT_TRUE(a) EXPECT_NEAR((a) ? 1 : 0, 1, 0)

static Line line(float ohm_km, float feeder_m, int fixtures, float watts) {
    Line l;
    l.ohm_km   = ohm_km;
    l.feeder_m = feeder_m;
    l.fixtures = fixtures;
    l.full_w   = watts;
    return l;
}
static Line direct(float volts, float ohm_km, float feeder_m, int fixtures, float watts) {
    Line l      = line(ohm_km, feeder_m, fixtures, watts);
    l.volts     = volts;
    l.converter = false;
    return l;
}

static void test_solve_agrees_with_the_line_solved_backwards() {
    const struct {
        Line l;
        float v_last, amps, loss_w, v_first;
    } known[] = {
        { line(9.75f, 5, 8, 43.2f), 46.6989f, 7.8421f, 8.6303f, 47.2354f },
        { line(7.98f, 20, 10, 36), 44.6530f, 8.5553f, 26.7083f, 45.2691f },
        { line(19.5f, 20, 8, 36), 41.2287f, 7.3825f, 47.2017f, 42.2417f },
        { line(7.98f, 20, 18, 18), 44.4424f, 7.8111f, 24.8790f, 45.5067f },
        { line(15.3908f, 20, 9, 36), 41.9654f, 8.1619f, 46.2189f, 42.9753f },
        { line(9.75f, 60, 10, 43.2f), 26.9395f, 16.7318f, 343.3916f, 28.4237f },
    };
    for (const auto& k : known) {
        const Load at = solve(k.l, 1);
        EXPECT_TRUE(at.holds);
        EXPECT_NEAR(last_volts(k.l, at), k.v_last, 0.01);
        EXPECT_NEAR(at.v[0], k.v_first, 0.01);
        EXPECT_NEAR(at.amps, k.amps, 0.005);
        // What leaves the supply is what the fixtures take and the cable keeps.
        EXPECT_NEAR(at.source_w, k.loss_w + k.l.fixtures * (fixture_watts(k.l, 1) + k.l.card_w),
                    0.2);
    }
}

// By hand: 4 × 24 W at 12 V, 2 A each, over 10 mΩ/m. 8 A in the 3 m feed cable,
// then 6, 4 and 2 A in the metres after it.
static void test_leds_straight_on_the_line_take_the_same_amps_at_any_volts() {
    Line l  = direct(12, 10, 3, 4, 24);
    Load at = solve(l, 1);
    EXPECT_TRUE(at.holds);
    EXPECT_NEAR(at.amps, 8, 1e-4);
    EXPECT_NEAR(at.source_w, 96, 1e-3);
    EXPECT_NEAR(at.v[0], 12 - 8 * 0.06, 1e-4);
    EXPECT_NEAR(last_volts(l, at), 12 - 8 * 0.06 - (6 + 4 + 2) * 0.02, 1e-4);
    // The same watts at twice the volts: half the amps, half the volts lost.
    l.volts = 24;
    at      = solve(l, 1);
    EXPECT_NEAR(at.amps, 4, 1e-4);
    EXPECT_NEAR(24 - last_volts(l, at), 0.36, 1e-4);
    // No converter: nothing lost in it, no card.
    EXPECT_NEAR(fixture_watts(l, 1), 24, 1e-5);
    l.converter = true;
    EXPECT_TRUE(solve(l, 1).amps > 4.1f);
}

static void test_a_line_that_no_cable_can_feed() {
    const Line l  = line(9.75f, 120, 10, 43.2f);
    const Load at = solve(l, 1);
    EXPECT_TRUE(!at.holds);
    EXPECT_EQ(over(l, Limits{}, 1, at), kFails);
    EXPECT_TRUE(!fits(l, Limits{}, 1));
    EXPECT_TRUE(!solve(direct(5, 39, 30, 4, 20), 1).holds);
}

static void test_over_names_each_limit() {
    const Limits max;
    const auto bits = [&](const Line& l) { return over(l, max, 1, solve(l, 1)); };
    EXPECT_EQ(bits(line(9.75f, 5, 8, 43.2f)), 0);
    EXPECT_EQ(bits(line(7.98f, 20, 10, 36)), kSupply);
    EXPECT_EQ(bits(line(19.5f, 20, 8, 36)), kDrop);
    EXPECT_EQ(bits(line(9.75f, 5, 1, 77.8f)), kFixture);
    EXPECT_EQ(bits(direct(12, 1.91f, 1, 10, 26)), kCable);
    EXPECT_EQ(bits(direct(5, 1.91f, 1, 10, 40)), kSupply | kCable | kDrop);
    // No limit of its own on a fixture.
    Limits free    = max;
    free.fixture_w = 0;
    EXPECT_TRUE(fits(line(9.75f, 5, 1, 77.8f), free, 1));
}

static void test_the_ceiling_is_the_last_level_that_holds() {
    const Limits max;
    EXPECT_EQ(ceiling(line(9.75f, 5, 8, 43.2f), max), 1);
    for (const Line& l : { line(9.75f, 5, 10, 43.2f),         // the supply
                           line(9.75f, 5, 4, 77.8f),          // the fixtures
                           line(13.3f, 90, 4, 43.2f),         // the volts
                           direct(12, 7.98f, 1, 10, 30) }) {  // the copper
        const float c = ceiling(l, max);
        EXPECT_TRUE(c > 0.3f && c < 0.9f);
        EXPECT_TRUE(fits(l, max, c));
        EXPECT_TRUE(!fits(l, max, c + 0.001f));
    }
    // The LEDs take something even black: enough of them, and that is too much.
    EXPECT_EQ(ceiling(line(9.75f, 5, kFixturesMax, 43.2f), max), -1);
}

static void test_most_fixtures_and_longest_feeder_are_the_edge() {
    const Limits max;
    Line l = line(9.75f, 5, 3, 43.2f);
    EXPECT_EQ(most_fixtures(l, max), 8);
    l.fixtures      = 8;
    const float far = longest_feeder(l, max);
    EXPECT_TRUE(far > 5);
    l.feeder_m = far;
    EXPECT_TRUE(fits(l, max, 1));
    l.feeder_m = far + 0.1f;
    EXPECT_TRUE(!fits(l, max, 1));
    l.fixtures = 9;
    EXPECT_EQ(longest_feeder(l, max), -1);
    l.full_w = 77.8f;
    EXPECT_EQ(most_fixtures(l, max), 0);
    EXPECT_EQ(longest_feeder(line(0.1f, 5, 1, 10), max, 50), 50);
    EXPECT_EQ(most_fixtures(line(0.1f, 1, 1, 4), max), kFixturesMax);
}

static void test_odd_numbers_of_fixtures() {
    Line l = line(9.75f, 5, 0, 43.2f);
    EXPECT_EQ(solve(l, 1).amps, 0);
    EXPECT_EQ(last_volts(l, solve(l, 1)), 48);
    EXPECT_TRUE(fits(l, Limits{}, 1));
    l.fixtures = -3;
    EXPECT_EQ(fixtures_of(l), 0);
    l.fixtures = 1000;
    EXPECT_EQ(fixtures_of(l), kFixturesMax);
    l.feeder_m = NAN;
    EXPECT_TRUE(!solve(l, 1).holds);
}

int main() {
    test_solve_agrees_with_the_line_solved_backwards();
    test_leds_straight_on_the_line_take_the_same_amps_at_any_volts();
    test_a_line_that_no_cable_can_feed();
    test_over_names_each_limit();
    test_the_ceiling_is_the_last_level_that_holds();
    test_most_fixtures_and_longest_feeder_are_the_edge();
    test_odd_numbers_of_fixtures();
    std::printf("line_logic: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
