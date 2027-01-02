// board_logic — what plays where: on each layer, the scene or the live look of
// everything and of each fixture group, what the live controls ride on top of
// them, and the triggers that are pressed.
//
// Three sources can ask for the same place — the desk, the live controls (OSC
// and what is done by hand) and the pixels an output receives — and
// config::outranks says which one wins: a row knows whether the desk started it,
// a start from below leaves the rows above alone, and the pixels cover the looks
// they outrank for as long as they arrive.
//
// It only says what is asked, now: picture_logic.h works out what that comes to on
// each fixture, and dmx_manager.cpp, which keeps one Board under its lock and
// draws every frame from a copy, fades a fixture whose picture changed over the
// time the change asked for.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "config_store.h"
#include "dmx_logic.h"
#include "dmx_manager.h"
#include "effect_override.h"

namespace pixfrog::dmx::logic {

constexpr size_t kLayers      = config::kLayers;
constexpr size_t kRows        = config::kRows;
constexpr size_t kMaxPresses  = 8;
constexpr uint16_t kNoFadeReq = 0xFFFF;
constexpr int8_t kNoScene     = -1;

// The start of a live look on a place that shows nothing.
constexpr config::ScenePart kSteadyPart{
    config::kRowEverything, config::kSteadyEffect, config::kFixtureModeEach, 0, {}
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

// What a place of a layer is asked.
struct Row {
    int8_t scene  = kNoScene;  // of the list, kLiveLook, or none
    bool desk     = false;     // the desk started it
    bool osc      = false;     // the ride is OSC's: a scene that starts there keeps its colours
    uint32_t turn = 0;         // when it was taken: between two groups, the later one shows
    EffectOverride ride;       // what the live controls ask of it

    bool shows() const { return scene != kNoScene; }
    bool asks() const { return shows() || override_asks(ride); }
};

// A trigger that is pressed, or fading out.
struct Press {
    uint8_t trigger = 0;
    bool down       = false;
    bool stays      = false;  // until it is released; else until nobody says it is held
    uint32_t since  = 0;      // ms: pressed,
    uint32_t until  = 0;      // released (not `down`),
    uint32_t said   = 0;      // and last held
};

// How much of it there is now, 0 to 255: it comes in, stays, and goes from where it
// was. `over` once there is nothing left of it.
inline uint8_t press_level(const Press& p, const config::Trigger& t, uint32_t now, bool* over) {
    const auto coming = [&](uint32_t at) {
        const uint32_t in = at - p.since;
        return in >= t.fade_in ? 255u : in * 255u / t.fade_in;
    };
    *over = !p.down && now - p.until >= t.fade_out;
    if (*over) return 0;
    if (p.down) return static_cast<uint8_t>(coming(now));
    return static_cast<uint8_t>(coming(p.until) * (t.fade_out - (now - p.until)) / t.fade_out);
}

// Takes one out of `left`, the rows of a layer still to draw: everything first, then
// the groups as they were taken.
inline size_t next_row(const Row* rows, uint32_t& left) {
    size_t r = 0;
    while (!((left >> r) & 1))
        ++r;
    for (size_t k = r + 1; r != config::kRowEverything && k < kRows; ++k)
        if (((left >> k) & 1) && rows[k].turn < rows[r].turn) r = k;
    left &= ~(1u << r);
    return r;
}

// Who wins, this frame.
struct Ranks {
    uint8_t order  = 0;      // config::GlobalConfig::priority
    uint8_t pixels = 0;      // outputs whose pixels arrive
    bool desk      = false;  // the control universe is there
};

// What stays of a ride on a place where a scene starts.
inline EffectOverride kept_ride(EffectOverride o) {
    for (const auto& f : kOverrideFields)
        if (!(f.flags & kRideStays)) o.*f.at = -1;
    return o;
}

// `fade`, here and below: how long the change takes, in ms. 0 is at once: a scene
// cuts in, a colour that is dragged follows the hand, inside whatever fade is still
// running.
struct Board {
    Row rows[kLayers][kRows];  // kRowEverything first, then the groups
    config::SceneLayer layers[kLayers]{};
    Press presses[kMaxPresses];
    uint8_t num_presses = 0;
    Outline within;  // the stage that looks on everything cross
    Ranks ranks;
    uint32_t turns     = 0;  // of Row::turn
    uint32_t live_ends = 0;  // one more when a look the desk did not start leaves its place
    uint16_t fade      = kNoFadeReq;  // of the changes since the last frame, the longest

    void frame_taken() { fade = kNoFadeReq; }
    void changed(uint16_t ms) {
        if (fade == kNoFadeReq || ms > fade) fade = ms;
    }

    // ── Who wins ────────────────────────────────────────────────────────────

    // The looks the pixels start to cover, or stop covering, fade.
    void rank(const Ranks& r, uint16_t ms) {
        const auto under = [this] {
            uint32_t m = 0;
            for (size_t o = 0; o < config::kNumChannels; ++o)
                m |= (covered(o, false) ? 1u : 0u) << o | (covered(o, true) ? 0x100u : 0u) << o;
            return m;
        };
        const uint32_t was = under();
        ranks              = r;
        if (under() != was) changed(ms);
    }
    // The pixels of output `o` show in place of a look there.
    bool covered(size_t o, bool desk) const {
        return ((ranks.pixels >> o) & 1) &&
               config::outranks(ranks.order, config::Source::Pixels,
                                desk ? config::Source::Desk : config::Source::Live);
    }

    bool idle() const {
        for (const auto& layer : rows)
            for (const Row& row : layer)
                if (row.shows()) return false;
        return true;
    }

    // ── Scenes ──────────────────────────────────────────────────────────────

    // `scene` where its parts go; one that has something for everything on the
    // first layer is the whole show, and takes the place of all the rest. Or on the
    // places of `on` alone, whatever it was made for. `stage`: the one its looks on
    // everything cross, nullptr = the same as before. `vacant`: only where nothing
    // plays.
    void start_scene(size_t scene, Targets on, uint16_t ms, const Outline* stage = nullptr,
                     By by = By::Hand, bool vacant = false) {
        config::Scene sc;
        if (!config::copy_scene(scene, sc)) return;
        const bool all   = on.everywhere();
        const bool named = on.layer >= 0;  // the whole scene goes on that layer
        const bool whole = all && !vacant &&
                           (named || config::scene_part(sc, 0, config::kRowEverything));
        if (stage && on.everything()) within = *stage;
        const uint32_t from = turns;  // the scene's later parts over the others
        turns               = from + config::kMaxSceneParts;
        for (size_t l = 0; l < kLayers; ++l) {
            if (named && l != static_cast<size_t>(on.layer)) continue;
            const size_t of = named ? config::scene_layer_for(sc, l) : l;
            bool alone = true, took = false;
            for (uint8_t r = 0; r < kRows; ++r) {
                Row& row         = rows[l][r];
                const auto* part = all ? config::scene_part(sc, of, r)
                                 : ((on.rows >> r) & 1) &&
                                           config::scene_rows(sc, static_cast<int>(of))
                                     ? config::scene_part_for(sc, of, r)
                                     : nullptr;
                const bool here  = part != nullptr;
                if (here && !(vacant && row.shows()) && !kept_out(by, row)) {
                    put(row, scene, by == By::Desk,
                        from + 1 + static_cast<uint32_t>(part - sc.parts));
                    took = true;
                } else if (whole && !here) {
                    drop(row, by);
                }
                alone = alone && (here || !row.shows());
            }
            if (took && (all || alone) && !named) layers[l] = sc.layers[l];
        }
        changed(ms);
    }

    // Nothing of its own any more on `on`: a group shows what everything does, and
    // everything the live input.
    void stop(Targets on, uint16_t ms, By by = By::Hand) {
        each(on, [&](Row& row) {
            if (row.asks()) drop(row, by), changed(ms);
        });
    }
    void stop_scene(int scene, Targets on, uint16_t ms, By by = By::Hand) {
        each(on, [&](Row& row) {
            if (row.scene == scene) drop(row, by), changed(ms);
        });
    }

    // ── The live controls ───────────────────────────────────────────────────

    // Rides `on`. An effect, a palette or a colour asked of a place lights it up;
    // OSC does with an effect only: the colours another program sends all the time
    // wait there for something to show. Asked everywhere, an effect plays
    // everywhere, in the place of what the groups play; the rest goes on top of
    // what plays, and lights everything up when nothing does. A live look nobody
    // asks a look of any more is over.
    void ride(Targets on, const OverrideEdit& e, uint16_t ms, By by = By::Hand) {
        Row* const layer  = rows[on.layer < 0 ? 0 : on.layer];
        const bool effect = e.to.bank >= 0;
        const bool lights = by == By::Osc ? effect : override_asks(e.to, kRideShows);
        if (on.everywhere()) {
            Row& all = layer[config::kRowEverything];
            for (size_t r = 1; r < kRows; ++r) {
                Row& row = layer[r];
                if (!row.asks() || (effect && kept_out(by, row))) continue;
                if (effect) {
                    drop(row, by, true);
                } else if (row.scene >= 0 || (row.shows() && !all.shows())) {
                    edit(row, e, by);
                } else {  // it follows everything: what it asked for itself goes
                    OverrideEdit undo = e;
                    undo.to           = EffectOverride{};
                    apply_edit(row.ride, undo);
                    settle(row);
                }
            }
            take(all, e, lights && (effect || idle()), by);
        } else {
            for (size_t r = 0; r < kRows; ++r)
                if ((on.rows >> r) & 1) take(layer[r], e, lights, by);
        }
        if (ms && picks(e)) changed(ms);
    }

    // Back to the scenes as they are.
    void clear_ride(Targets on, uint16_t ms) {
        each(on, [&](Row& row) {
            if (!override_asks(row.ride)) return;
            row.ride = EffectOverride{};
            row.osc  = false;
            settle(row);
            changed(ms);
        });
    }

    void set_layer(size_t l, config::SceneLayer to, uint16_t ms) {
        if (l >= kLayers) return;
        if (to.blend != layers[l].blend) changed(ms);
        layers[l] = to;
    }

    // ── Triggers ────────────────────────────────────────────────────────────

    // Pressed again, one that is held or on its way out starts over; a toggle that
    // is on goes.
    void press(uint8_t trigger, uint32_t now, bool stays = false) {
        config::Trigger t;
        if (!config::copy_trigger(trigger, t)) return;
        Press* p = find(trigger);
        if (p && p->down && t.mode == config::kTriggerToggle) return let_go(*p, t, now);
        if (!p) {
            if (num_presses == kMaxPresses) forget(0);  // the oldest makes room
            p = &presses[num_presses++];
        }
        *p = Press{ trigger, true, stays || t.mode != config::kTriggerHeld, now, 0, now };
        if (t.scene) changed(t.fade_in);
    }
    // Still held.
    void keep(uint8_t trigger, uint32_t now) {
        if (Press* p = find(trigger)) p->said = now;
    }
    // The button is up: what it does to one that is held. `off`: to any.
    void release(uint8_t trigger, uint32_t now, bool off = false) {
        config::Trigger t;
        Press* p = find(trigger);
        if (!p || !p->down || !config::copy_trigger(trigger, t)) return;
        if (off || t.mode == config::kTriggerHeld) let_go(*p, t, now);
    }
    // Lets go of what has played its time or that nobody holds any more, and forgets
    // what is over. True when the ones that are on changed.
    bool settle_presses(uint32_t now) {
        bool any = false;
        for (size_t i = num_presses; i-- > 0;) {
            Press& p = presses[i];
            config::Trigger t;
            const bool there  = config::copy_trigger(p.trigger, t);
            const bool played = t.mode == config::kTriggerOnce && now - p.since >= t.length;
            if (there && p.down && (played || (!p.stays && now - p.said >= kHoldMs))) {
                let_go(p, t, played ? p.since + t.length : now);
                any = true;
            }
            bool over = false;
            if (there) press_level(p, t, now, &over);
            if (there && !over) continue;
            if (p.down && t.scene) changed(t.fade_out);
            any = any || p.down;
            forget(i);
        }
        return any;
    }
    // On the copy a frame is drawn from: the scenes that are thrown.
    void apply_scenes() {
        const uint16_t asked = fade;
        for (size_t i = 0; i < num_presses; ++i) {
            config::Trigger t;
            if (!presses[i].down || !config::copy_trigger(presses[i].trigger, t) || !t.scene)
                continue;
            start_scene(t.scene - 1u, Targets{ t.groups << 1 }, 0);
        }
        fade = asked;
    }

    // ── The lists it points into were edited ────────────────────────────────

    // `scene` was `was` and is now `sc`. Where it plays as it was stored, it leaves the
    // places its parts have left and takes those they go to. Elsewhere, a place it was
    // called on, it stays.
    void scene_edited(size_t scene, const config::Scene& was, const config::Scene& sc,
                      uint16_t ms) {
        const Row* playing = nullptr;
        for (size_t l = 0; l < kLayers; ++l)
            for (uint8_t r = 0; r < kRows; ++r)
                if (rows[l][r].scene == static_cast<int>(scene) && config::scene_part(was, l, r))
                    playing = &rows[l][r];
        if (!playing) return;
        const bool desk = playing->desk;
        for (size_t l = 0; l < kLayers; ++l) {
            bool here = false;
            for (uint8_t r = 0; r < kRows; ++r) {
                Row& row       = rows[l][r];
                const bool had = config::scene_part(was, l, r) != nullptr;
                const bool has = config::scene_part(sc, l, r) != nullptr;
                if (has && !had && row.scene != static_cast<int>(scene)) {
                    put(row, scene, desk, ++turns);
                    changed(ms);
                } else if (had && !has && row.scene == static_cast<int>(scene)) {
                    drop(row, By::Hand);
                    changed(ms);
                }
                here = here || row.scene == static_cast<int>(scene);
            }
            if (here && std::memcmp(&was.layers[l], &sc.layers[l], sizeof(was.layers[l])) != 0)
                set_layer(l, sc.layers[l], ms);
        }
    }
    void scenes_edited(config::SceneEdit op, size_t a, size_t b) {
        each({}, [&](Row& row) {
            if (row.scene < 0) return;
            const int to = config::remap_scene_index(row.scene, op, a, b);
            if (to < 0)
                drop(row, By::Hand);
            else
                row.scene = static_cast<int8_t>(to);
        });
    }
    void effects_edited(config::SceneEdit op, size_t a, size_t b, uint16_t ms) {
        each({}, [&](Row& row) {
            if (row.ride.bank < config::kBlackEffect) follow(row.ride.bank, op, a, b);
            settle(row);
        });
        changed(ms);
    }
    void palettes_edited(config::SceneEdit op, size_t a, size_t b, uint16_t ms) {
        each({}, [&](Row& row) {
            follow(row.ride.palette, op, a, b);
            settle(row);
        });
        changed(ms);
    }
    void triggers_edited(config::SceneEdit op, size_t a, size_t b) {
        for (size_t i = num_presses; i-- > 0;) {
            const int to = config::remap_scene_index(presses[i].trigger, op, a, b);
            if (to < 0)
                forget(i);
            else
                presses[i].trigger = static_cast<uint8_t>(to);
        }
    }

  private:
    // It asks for another look, and not for more or less of the same: that follows the
    // hand.
    static bool picks(const OverrideEdit& e) {
        for (size_t n = 0; n < kNumOverrideFields; ++n) {
            const OverrideField& f = kOverrideFields[n];
            if (((e.fields >> n) & 1) && ((f.flags & kRideShows) || f.name || f.max == 1))
                return true;
        }
        return e.colors || e.slots;
    }

    static void follow(int16_t& at, config::SceneEdit op, size_t a, size_t b) {
        at = static_cast<int16_t>(config::remap_scene_index(at, op, a, b));
    }

    // `by` leaves a row alone: the desk's under OSC while the desk is there, the
    // others' under the desk. A hand on the box takes any.
    bool kept_out(By by, const Row& row) const {
        using config::Source;
        if (!row.shows()) return false;
        if (by == By::Osc)
            return row.desk && ranks.desk &&
                   config::outranks(ranks.order, Source::Desk, Source::Live);
        return by == By::Desk && !row.desk &&
               config::outranks(ranks.order, Source::Live, Source::Desk);
    }

    template <typename Do> void each(Targets on, Do act) {
        for (size_t l = 0; l < kLayers; ++l)
            for (size_t r = 0; r < kRows; ++r)
                if ((on.layer < 0 || on.layer == static_cast<int>(l)) &&
                    (on.everywhere() || ((on.rows >> r) & 1)))
                    act(rows[l][r]);
    }

    static void put(Row& row, size_t scene, bool desk, uint32_t turn) {
        row.ride  = row.osc ? kept_ride(row.ride) : EffectOverride{};
        row.osc   = row.osc && override_asks(row.ride);
        row.scene = static_cast<int8_t>(scene);
        row.desk  = desk;
        row.turn  = turn;
    }
    // `wholly`: what OSC asks of it goes too.
    void drop(Row& row, By by, bool wholly = false) {
        if (kept_out(by, row)) return;
        if (row.shows() && !row.desk) ++live_ends;
        row.ride  = row.osc && !wholly ? kept_ride(row.ride) : EffectOverride{};
        row.osc   = row.osc && override_asks(row.ride);
        row.scene = kNoScene;
        row.desk  = false;
    }
    void settle(Row& row) {
        if (row.scene != kLiveLook || override_asks(row.ride, kRideShows)) return;
        row.scene = kNoScene;
        ++live_ends;
    }
    void edit(Row& row, const OverrideEdit& e, By by) {
        apply_edit(row.ride, e);
        row.osc = by == By::Osc && override_asks(row.ride);
        settle(row);
    }
    void take(Row& row, const OverrideEdit& e, bool light, By by) {
        if (e.to.bank >= 0 && kept_out(by, row)) return;
        if (light || !row.asks()) row.turn = ++turns;
        if (light && !row.shows()) {
            row.scene = kLiveLook;
            row.desk  = false;
        }
        edit(row, e, by);
    }

    Press* find(uint8_t trigger) {
        for (size_t i = 0; i < num_presses; ++i)
            if (presses[i].trigger == trigger) return &presses[i];
        return nullptr;
    }
    void let_go(Press& p, const config::Trigger& t, uint32_t now) {
        p.down  = false;
        p.until = now;
        if (t.scene) changed(t.fade_out);
    }
    void forget(size_t i) {
        for (size_t k = i + 1; k < num_presses; ++k)
            presses[k - 1] = presses[k];
        presses[--num_presses] = Press{};
    }
};

}  // namespace pixfrog::dmx::logic
