// board_logic — what plays where: the scene or the live look on each output,
// the plays on fixture groups, what the live controls ride on top of them, and
// what somebody holds down.
//
// Three sources can ask for the same output — the desk, the live controls (OSC
// and what is done by hand) and the pixels it receives — and config::outranks
// says which one wins: a look knows whether the desk started it, a start from
// below leaves the looks above alone, and the pixels cover the looks they
// outrank for as long as they arrive.
//
// It has no lock and no clock of its own: dmx_manager.cpp keeps one Board under
// its lock and draws every frame from a copy, with the holds applied to it. A
// hold therefore leaves no trace when it ends — the board under it never moved.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>

#include "config_store.h"
#include "dmx_logic.h"
#include "dmx_manager.h"
#include "effect_override.h"

namespace pixfrog::dmx::logic {

constexpr size_t kMaxPlays    = 16;
constexpr size_t kMaxHolds    = 8;
constexpr uint16_t kNoFadeReq = 0xFFFF;
constexpr int8_t kNoScene     = -1;  // the live input; a free play slot

// The start of a live look on a place that shows nothing.
constexpr config::ScenePart kSteadyPart{
    0, config::kSteadyEffect, config::kFixtureModeEach, 0, {}
};

// When a change happens and how long it takes. 0 is at once: a scene cuts in,
// a colour that is dragged follows the hand — inside whatever fade is still
// running, unless `cut` ends that too.
struct Fade {
    uint32_t now;  // ms
    uint16_t ms;
    bool cut = false;
};

// The time the effects move on, in 1/65536 ms: the wall clock's at first, then
// at the tempo's pace from where it was. To lose time it waits, as motions that
// go back show; held, it goes back at once, as the wait would never end. A jump
// puts every motion in step with it again.
struct ShowClock {
    static constexpr uint64_t kBeat = 500ull << 16;  // at 120 BPM
    static constexpr uint64_t kJump = 100ull << 16;  // a wait longer than this is a jump

    uint64_t q16  = 0;
    uint64_t wall = 0;         // ms: the wall clock it was last brought to
    uint64_t wait = 0;         // still to lose
    uint32_t pace = 1u << 16;  // its ms to one of the wall clock, 0 = held
    int64_t flash = 0;         // ms from the wall clock to the one the strobes flash on
    bool runs     = false;
    bool jumped   = false;  // the motions are still where they were before

    uint64_t ms() const { return q16 >> 16; }

    void run_to(uint64_t now) {
        if (!runs || now < wall) {
            q16  = now << 16;
            wait = 0;
        } else {
            const uint64_t step  = (now - wall) * pace;
            const uint64_t lost  = step < wait ? step : wait;
            wait                -= lost;
            q16                 += step - lost;
        }
        runs = true;
        wall = now;
    }

    void jump_to(uint64_t at) {
        q16    = at;
        wait   = 0;
        jumped = true;
    }

    // A beat falls now: on the nearest one.
    void beat() { jump_to((q16 + kBeat / 2) / kBeat * kBeat); }

    // The clocks of another box, now.
    void keep(uint64_t show_ms, uint64_t flash_ms) {
        flash              = static_cast<int64_t>(flash_ms - wall);
        const uint64_t at  = show_ms << 16;
        const uint64_t off = at > q16 ? at - q16 : q16 - at;
        if (off > kJump) return jump_to(at);
        wait = at < q16 && pace ? off : 0;
        if (!wait) q16 = at;
    }
};

// What an output shows.
struct Look {
    int8_t scene           = kNoScene;     // of the list, kLiveLook, or the live input
    config::ScenePart part = kSteadyPart;  // kLiveLook: what the ride starts from
    EffectOverride ride;                   // what the live controls ask of it
    bool desk    = false;                  // the desk started it
    bool covered = false;                  // the pixels show in its place (Board::show)

    bool shows_pixels() const { return scene == kNoScene || covered; }
};

// A scene, or a live look, running along a fixture group.
struct Play {
    int8_t scene           = kNoScene;
    int8_t group           = -1;
    config::ScenePart part = kSteadyPart;
    bool desk              = false;
};

// Who wins, this frame.
struct Ranks {
    uint8_t order  = 0;      // config::GlobalConfig::priority
    uint8_t pixels = 0;      // outputs whose pixels arrive
    bool desk      = false;  // the control universe is there

    bool operator==(const Ranks& r) const {
        return order == r.order && pixels == r.pixels && desk == r.desk;
    }
};

// The same picture before any ride.
template <typename A, typename B> inline bool same_source(const A& a, const B& b) {
    return a.scene == b.scene &&
           (a.scene != kLiveLook || std::memcmp(&a.part, &b.part, sizeof(a.part)) == 0);
}

// The fields a change of which is another look, faded in; the others are
// ridden, and act at once.
inline bool same_pick(const EffectOverride& a, const EffectOverride& b) {
    for (const auto& f : kOverrideFields)
        if ((f.flags & kRideShows) && a.*f.at != b.*f.at) return false;
    return same_colors(a, b);
}

// What stays of a ride on a place where a scene starts.
inline EffectOverride kept_ride(EffectOverride o) {
    for (const auto& f : kOverrideFields)
        if (!(f.flags & kRideStays)) o.*f.at = -1;
    return o;
}

// What a place draws.
struct Drawn {
    config::Effect effect;
    uint8_t mode;           // config::ScenePart::fixture_mode
    config::Across across;  // and ::across
    uint32_t motion;        // the same effect moving: the key of its clock (FxClock)
};

// Of the part `scene` has on `output` — or on `group`, when it is not -1 —, or
// of `part` for a live look, as `ride` asks. False when the scene has nothing
// there. The colours are no part of the motion: they fade over it.
inline bool resolve(int scene, const config::ScenePart& part, size_t output, int group,
                    const EffectOverride& ride, Drawn& out) {
    const auto n  = static_cast<size_t>(scene);
    const int pal = ride.num_colors >= 0 ? config::kNoPalette : ride.palette;
    uint8_t which = config::kSteadyEffect;
    config::ScenePart own;
    if (scene == kLiveLook) {
        own = part;
        config::copy_part_look(part, out.effect, ride.bank, pal, &which);
    } else if (scene < 0) {
        return false;
    } else if (!(group >= 0
                     ? config::copy_scene_look(n, group, out.effect, own, ride.bank, pal, &which)
                     : config::copy_scene_part(n, output, out.effect, own, ride.bank, pal,
                                               &which))) {
        return false;
    }
    apply_effect_override(out.effect, ride);
    out.mode   = apply_mode_override(own.fixture_mode, ride);
    out.across = apply_across_override(own.across, ride);
    out.motion = which | (static_cast<uint32_t>(ride.generator + 1) << 8);
    // The colours alone, still: one is a wash, several blend along the run.
    if (which == config::kSteadyEffect && ride.generator < 0)
        out.effect.generator = config::effect_num_colors(out.effect) > 1 ? config::kSceneFxGradient
                                                                         : config::kSceneFxSolid;
    return true;
}

struct Board {
    struct Output {
        Look now, from;          // it crossfades from `from`,
        uint32_t since = 0;      // since then (ms),
        uint16_t fade  = 0;      // over this long; 0 = it does not
        bool halfway   = false;  // `from` was still fading in: fade from the picture instead
        uint32_t turns = 0;      // one more at each change of look
    };
    // What is ridden on the plays of a group, and the look it fades from.
    struct GroupRide {
        EffectOverride now, from;
        uint32_t since = 0;
        uint16_t fade  = 0;
    };
    Output outputs[config::kNumChannels];
    GroupRide groups[config::kMaxGroups];
    Play plays[kMaxPlays];
    // Which play each fixture shows (-1 = its output's own source), and the
    // crossfade asked for with its last change, until the next frame takes it.
    int8_t owner[config::kNumChannels][config::kMaxFixtures];
    uint16_t fix_fade[config::kNumChannels][config::kMaxFixtures];
    struct Held : Hold {
        uint32_t said = 0;  // the last time somebody held it
    };
    Held holds[kMaxHolds];
    uint8_t num_holds = 0;
    Outline within;  // the stage that looks on the outputs cross
    Ranks ranks;
    uint32_t live_ends = 0;  // one more when a look the desk did not start leaves its place

    Board() {
        std::memset(owner, -1, sizeof(owner));
        frame_taken(0);
    }

    // A frame took the fixtures' changes; the fades that are over end here, so
    // that their time stamps can wrap.
    void frame_taken(uint32_t now) {
        for (auto& row : fix_fade)
            for (auto& r : row)
                r = kNoFadeReq;
        for (auto& o : outputs)
            if (now - o.since >= o.fade) o.fade = 0;
        for (auto& g : groups)
            if (now - g.since >= g.fade) g.fade = 0;
    }

    // ── Who wins ────────────────────────────────────────────────────────────

    // The looks the pixels start to cover, or stop covering, fade.
    void rank(const Ranks& r, Fade f) {
        if (r == ranks) return;
        const Ranks was = ranks;
        ranks           = r;
        for (size_t o = 0; o < config::kNumChannels; ++o) {
            const Look& now = outputs[o].now;
            if (now.scene != kNoScene && now.covered != covered(o, now.desk))
                show(o, Look{ now }, f);
            for (size_t k = 0; k < config::kMaxFixtures; ++k)
                if (const int8_t p = owner[o][k];
                    p >= 0 && covers(was, o, plays[p].desk) != covered(o, plays[p].desk))
                    fix_fade[o][k] = f.ms;
        }
    }
    // The pixels of output `o` show in place of a look there.
    bool covered(size_t o, bool desk) const { return covers(ranks, o, desk); }

    bool idle() const {
        for (const auto& o : outputs)
            if (o.now.scene != kNoScene) return false;
        for (const auto& p : plays)
            if (p.scene != kNoScene) return false;
        return true;
    }

    // ── Scenes ──────────────────────────────────────────────────────────────

    // `scene` on the outputs of its parts, then on their groups, a later part
    // over an earlier one; or on `on` alone: its parts on those outputs, and
    // each of those groups. `stage`: the one its looks on outputs cross, nullptr
    // = the same as before. `vacant`: only where nothing plays. False when no
    // play slot was left for a group.
    bool start_scene(size_t scene, Targets on, Fade f, const Outline* stage = nullptr,
                     By by = By::Hand, bool vacant = false) {
        config::Scene sc;
        if (!config::copy_scene(scene, sc)) return true;
        const auto id  = static_cast<int8_t>(scene);
        const bool all = on.everywhere();
        uint8_t mask   = config::scene_mask(sc) & (all ? kAllOutputs : on.outputs);
        for (size_t o = 0; o < config::kNumChannels; ++o)
            if (const Look& now = outputs[o].now;
                now.scene != kNoScene && (vacant || kept_out(by, now.desk)))
                mask &= static_cast<uint8_t>(~(1u << o));
        if (mask && stage) within = *stage;
        if (!vacant)
            release([&](size_t o,
                        const Play& p) { return ((mask >> o) & 1) != 0 && !kept_out(by, p.desk); },
                    f.ms);
        for (size_t o = 0; o < config::kNumChannels; ++o)
            if ((mask >> o) & 1)
                show(o, Look{ id, kSteadyPart, kept_ride(outputs[o].now.ride), by == By::Desk }, f);
        bool ok = true;
        for (size_t k = 0; all && k < sc.num_parts; ++k)
            if (const int g = config::part_group(sc.parts[k]); g >= 0)
                ok = play_scene(id, static_cast<size_t>(g), f, by, vacant) && ok;
        for (size_t g = 0; g < config::kMaxGroups; ++g)
            if ((on.groups >> g) & 1) ok = play_scene(id, g, f, by, vacant) && ok;
        return ok;
    }

    // Back to the live input on `on`; the fixtures of a stopped group show
    // their output again.
    void stop(Targets on, Fade f, By by = By::Hand) {
        const uint8_t outs = on.everywhere() ? kAllOutputs : on.outputs;
        release(
            [&](size_t o, const Play& p) {
                return (((outs >> o) & 1) | ((on.groups >> p.group) & 1)) != 0 &&
                       !kept_out(by, p.desk);
            },
            f.ms);
        for (size_t o = 0; o < config::kNumChannels; ++o)
            if (((outs >> o) & 1) && !kept_out(by, outputs[o].now.desk)) show_nothing(o, f);
    }

    void stop_scene(int scene, Targets on, Fade f, By by = By::Hand) {
        const bool all = on.everywhere();
        release(
            [&](size_t, const Play& p) {
                return p.scene == scene && (all || ((on.groups >> p.group) & 1)) &&
                       !kept_out(by, p.desk);
            },
            f.ms);
        for (size_t o = 0; o < config::kNumChannels; ++o)
            if ((all || ((on.outputs >> o) & 1)) && outputs[o].now.scene == scene &&
                !kept_out(by, outputs[o].now.desk))
                show_nothing(o, f);
    }

    // ── The live controls ───────────────────────────────────────────────────

    // Rides `on`. A look asked of a place makes the place show it: one named
    // in `on` starts from what is seen there; everywhere, what plays takes it,
    // and the outputs light up when nothing does. A live look nobody asks a
    // look of any more is over. OSC lights up a place with an effect only: the
    // colours another program sends all the time wait there for a scene.
    void ride(Targets on, const OverrideEdit& e, Fade f, By by = By::Hand) {
        const bool all    = on.everywhere();
        const bool lights = by == By::Osc ? e.to.bank >= 0 : override_asks(e.to, kRideShows);
        const bool wake   = lights && all && idle();
        for (size_t o = 0; o < config::kNumChannels; ++o) {
            if (!all && !((on.outputs >> o) & 1)) continue;
            Look to = outputs[o].now;
            if (wake) to.scene = kLiveLook;
            if (lights && !all) take_output(o, to, f, by);
            apply_edit(to.ride, e);
            show(o, to, f);
        }
        for (size_t g = 0; g < config::kMaxGroups; ++g) {
            if (!all && !((on.groups >> g) & 1)) continue;
            EffectOverride to = groups[g].now;
            const bool taken  = lights && !all && take_group(g, to, f, by);
            apply_edit(to, e);
            if (taken)
                groups[g] = GroupRide{ to, to };  // its fixtures fade in, from what they show
            else
                ride_group(g, to, f);
        }
        end_bare_plays(f);
    }

    // Back to the scenes as they are.
    void clear_ride(Targets on, Fade f) {
        const bool all = on.everywhere();
        for (size_t o = 0; o < config::kNumChannels; ++o)
            if (all || ((on.outputs >> o) & 1)) {
                const Look& now = outputs[o].now;
                show(o, Look{ now.scene, now.part, {}, now.desk }, f);
            }
        for (size_t g = 0; g < config::kMaxGroups; ++g)
            if (all || ((on.groups >> g) & 1)) ride_group(g, EffectOverride{}, f);
        end_bare_plays(f);
    }

    // ── Holds ───────────────────────────────────────────────────────────────

    void hold(const Hold& h, uint32_t now) {
        size_t at = 0;
        while (at < num_holds && holds[at].id != h.id)
            ++at;
        if (at == kMaxHolds) {  // the oldest makes room
            release_hold(holds[0].id);
            at = num_holds;
        }
        if (at == num_holds) ++num_holds;
        static_cast<Hold&>(holds[at]) = h;
        holds[at].said                = now;
    }
    bool release_hold(uint16_t id) {
        for (size_t i = 0; i < num_holds; ++i) {
            if (holds[i].id != id) continue;
            for (size_t k = i + 1; k < num_holds; ++k)
                holds[k - 1] = holds[k];
            holds[--num_holds] = Held{};
            return true;
        }
        return false;
    }
    // Lets go of what nobody holds any more. True when there was something.
    bool drop_stale_holds(uint32_t now) {
        const uint8_t before = num_holds;
        for (size_t i = num_holds; i-- > 0;)
            if (!holds[i].stays && now - holds[i].said >= kHoldMs) release_hold(holds[i].id);
        return num_holds != before;
    }
    // On the copy a frame is drawn from: what is held down, in the order it
    // was pressed, cut in.
    void apply_holds(uint32_t now) {
        for (size_t i = 0; i < num_holds; ++i) {
            const Hold h = holds[i];
            const Fade cut{ now, 0, true };
            if (h.scene >= 0) start_scene(static_cast<size_t>(h.scene), h.on, cut);
            if (h.edit.any()) ride(h.on, h.edit, cut);
        }
    }

    // ── The lists it points into were edited ────────────────────────────────

    void scenes_edited(config::SceneEdit op, size_t a, size_t b) {
        const auto follow = [&](int8_t& scene) {
            scene = static_cast<int8_t>(config::remap_scene_index(scene, op, a, b));
        };
        if (op == config::SceneEdit::Delete) ++live_ends;
        for (auto& p : plays)
            follow(p.scene);
        for (auto& row : owner)
            for (auto& p : row)
                if (p >= 0 && plays[p].scene == kNoScene) p = -1;
        collect();
        for (auto& o : outputs) {
            follow(o.now.scene);
            follow(o.from.scene);
        }
        for (auto& h : holds)
            follow(h.scene);
    }
    void effects_edited(config::SceneEdit op, size_t a, size_t b, Fade f) {
        const auto follow = [&](int index, int gone) {
            if (index < 0 || index == config::kSteadyEffect) return index;
            const int to = config::remap_scene_index(index, op, a, b);
            return to < 0 ? gone : to;
        };
        each_look(
            [&](config::ScenePart& p) {
                p.effect = static_cast<uint8_t>(follow(p.effect, config::kSteadyEffect));
            },
            [&](EffectOverride& o) { o.bank = static_cast<int16_t>(follow(o.bank, -1)); });
        end_bare_looks(f);
    }
    void palettes_edited(config::SceneEdit op, size_t a, size_t b, Fade f) {
        each_look(
            [&](config::ScenePart& p) {
                p.palette = static_cast<uint8_t>(
                    config::remap_scene_index(config::part_palette(p), op, a, b) + 1);
            },
            [&](EffectOverride& o) {
                o.palette = static_cast<int16_t>(config::remap_scene_index(o.palette, op, a, b));
            });
        end_bare_looks(f);
    }

  private:
    static bool covers(const Ranks& r, size_t o, bool desk) {
        return ((r.pixels >> o) & 1) &&
               config::outranks(r.order, config::Source::Pixels,
                                desk ? config::Source::Desk : config::Source::Live);
    }
    // `by` leaves a look alone: the desk's under OSC while the desk is there,
    // the others' under the desk. A hand on the box takes any.
    bool kept_out(By by, bool desk) const {
        using config::Source;
        if (by == By::Osc)
            return desk && ranks.desk && config::outranks(ranks.order, Source::Desk, Source::Live);
        return by == By::Desk && !desk && config::outranks(ranks.order, Source::Live, Source::Desk);
    }

    // Output `o` shows `to`, crossfading from what it shows when it is another
    // look.
    void show(size_t o, Look to, Fade f) {
        Output& out = outputs[o];
        if (to.scene == kLiveLook && !override_asks(to.ride, kRideShows)) to.scene = kNoScene;
        if (to.scene != kLiveLook) to.part = kSteadyPart;
        if (to.scene == kNoScene) to.desk = false;
        to.covered       = to.scene != kNoScene && covered(o, to.desk);
        const bool under = to.shows_pixels(), was_under = out.now.shows_pixels();
        const bool other  = under != was_under || (!under && !same_source(out.now, to));
        const bool ridden = !under && (f.ms || f.cut) && !same_pick(out.now.ride, to.ride);
        if (to.scene == kNoScene && out.now.scene != kNoScene && !out.now.desk) ++live_ends;
        if (other || ridden) {
            out.halfway = f.now - out.since < out.fade;
            out.from    = out.now;
            out.since   = f.now;
            out.fade    = f.ms;
            ++out.turns;
        }
        out.now = to;
    }
    void show_nothing(size_t o, Fade f) {
        show(o, Look{ kNoScene, kSteadyPart, kept_ride(outputs[o].now.ride) }, f);
    }

    // Rides `to` on group `g`. A change of look fades from the last one, or
    // from the picture when that one was still fading in.
    void ride_group(size_t g, const EffectOverride& to, Fade f) {
        GroupRide& r = groups[g];
        if ((f.ms || f.cut) && !same_pick(r.now, to)) {
            const bool halfway = f.now - r.since < r.fade;
            r.from             = r.now;
            r.since            = f.now;
            r.fade             = halfway ? uint16_t{ 0 } : f.ms;
            for (size_t o = 0; halfway && o < config::kNumChannels; ++o)
                for (size_t k = 0; k < config::kMaxFixtures; ++k)
                    if (const int8_t p = owner[o][k];
                        p >= 0 && plays[p].group == static_cast<int8_t>(g))
                        fix_fade[o][k] = f.ms;
        }
        r.now = to;
    }

    bool play_scene(int8_t scene, size_t g, Fade f, By by, bool vacant) {
        const EffectOverride kept = kept_ride(groups[g].now);
        const Play* there         = play_on(g);
        if (there && (vacant || kept_out(by, there->desk))) return true;
        if (there && there->scene == scene)
            ride_group(g, kept, f);
        else
            groups[g] = GroupRide{ kept, kept };  // its fixtures fade in, from what they show
        return play(Play{ scene, static_cast<int8_t>(g), kSteadyPart, by == By::Desk }, f.ms, by,
                    vacant);
    }

    const Play* play_on(size_t g) const {
        for (const auto& p : plays)
            if (p.scene != kNoScene && p.group == static_cast<int8_t>(g)) return &p;
        return nullptr;
    }

    // `p` takes its group's fixtures — `vacant`: those no other play has. False
    // when every slot is taken.
    bool play(const Play& p, uint16_t fade, By by, bool vacant = false) {
        const auto& bank = config::get_groups();
        if (static_cast<size_t>(p.group) >= bank.count) return true;
        const config::FixtureGroup g = bank.groups[p.group];
        int slot                     = -1;
        for (size_t i = 0; i < kMaxPlays && slot < 0; ++i)
            if (plays[i].scene == p.scene && plays[i].group == p.group) slot = static_cast<int>(i);
        for (size_t i = 0; i < kMaxPlays && slot < 0; ++i)
            if (plays[i].scene == kNoScene) slot = static_cast<int>(i);
        if (slot < 0) return false;
        plays[slot] = p;
        for (size_t m = 0; m < g.count; ++m) {
            const size_t o = g.members[m].output, k = g.members[m].fixture;
            const int8_t has = owner[o][k];
            const Look& now  = outputs[o].now;
            if (has >= 0 && has != slot && (vacant || kept_out(by, plays[has].desk))) continue;
            if (has < 0 && now.scene != kNoScene && kept_out(by, now.desk)) continue;
            own(o, k, static_cast<int8_t>(slot), fade);
        }
        collect();
        return true;
    }

    void own(size_t o, size_t f, int8_t play, uint16_t fade) {
        if (owner[o][f] == play) return;
        owner[o][f]    = play;
        fix_fade[o][f] = fade;
    }

    // Plays left without a fixture free their slot.
    void collect() {
        uint32_t used = 0;
        for (const auto& row : owner)
            for (const int8_t p : row)
                if (p >= 0) used |= 1u << p;
        for (size_t p = 0; p < kMaxPlays; ++p) {
            if ((used >> p) & 1) continue;
            if (plays[p].scene != kNoScene && !plays[p].desk) ++live_ends;
            plays[p] = Play{};
        }
    }

    // Gives back to their output the fixtures for which `which(output, play)`.
    template <typename Which> void release(Which which, uint16_t fade) {
        for (size_t o = 0; o < config::kNumChannels; ++o)
            for (size_t f = 0; f < config::kMaxFixtures; ++f)
                if (const int8_t p = owner[o][f]; p >= 0 && which(o, plays[p])) own(o, f, -1, fade);
        collect();
    }

    // What fixture `f` of output `o` shows, as the start of a look of its own.
    Look shown_at(size_t o, size_t f) const {
        const int8_t p     = owner[o][f];
        const int8_t scene = p >= 0 ? plays[p].scene : outputs[o].now.scene;
        Look look;
        look.scene = kLiveLook;
        look.ride  = p >= 0 ? groups[plays[p].group].now : outputs[o].now.ride;
        config::Scene sc;
        if (scene == kLiveLook) {
            look.part = p >= 0 ? plays[p].part : outputs[o].now.part;
        } else if (scene >= 0 && config::copy_scene(static_cast<size_t>(scene), sc)) {
            const auto* part = p >= 0 ? config::scene_part_for_group(sc, plays[p].group)
                                      : config::scene_part_for(sc, o);
            if (part) look.part = *part;
        }
        look.part.mask         = 0;
        const uint8_t mode     = look.part.fixture_mode;
        look.part.fixture_mode = config::pack_scene_mode(config::scene_mode_of(mode),
                                                         config::scene_reverse_of(mode), -1);
        return look;
    }

    // Output `o` is about to show a look of its own, whole: `to`, what it shows
    // now, starts from the plays that cover it when it has nothing else.
    void take_output(size_t o, Look& to, Fade f, By by) {
        int played = -1;
        for (size_t k = 0; k < config::kMaxFixtures && played < 0; ++k)
            if (owner[o][k] >= 0) played = static_cast<int>(k);
        if (to.scene == kNoScene) {
            const EffectOverride own = to.ride;
            to                       = Look{ kLiveLook, kSteadyPart, own };
            if (played >= 0) {
                to      = shown_at(o, static_cast<size_t>(played));
                to.ride = layered(own, to.ride);
            }
        }
        if (played >= 0)
            release([&](size_t at, const Play& p) { return at == o && !kept_out(by, p.desk); },
                    f.ms);
    }

    // And a group: its play takes back the fixtures it lost, or a look starts
    // from what its first fixture shows — true then, with what was ridden there
    // under the group's own ride in `to`.
    bool take_group(size_t g, EffectOverride& to, Fade f, By by) {
        const auto& bank = config::get_groups();
        if (g >= bank.count || bank.groups[g].count == 0) return false;
        if (const Play* there = play_on(g)) {
            play(Play{ *there }, f.ms, by);
            return false;
        }
        const config::FixtureRef first = bank.groups[g].members[0];
        const Look look                = shown_at(first.output, first.fixture);
        to                             = layered(to, look.ride);
        play(Play{ kLiveLook, static_cast<int8_t>(g), look.part }, f.ms, by);
        return true;
    }

    void end_bare_plays(Fade f) {
        release(
            [&](size_t, const Play& p) {
                return p.scene == kLiveLook && !override_asks(groups[p.group].now, kRideShows);
            },
            f.ms);
    }
    void end_bare_looks(Fade f) {
        for (size_t o = 0; o < config::kNumChannels; ++o)
            show(o, Look{ outputs[o].now }, f);
        end_bare_plays(f);
    }

    template <typename PartFn, typename RideFn> void each_look(PartFn part, RideFn ride) {
        for (auto& o : outputs)
            for (Look* l : { &o.now, &o.from }) {
                part(l->part);
                ride(l->ride);
            }
        for (auto& g : groups) {
            ride(g.now);
            ride(g.from);
        }
        for (auto& p : plays)
            part(p.part);
        for (auto& h : holds)
            ride(h.edit.to);
    }
};

}  // namespace pixfrog::dmx::logic
