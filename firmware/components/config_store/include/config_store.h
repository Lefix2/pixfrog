// config_store — persistent configuration for pixfrog.
//
// Blobs, each its own NVS key (a grown struct loads zero-filled):
//   GlobalConfig   : network, Art-Net identity, refresh, services, display…
//   ChannelConfig  : per-LED-channel settings (×8)
//   EffectBank     : the looks (generator, palette, phaser, MAtricks)
//   PaletteBank    : the colours the scenes and the desk play them in
//   SceneBank      : the scenes — which effect plays where, on which layer
//   TriggerBank    : what a button throws over the show
//   ControlConfig  : the DMX control universe
//   FseqPlaylist   : the FSEQ playlist
//   GroupsConfig   : ordered sets of fixtures, on any outputs
//   ProfileBank    : the DMX channels a fixture answers to
//   StageConfig    : where the strips and the fixtures hang
//   MidiMap        : what a MIDI controller's pads and faders do on the web UI
//   LiveLayout     : what the Live screen shows, and where
//
// init() loads everything into a RAM cache. get_*() return references into
// that cache (no NVS access, safe from the render path); set_*() update the
// cache then write the blob through.
//
// Concurrency: every setter (and every scene-list edit) takes one recursive
// config lock, so two writers never interleave inside a struct. A caller's
// read-modify-write (get → change a field → set) wraps itself in a
// ScopedLock so another task's write cannot land in between and be lost. The
// render task copies the scenes it draws with copy_scene() (under the lock),
// never through a reference a list edit could memmove under it.

#pragma once

#include <array>
#include <cstddef>
#include <cstring>
#include <stdint.h>

#include "led_protocols.h"
#include "ribbit_logic.h"

namespace pixfrog::config {

constexpr size_t kNumChannels = 8;
constexpr size_t kMaxGroups   = 16;  // fixture groups (GroupsConfig below)

constexpr size_t kArtnetNameShortMax = 18;
constexpr size_t kArtnetNameLongMax  = 64;

// Makes UTF-8 of the text `s`, in place: a browser closes the WebSocket that
// brings it anything else. A name cut to the size of its field may end within a
// character: that one goes. A byte that is part of none reads '?'.
[[gnu::noinline]] inline void make_utf8(char* s) {
    auto* p = reinterpret_cast<uint8_t*>(s);
    while (const uint8_t c = *p) {
        const int more = c < 0x80 ? 0 : c < 0xC2 || c > 0xF4 ? -1 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
        // The second byte rules out the overlong forms, the surrogates and what
        // is past the last character.
        const uint8_t lo = c == 0xE0 ? 0xA0 : c == 0xF0 ? 0x90 : 0x80;
        const uint8_t hi = c == 0xED ? 0x9F : c == 0xF4 ? 0x8F : 0xBF;
        int n            = 0;
        if (more > 0 && p[1] >= lo && p[1] <= hi)
            for (n = 1; n < more && (p[n + 1] & 0xC0) == 0x80;)
                ++n;
        if (n == more) {
            p += more + 1;
        } else if (more > 0 && p[n + 1] == 0) {
            std::memset(p, 0, static_cast<size_t>(n) + 1);
            return;
        } else {
            *p++ = '?';
        }
    }
}

// The name of a record: it ends within its field, and is UTF-8.
template <size_t N> inline void close_name(char (&name)[N]) {
    name[N - 1] = '\0';
    make_utf8(name);
}

// ────────────────────────────────────────────────────────────────────────────
// Network + ArtNet identity
// ────────────────────────────────────────────────────────────────────────────

struct GlobalConfig {
    // Network
    bool use_dhcp;
    uint32_t static_ip;  // host-order; 0 if use_dhcp
    uint32_t static_mask;
    uint32_t static_gateway;

    // ArtNet identity
    // Unused: each output holds a full 15-bit Port-Address. Kept for the blob layout.
    uint8_t artnet_net;
    uint8_t artnet_subnet;
    char short_name[kArtnetNameShortMax];
    char long_name[kArtnetNameLongMax];
    bool artnet_poll_reply_unicast;  // false=broadcast (default), true=unicast to poller

    // System
    uint8_t refresh_rate_hz;  // kMinRefreshHz..kMaxRefreshHz
    uint16_t home_timeout_s;  // 30 by default

    // Web UI — opt-in; no TCP socket opened when false (default)
    bool web_enabled;

    // sACN (E1.31) receiver — opt-in; no UDP socket opened when false (default)
    bool sacn_enabled;

    // Web UI admin password — salted SHA-256, never stored in clear.
    // hash all-zero = no password set = auth disabled (the default).
    uint8_t web_auth_salt[8];
    uint8_t web_auth_hash[32];  // see web_auth_kdf

    // Signal-loss failsafe — global setting, triggered per channel when no
    // packet touched any of its universes for failsafe_timeout_s. Zero-fill
    // migration = Hold + disabled = today's behaviour.
    uint8_t failsafe_mode;        // 0=hold last look, 1=blackout, 2=solid colour, 3=scene
    uint16_t failsafe_timeout_s;  // 0 = failsafe disabled
    uint8_t failsafe_r;           // solid-colour fill (mode 2)
    uint8_t failsafe_g;
    uint8_t failsafe_b;

    // Standalone scenes hooks (zero-fill migration = none/0).
    // Both follow their scene when the list is reordered (remap_scene_index).
    uint8_t boot_scene;      // 0 = none, N = play scene N-1 at boot
    uint8_t failsafe_scene;  // scene index used by failsafe mode 3

    // 2-source merge policy when two senders feed one universe. Zero-fill
    // migration = HTP, the Art-Net default. Settable via ArtAddress too.
    uint8_t merge_mode;  // 0 = HTP (per-slot max), 1 = LTP (last frame wins)

    // FPP MultiSync remote — opt-in; when true the box follows an FPP/xSchedule
    // master (UDP 32320): start/stop/seek of local FSEQ files. Zero-fill
    // migration = false (no socket opened).
    bool fpp_remote;

    // Web UI display language. Zero-fill migration = 0 = English (the default).
    uint8_t language;  // 0 = English, 1 = French

    // TFT backlight (ignored on OLED builds). All three zero-fill to the
    // behaviour that predates dimming: full brightness, never dimmed.
    uint8_t tft_brightness;    // 10..100 % of full backlight; 0 = unset = 100
    uint8_t tft_idle_dim;      // % dimmer once idle; 0 = never dim
    uint16_t tft_dim_delay_s;  // inactivity before dimming; 0 = never dim

    // Crossfade when a scene starts, stops or replaces another on an output.
    // Zero-fill migration = 0 = instant, the behaviour before fades.
    uint16_t scene_fade_ms;  // 0..kMaxSceneFadeMs

    // Address taken in DHCP mode when no DHCP server answers. Zero-fill
    // migration = link-local, the behaviour it shipped with.
    uint8_t ip_fallback;  // kIpFallback*

    // How web_auth_hash was derived. Zero-fill migration = the original
    // single-round SHA-256(salt || password), re-hashed with the KDF on the
    // next successful login or set.
    uint8_t web_auth_kdf;  // kWebAuthSha256 / kWebAuthPbkdf2

    // This box answers pixfrog.local (the multi-box hub) ahead of the others;
    // without one marked, the lowest MAC does. Zero-fill migration = 0 = no.
    uint8_t hub_preferred;

    // Universe of an FSEQ sequence's first byte (xLights' "start universe").
    // Zero-fill migration = 0 = unset = 1, the xLights default.
    uint16_t fseq_universe;

    // On-board speaker (boards with the R52 mod): knob ticks and the test
    // sound. Zero-fill migration = 0 = off, the default.
    uint8_t speaker_volume;  // 0 = off, 1..100 %

    // Does what the Live screen of another pixfrog does, told over Art-Net
    // (ArtCommand) — opt-in. Zero-fill migration = false.
    bool follow_live;

    // OSC receiver — opt-in; no UDP socket opened when false (default).
    bool osc_enabled;
    uint16_t osc_port;  // zero-fill migration = 0 = unset = kDefaultOscPort

    // Who wins where the desk, the live controls and the pixels ask for the
    // same output: an index of kPriorityIds. Zero-fill migration = the order
    // that was the only one before.
    uint8_t priority;
};

constexpr uint16_t kDefaultOscPort = 8000;
inline uint16_t osc_port(const GlobalConfig& g) {
    return g.osc_port ? g.osc_port : kDefaultOscPort;
}

// What an output can be asked from:
//  Desk   — the DMX control universe;
//  Live   — OSC, and what is done by hand: the Live screen, MIDI, the menu,
//           the console;
//  Pixels — what the output's own universes carry (Art-Net, sACN, FSEQ).
enum class Source : uint8_t { Desk, Live, Pixels };

// The orders, the first named wins.
inline constexpr const char* kPriorityIds[] = {
    "dmx,osc,pixels", "osc,dmx,pixels", "dmx,pixels,osc",
    "osc,pixels,dmx", "pixels,dmx,osc", "pixels,osc,dmx",
};
constexpr uint8_t kPriorityCount = sizeof(kPriorityIds) / sizeof(kPriorityIds[0]);
inline uint8_t priority_order(const GlobalConfig& g) {
    return g.priority < kPriorityCount ? g.priority : 0;
}
// -1 when unknown.
inline int priority_from_id(const char* s) {
    for (uint8_t i = 0; i < kPriorityCount; ++i)
        if (std::strcmp(s, kPriorityIds[i]) == 0) return i;
    return -1;
}
// Whether `a` wins over `b` in that order.
inline bool outranks(uint8_t order, Source a, Source b) {
    constexpr Source kOrders[kPriorityCount][3] = {
        { Source::Desk, Source::Live, Source::Pixels },
        { Source::Live, Source::Desk, Source::Pixels },
        { Source::Desk, Source::Pixels, Source::Live },
        { Source::Live, Source::Pixels, Source::Desk },
        { Source::Pixels, Source::Desk, Source::Live },
        { Source::Pixels, Source::Live, Source::Desk },
    };
    for (const Source s : kOrders[order < kPriorityCount ? order : 0]) {
        if (s == a) return a != b;
        if (s == b) return false;
    }
    return false;
}

constexpr uint8_t kWebAuthSha256 = 0;  // legacy: SHA-256(salt || password)
constexpr uint8_t kWebAuthPbkdf2 = 1;  // PBKDF2-HMAC-SHA256, kWebAuthIterations
// Enough to make an offline guess (from a leaked NVS image or core dump) cost
// thousands of hashes, little enough for a login on the P4 to stay quick.
constexpr uint32_t kWebAuthIterations = 4096;

// DHCP mode without a DHCP server:
//  link-local — 169.254.x.x (RFC 3927, lwIP AutoIP): what a laptop without
//               DHCP also takes, so the two meet with no setup; DHCP keeps
//               being retried and a lease replaces it.
//  artnet     — 2.x.y.z/8 from the MAC (the Art-Net convention many desks
//               default to); DHCP is retried at the next link-up or reboot.
constexpr uint8_t kIpFallbackLinkLocal = 0;
constexpr uint8_t kIpFallbackArtnet    = 1;
inline const char* ip_fallback_id(uint8_t v) {
    return v == kIpFallbackArtnet ? "artnet" : "linklocal";
}
// -1 when unknown.
inline int ip_fallback_from_id(const char* s) {
    if (std::strcmp(s, "linklocal") == 0) return kIpFallbackLinkLocal;
    if (std::strcmp(s, "artnet") == 0) return kIpFallbackArtnet;
    return -1;
}
// The Art-Net fallback address: 2.<mac3>.<mac4>.<mac5>, host order, /8.
// The two host parts a /8 cannot use (all zeros / all ones) are nudged in.
inline uint32_t artnet_fallback_ip(const uint8_t mac[6]) {
    uint32_t host = (static_cast<uint32_t>(mac[3]) << 16) | (static_cast<uint32_t>(mac[4]) << 8) |
                    mac[5];
    if (host == 0) host = 1;
    if (host == 0xFFFFFF) host = 0xFFFFFE;
    return (2u << 24) | host;
}
constexpr uint32_t kArtnetFallbackMask = 0xFF000000u;
inline bool is_link_local(uint32_t host_order_ip) {
    return (host_order_ip >> 16) == 0xA9FE;  // 169.254/16
}

constexpr uint16_t kMaxSceneFadeMs = 25500;  // what one DMX slot can express (×100 ms)

constexpr uint8_t kLangEnglish = 0;
constexpr uint8_t kLangFrench  = 1;

// Below ~10 % the panel is barely readable, so that is the floor the UI, the
// web form and the console all clamp to — dimming should never cost the screen.
constexpr uint8_t kTftBrightnessMin = 10;

// Universe FSEQ byte 0 lands on (0 = unset = 1).
inline uint16_t fseq_universe(const GlobalConfig& g) {
    return g.fseq_universe ? g.fseq_universe : 1;
}

inline uint8_t speaker_volume_pct(const GlobalConfig& g) {
    return g.speaker_volume > 100 ? 100 : g.speaker_volume;
}

// Effective backlight level, in percent of full brightness. 0 (a config written
// by a pre-dimming firmware, zero-filled on migration) means "unset" = 100 %.
inline uint8_t tft_brightness_pct(const GlobalConfig& g) {
    if (g.tft_brightness == 0) return 100;
    if (g.tft_brightness < kTftBrightnessMin) return kTftBrightnessMin;
    return g.tft_brightness > 100 ? 100 : g.tft_brightness;
}

// Idle attenuation, in percent. 100 = backlight fully off once idle.
inline uint8_t tft_idle_dim_pct(const GlobalConfig& g) {
    return g.tft_idle_dim > 100 ? 100 : g.tft_idle_dim;
}

// Longest inactivity the UI accepts before dimming — an hour is already well
// past any "did it crash?" doubt, and it keeps the menu's step count sane.
constexpr uint16_t kTftDimDelayMaxS = 3600;

inline uint16_t tft_dim_delay_s(const GlobalConfig& g) {
    return g.tft_dim_delay_s > kTftDimDelayMaxS ? kTftDimDelayMaxS : g.tft_dim_delay_s;
}

// Idle dimming is armed only when both halves are set: a delay to wait for and
// an attenuation to apply. Either at 0 keeps the panel at its steady level.
inline bool tft_dim_enabled(const GlobalConfig& g) {
    return tft_dim_delay_s(g) != 0 && tft_idle_dim_pct(g) != 0;
}

// Any integer rate in this range. The pixel budget follows it (the wire, not
// the CPU, is the limit above 60 Hz) — see dmx::logic::max_pixels_for.
constexpr uint8_t kMinRefreshHz     = 20;
constexpr uint8_t kMaxRefreshHz     = 120;
constexpr uint8_t kDefaultRefreshHz = 60;

constexpr uint8_t kFailsafeHold     = 0;
constexpr uint8_t kFailsafeBlackout = 1;
constexpr uint8_t kFailsafeColor    = 2;
constexpr uint8_t kFailsafeScene    = 3;

constexpr uint8_t kMergeHtp = 0;
constexpr uint8_t kMergeLtp = 1;

// ────────────────────────────────────────────────────────────────────────────
// Standalone scenes — parametric effects, no recorded frames
// ────────────────────────────────────────────────────────────────────────────

// A variable-length list: 0..kMaxScenes scenes, created, deleted and
// reordered at run time. Scenes are addressed by list position.
constexpr size_t kMaxScenes    = 30;
constexpr size_t kSceneNameMax = 16;

// Effect ids are persisted: append only, never renumber.
constexpr uint8_t kSceneFxSolid    = 0;
constexpr uint8_t kSceneFxChase    = 1;
constexpr uint8_t kSceneFxRainbow  = 2;
constexpr uint8_t kSceneFxBlobs    = 3;
constexpr uint8_t kSceneFxGradient = 4;
constexpr uint8_t kSceneFxFade     = 5;
constexpr uint8_t kSceneFxTwinkle  = 6;
constexpr uint8_t kSceneFxFire     = 7;
constexpr uint8_t kSceneFxScanner  = 8;
constexpr uint8_t kSceneFxWave     = 9;
constexpr uint8_t kSceneFxStripes  = 10;
constexpr uint8_t kSceneFxCount    = 11;
constexpr size_t kSceneColorsMax   = 4;

// Where a look plays: on everything — all the fixtures, output after output — or
// along a fixture group, over it. The outputs are wiring: no part of the show.
constexpr uint8_t kRowEverything = 0;
constexpr size_t kRows           = kMaxGroups + 1;
inline uint8_t row_of_group(int group) {
    return static_cast<uint8_t>(group + 1);
}
inline int group_of_row(uint8_t row) {  // -1 = everything
    return static_cast<int>(row) - 1;
}

// How an effect spreads over the fixtures it plays on, in their order.
constexpr uint8_t kFixtureModeEach   = 0;  // each fixture plays the effect on its own
constexpr uint8_t kFixtureModeChain  = 1;  // the fixtures end to end, as one strip
constexpr uint8_t kFixtureModeMirror = 2;  // chained over the first half, mirrored on the rest
constexpr uint8_t kFixtureModeStep   = 3;  // a fixture is one pixel: it goes from one to the next
constexpr uint8_t kFixtureModeCount  = 4;
inline const char* fixture_mode_id(uint8_t m) {
    static const char* const kIds[] = { "each", "chain", "mirror", "step" };
    return m < kFixtureModeCount ? kIds[m] : "each";
}

// The layers of the show, one over the other: what each does to what is under it.
constexpr size_t kLayers      = 4;
constexpr uint8_t kBlendCover = 0;  // in its place
constexpr uint8_t kBlendAdd   = 1;  // on top of it
constexpr uint8_t kBlendMax   = 2;  // the brighter of the two
constexpr uint8_t kBlendMask  = 3;  // through it: dark where the layer is dark
constexpr uint8_t kBlendCount = 4;
inline const char* blend_id(uint8_t b) {
    static const char* const kIds[] = { "cover", "add", "max", "mask" };
    return b < kBlendCount ? kIds[b] : "cover";
}

// A fixture-mode byte packs three settings:
//   bits 0-1  the mode above
//   bit  2    reverse: the effect runs from the far end (edges → centre)
//   bits 3-4  the layer it plays on
constexpr uint8_t kSceneReverseBit = 0x04;
inline uint8_t scene_mode_of(uint8_t packed) {
    return packed & 0x03;
}
inline bool scene_reverse_of(uint8_t packed) {
    return (packed & kSceneReverseBit) != 0;
}
inline uint8_t scene_layer_of(uint8_t packed) {
    return (packed >> 3) & 0x03;
}
inline uint8_t pack_scene_mode(uint8_t mode, bool reverse = false, uint8_t layer = 0) {
    if (mode >= kFixtureModeCount) mode = kFixtureModeEach;
    return static_cast<uint8_t>(mode | (reverse ? kSceneReverseBit : 0) |
                                ((layer < kLayers ? layer : 0) << 3));
}

// Display names, indexed by effect id (fixture profiles, TFT).
inline const char* scene_fx_label(uint8_t fx) {
    static const char* const kLabels[] = { "Solid",    "Chase", "Rainbow", "Blobs",
                                           "Gradient", "Fade",  "Twinkle", "Fire",
                                           "Scanner",  "Wave",  "Stripes" };
    static_assert(sizeof(kLabels) / sizeof(kLabels[0]) == kSceneFxCount, "one label per effect");
    return fx < kSceneFxCount ? kLabels[fx] : "Solid";
}

// An effect: a reusable look, with no target — what a scene part or a
// fixture's DMX profile plays. Bytes only, so the struct has no padding and is
// its own NVS record; every field's zero is its neutral value, which lets
// later firmware give the reserved bytes a meaning without a migration.
constexpr size_t kEffectNameMax = 16;

// Effect::ph_wave — the dimmer phaser's waveform. Persisted: append only.
constexpr uint8_t kPhaserNone      = 0;
constexpr uint8_t kPhaserSin       = 1;
constexpr uint8_t kPhaserCos       = 2;
constexpr uint8_t kPhaserRampUp    = 3;
constexpr uint8_t kPhaserRampDown  = 4;
constexpr uint8_t kPhaserTriangle  = 5;
constexpr uint8_t kPhaserPwm       = 6;
constexpr uint8_t kPhaserBump      = 7;
constexpr uint8_t kPhaserWaveCount = 8;

inline const char* phaser_wave_id(uint8_t w) {
    static const char* const kIds[] = { "none",      "sin",      "cos", "ramp_up",
                                        "ramp_down", "triangle", "pwm", "bump" };
    static_assert(sizeof(kIds) / sizeof(kIds[0]) == kPhaserWaveCount, "one id per waveform");
    return w < kPhaserWaveCount ? kIds[w] : "none";
}
inline int phaser_wave_from_id(const char* s) {
    for (uint8_t w = 0; w < kPhaserWaveCount; ++w)
        if (std::strcmp(s, phaser_wave_id(w)) == 0) return w;
    return -1;
}

// Effect::flags
constexpr uint8_t kEffectDimmerInvert  = 0x01;  // intensity negative of the whole effect
constexpr uint8_t kEffectPhaserReverse = 0x02;  // the phaser travels the other way
constexpr uint8_t kEffectFlagsMask     = 0x03;

struct Effect {
    char name[kEffectNameMax];           // NUL-terminated
    uint8_t generator;                   // kSceneFx*
    uint8_t speed;                       // per generator — see fill_effect_run
    uint8_t param;                       // per generator; 0 = its default
    uint8_t num_colors;                  // 1..kSceneColorsMax; 0 reads as 1
    uint8_t colors[kSceneColorsMax][3];  // RGB
    uint8_t ph_wave;                     // kPhaser*; 0 = no dimmer phaser
    uint8_t ph_rate;                     // 1/20 Hz per unit; 0 = a still wave
    uint8_t ph_spread;                   // 1/16 cycle along the run; 0 = every pixel in phase
    uint8_t ph_width;                    // share of the cycle the wave takes, n/255; 0 = all of it
    uint8_t ph_low;                      // dimmer floor
    uint8_t flags;                       // kEffect*
    uint8_t block;                       // N neighbouring pixels share a value; 0/1 = off
    uint8_t groups;                      // the pattern repeats every N; 0/1 = off
    uint8_t wings;                       // the run splits in N mirrored parts; 0/1 = off
    uint8_t ph_attack;                   // PWM: share of the lit part spent fading in, n/255
    uint8_t ph_decay;                    // PWM: share of the lit part spent fading out, n/255
    uint8_t reserved[5];
};
static_assert(sizeof(Effect) == 48, "Effect is an NVS record: bytes only, no padding");

inline uint8_t effect_num_colors(const Effect& e) {
    if (e.num_colors == 0) return 1;
    return e.num_colors > kSceneColorsMax ? static_cast<uint8_t>(kSceneColorsMax) : e.num_colors;
}

inline void sanitize_effect(Effect& e) {
    close_name(e.name);
    if (e.generator >= kSceneFxCount) e.generator = kSceneFxSolid;
    e.num_colors = effect_num_colors(e);
    if (e.ph_wave >= kPhaserWaveCount) e.ph_wave = kPhaserNone;
    e.flags &= kEffectFlagsMask;
    std::memset(e.reserved, 0, sizeof(e.reserved));
}

// ── Effect bank, palettes, scenes ───────────────────────────────────────────
// The effect bank: 0..kMaxEffects looks, addressed by list position. 31 so the
// bank fits one DMX channel in bands of 8 (band 0 = none). NVS image: the
// header then `count` records.
constexpr size_t kMaxEffects = 31;
struct EffectBank {
    uint8_t count;
    uint8_t reserved[3];
    Effect effects[kMaxEffects];
};
static_assert(sizeof(EffectBank) == 4 + kMaxEffects * sizeof(Effect), "EffectBank is packed");
inline size_t effect_bank_bytes(size_t count) {
    return 4 + count * sizeof(Effect);
}

// The palette bank: named colour presets. An effect is a pattern that takes a
// number of colours; a palette is where a scene, the Live screen or a desk
// takes them from. The effect's own colours are what it plays without one.
// One colour makes a solid, several a palette. 63 fit one DMX channel in bands
// of 4. NVS image: the header then `count` records.
constexpr size_t kMaxPalettes = 63;
struct Palette {
    char name[kEffectNameMax];           // NUL-terminated
    uint8_t num_colors;                  // 1..kSceneColorsMax; 0 reads as 1
    uint8_t colors[kSceneColorsMax][3];  // RGB
    uint8_t reserved[3];
};
static_assert(sizeof(Palette) == 32, "Palette is an NVS record: bytes only, no padding");
struct PaletteBank {
    uint8_t count;
    uint8_t reserved[3];
    Palette palettes[kMaxPalettes];
};
static_assert(sizeof(PaletteBank) == 4 + kMaxPalettes * sizeof(Palette), "PaletteBank is packed");
inline size_t palette_bank_bytes(size_t count) {
    return 4 + count * sizeof(Palette);
}

inline uint8_t palette_num_colors(const Palette& p) {
    if (p.num_colors == 0) return 1;
    return p.num_colors > kSceneColorsMax ? static_cast<uint8_t>(kSceneColorsMax) : p.num_colors;
}

inline void sanitize_palette(Palette& p) {
    close_name(p.name);
    p.num_colors = palette_num_colors(p);
    std::memset(p.reserved, 0, sizeof(p.reserved));
}

// `e` in the colours of `p`. It keeps at most the number it takes: a palette
// with fewer leaves it fewer (a red chase has one head, not three the same;
// red stripes alternate with black). The slots past that count repeat the
// palette, for a desk that overrides only a later colour.
inline void apply_palette(Effect& e, const Palette& p) {
    const uint8_t want = effect_num_colors(e), have = palette_num_colors(p);
    e.num_colors = want < have ? want : have;
    for (size_t k = 0; k < kSceneColorsMax; ++k)
        std::memcpy(e.colors[k], p.colors[k % have], 3);
}

// A scene: a memory of which effect plays where, in which colours. Each part
// sends one effect of the bank to everything or along a fixture group, on one of
// the layers; a place of a layer belongs to one part at most.
constexpr size_t kMaxSceneParts = 12;
// In place of an effect of the bank: the colours alone, still — one over the
// whole run, or several blended along it. White without a palette.
constexpr uint8_t kSteadyEffect = 0xFE;
// The one everything plays on that layer, in the colours of the part.
constexpr uint8_t kSameEffect = 0xFD;
// No light at all.
constexpr uint8_t kBlackEffect = 0xFC;
// They follow the indices down from -1 where an effect is written as a number.
inline int effect_number(uint8_t effect) {
    return effect >= kBlackEffect ? effect - 0xFF : effect;
}
inline uint8_t effect_of_number(int n) {
    return static_cast<uint8_t>(n < 0 ? 0xFF + n : n);
}

// How an effect crosses the stage plan rather than run along its fixtures: it
// is drawn on one line laid over the stage, and every LED takes the colour of
// the place where it hangs (dmx_manager's across_logic.h).
//   sweep    from one side to the other, the way `turn` points
//   circles  from a point outwards
//   radar    around a point, clockwise from `turn`
// The turn is in degrees, clockwise from the right: 90 is down, as y is on the
// plan. The point sits in the box around the fixtures the effect plays on, 0
// to 255 from one side to the other, 128 in the middle.
constexpr uint8_t kAcrossOff     = 0;
constexpr uint8_t kAcrossSweep   = 1;
constexpr uint8_t kAcrossCircles = 2;
constexpr uint8_t kAcrossRadar   = 3;
constexpr uint8_t kAcrossCount   = 4;
constexpr int kAcrossTurns       = 360;
inline const char* across_id(uint8_t shape) {
    static const char* const kIds[] = { "off", "sweep", "circles", "radar" };
    return shape < kAcrossCount ? kIds[shape] : "off";
}
// Bytes only and zero when it does not cross: parts are compared as they are,
// and a record of before it reads as it always played.
struct Across {
    uint8_t bits;      // the shape (0-1), kAcrossPhaserOnly, bit 8 of the turn
    uint8_t turn_low;  // the other bits of it
    uint8_t cx, cy;    // the point ^ 0x80: 0 in the middle
};
constexpr uint8_t kAcrossPhaserOnly = 0x04;  // the pattern stays on its fixtures
constexpr uint8_t kAcrossTurnBit    = 0x08;
inline uint8_t across_shape(const Across& a) {
    return a.bits & 0x03;
}
inline bool across_phaser_only(const Across& a) {
    return (a.bits & kAcrossPhaserOnly) != 0;
}
inline int across_turn(const Across& a) {
    return ((a.bits & kAcrossTurnBit) ? 256 : 0) + a.turn_low;
}
inline uint8_t across_x(const Across& a) {
    return a.cx ^ 0x80;
}
inline uint8_t across_y(const Across& a) {
    return a.cy ^ 0x80;
}
inline Across make_across(uint8_t shape, int turn = 0, uint8_t x = 128, uint8_t y = 128,
                          bool phaser_only = false) {
    if (shape == kAcrossOff || shape >= kAcrossCount) return Across{};
    turn = (turn % kAcrossTurns + kAcrossTurns) % kAcrossTurns;
    return Across{ static_cast<uint8_t>(shape | (phaser_only ? kAcrossPhaserOnly : 0) |
                                        (turn > 255 ? kAcrossTurnBit : 0)),
                   static_cast<uint8_t>(turn), static_cast<uint8_t>(x ^ 0x80),
                   static_cast<uint8_t>(y ^ 0x80) };
}
inline Across sanitize_across(const Across& a) {
    return make_across(across_shape(a), across_turn(a), across_x(a), across_y(a),
                       across_phaser_only(a));
}

struct ScenePart {
    uint8_t row;           // kRowEverything or row_of_group
    uint8_t effect;        // index in the effect bank, or k*Effect; a missing one is black
    uint8_t fixture_mode;  // pack_scene_mode: kFixtureMode*, the direction, the layer
    uint8_t palette;       // index in the palette bank + 1; 0 (or missing) = the effect's colours
    Across across;         // over the stage; the mode then holds for what does not cross it
};
static_assert(sizeof(ScenePart) == 8, "bytes only: parts are compared and packed as they are");
struct SceneLayer {
    uint8_t blend;  // kBlend*
    uint8_t dim;    // what its level leaves out: 0 = full, 255 = none of it
};
struct Scene {
    char name[kSceneNameMax];  // NUL-terminated
    uint8_t num_parts;
    uint8_t reserved[3];
    SceneLayer layers[kLayers];
    ScenePart parts[kMaxSceneParts];
};
struct SceneBank {
    uint8_t count;
    uint8_t reserved[3];
    Scene scenes[kMaxScenes];
};

// What NVS keeps of the scenes: the count, then each one to its last part.
constexpr size_t kSceneHead     = offsetof(Scene, parts);
constexpr size_t kSceneBytesMax = 1 + kMaxScenes * sizeof(Scene);
static_assert(kSceneHead == kSceneNameMax + 4 + 2 * kLayers, "Scene is packed: no padding");
inline size_t pack_scenes(const SceneBank& bank, uint8_t* out) {
    size_t n = 0;
    out[n++] = bank.count;
    for (size_t i = 0; i < bank.count && i < kMaxScenes; ++i) {
        const size_t bytes = kSceneHead + bank.scenes[i].num_parts * sizeof(ScenePart);
        std::memcpy(out + n, &bank.scenes[i], bytes);
        n += bytes;
    }
    return n;
}
// False, the bank empty, when that is not what `in` holds.
inline bool unpack_scenes(const uint8_t* in, size_t bytes, SceneBank& bank) {
    std::memset(&bank, 0, sizeof(bank));
    if (bytes < 1 || in[0] > kMaxScenes) return false;
    size_t n = 1, i = 0;
    for (; i < in[0] && n + kSceneHead <= bytes; ++i) {
        const size_t parts = in[n + offsetof(Scene, num_parts)];
        const size_t size  = kSceneHead + parts * sizeof(ScenePart);
        if (parts > kMaxSceneParts || n + size > bytes) break;
        std::memcpy(&bank.scenes[i], in + n, size);
        n += size;
    }
    if (i == in[0] && n == bytes) {
        bank.count = in[0];
        return true;
    }
    std::memset(&bank, 0, sizeof(bank));
    return false;
}

// The fixture group a part plays on, -1 = everything.
inline int part_group(const ScenePart& p) {
    return group_of_row(p.row);
}
inline uint8_t part_layer(const ScenePart& p) {
    return scene_layer_of(p.fixture_mode);
}
// The palette a part gives its effect, -1 = the effect's own colours.
inline int part_palette(const ScenePart& p) {
    return static_cast<int>(p.palette) - 1;
}

// The places the scene plays on, bit r = row r, on one layer or on any of them (-1).
inline uint32_t scene_rows(const Scene& s, int layer = -1) {
    uint32_t m = 0;
    for (size_t i = 0; i < s.num_parts && i < kMaxSceneParts; ++i)
        if (layer < 0 || part_layer(s.parts[i]) == layer) m |= 1u << s.parts[i].row;
    return m;
}

// What the scene plays on a place of a layer, nullptr when it leaves it alone.
inline const ScenePart* scene_part(const Scene& s, size_t layer, uint8_t row) {
    for (size_t i = 0; i < s.num_parts && i < kMaxSceneParts; ++i)
        if (s.parts[i].row == row && part_layer(s.parts[i]) == layer) return &s.parts[i];
    return nullptr;
}
// The layer whose parts it plays on `layer`, which it can be put on with none there:
// that of its first part then.
inline size_t scene_layer_for(const Scene& s, size_t layer) {
    return s.num_parts && !scene_rows(s, static_cast<int>(layer)) ? part_layer(s.parts[0]) : layer;
}
// The same when it is called on a place, which any scene can be: failing a part
// of its own, what everything plays on that layer, then the scene's first part.
inline const ScenePart* scene_part_for(const Scene& s, size_t layer, uint8_t row) {
    layer = scene_layer_for(s, layer);
    if (const ScenePart* p = scene_part(s, layer, row)) return p;
    if (const ScenePart* p = scene_part(s, layer, kRowEverything)) return p;
    return s.num_parts && part_layer(s.parts[0]) == layer ? &s.parts[0] : nullptr;
}

// Puts `p` in place of the scene's part `k` (num_parts = a new one). A part that
// was there on the same place goes. Returns its index then, -1 (nothing done)
// when the scene is full.
inline int scene_set_part(Scene& s, size_t k, const ScenePart& p) {
    ScenePart kept[kMaxSceneParts] = {};
    size_t n                       = 0;
    int at                         = -1;
    for (size_t i = 0; i < s.num_parts || i == k; ++i) {
        const ScenePart q = i == k ? p : s.parts[i];
        if (i == k)
            at = static_cast<int>(n);
        else if (q.row == p.row && part_layer(q) == part_layer(p))
            continue;
        if (n == kMaxSceneParts) return -1;
        kept[n++] = q;
    }
    std::memcpy(s.parts, kept, sizeof(kept));
    s.num_parts = static_cast<uint8_t>(n);
    return at;
}

// Parts without a place go; one claimed twice stays with the first part.
inline void sanitize_scene(Scene& s) {
    close_name(s.name);
    const size_t n = s.num_parts > kMaxSceneParts ? kMaxSceneParts : s.num_parts;
    s.num_parts    = 0;
    for (size_t i = 0; i < n; ++i) {
        ScenePart p = s.parts[i];
        if (p.row >= kRows || scene_part(s, part_layer(p), p.row)) continue;
        p.fixture_mode = pack_scene_mode(scene_mode_of(p.fixture_mode),
                                         scene_reverse_of(p.fixture_mode), part_layer(p));
        p.across       = sanitize_across(p.across);
        if (p.palette > kMaxPalettes) p.palette = 0;
        s.parts[s.num_parts++] = p;
    }
    for (size_t i = s.num_parts; i < kMaxSceneParts; ++i)
        s.parts[i] = ScenePart{};
    for (size_t l = 0; l < kLayers; ++l)
        if (s.layers[l].blend >= kBlendCount || !scene_rows(s, static_cast<int>(l)))
            s.layers[l] = SceneLayer{};
    std::memset(s.reserved, 0, sizeof(s.reserved));
}

// A one-part scene: `effect` on `row`. `fixture_mode` may carry the reverse bit.
inline Scene make_scene(const char* name, uint8_t effect, uint8_t row = kRowEverything,
                        uint8_t fixture_mode = kFixtureModeEach) {
    Scene s{};
    for (size_t i = 0; i + 1 < kSceneNameMax && name[i]; ++i)
        s.name[i] = name[i];
    s.num_parts = 1;
    s.parts[0]  = ScenePart{ row, effect, fixture_mode, 0, {} };
    sanitize_scene(s);
    return s;
}

// ── Triggers ────────────────────────────────────────────────────────────────
// What a button throws over the show, above its layers, for as long as it is
// down, until it is pressed again, or once: a strobe, a blinder, a sweep, a
// blackout. An effect in its colours — or a whole scene, cut in.
constexpr size_t kMaxTriggers    = 32;
constexpr uint8_t kTriggerHeld   = 0;
constexpr uint8_t kTriggerToggle = 1;
constexpr uint8_t kTriggerOnce   = 2;
constexpr uint8_t kTriggerCount  = 3;
inline const char* trigger_mode_id(uint8_t m) {
    static const char* const kIds[] = { "held", "toggle", "once" };
    return m < kTriggerCount ? kIds[m] : "held";
}
constexpr uint16_t kMaxTriggerMs  = 30000;
constexpr uint8_t kMaxTriggerHz10 = 250;
struct Trigger {
    char name[kEffectNameMax];  // NUL-terminated
    uint8_t scene;              // index in the scene list + 1, in place of what follows; 0 = none
    uint8_t effect;             // as ScenePart's, and so the next three
    uint8_t fixture_mode;
    uint8_t palette;
    Across across;
    uint8_t mode;         // kTrigger*
    uint8_t blend;        // kBlend*
    uint8_t dim;          // what its level leaves out
    uint8_t strobe_hz10;  // tenths of Hz, 0 = steady
    uint8_t speed;        // a tempo over the effect's own, 0 = as stored (EffectOverride::speed)
    uint8_t reserved;
    uint16_t fade_in, fade_out;  // ms
    uint16_t length;             // ms: of one that plays once
    uint32_t groups;             // bit g = group g, 0 = everything
};
static_assert(sizeof(Trigger) == 40, "Trigger is an NVS record: no padding");
struct TriggerBank {
    uint8_t count;
    uint8_t reserved[3];
    Trigger triggers[kMaxTriggers];
};
inline size_t trigger_bank_bytes(size_t count) {
    return offsetof(TriggerBank, triggers) + count * sizeof(Trigger);
}
inline void sanitize_trigger(Trigger& t) {
    close_name(t.name);
    if (t.scene > kMaxScenes) t.scene = 0;
    if (t.effect == kSameEffect) t.effect = kSteadyEffect;
    t.fixture_mode = pack_scene_mode(scene_mode_of(t.fixture_mode),
                                     scene_reverse_of(t.fixture_mode));
    if (t.palette > kMaxPalettes) t.palette = 0;
    t.across = sanitize_across(t.across);
    if (t.mode >= kTriggerCount) t.mode = kTriggerHeld;
    if (t.blend >= kBlendCount) t.blend = kBlendCover;
    if (t.strobe_hz10 > kMaxTriggerHz10) t.strobe_hz10 = kMaxTriggerHz10;
    for (uint16_t* ms : { &t.fade_in, &t.fade_out, &t.length })
        if (*ms > kMaxTriggerMs) *ms = kMaxTriggerMs;
    if (t.mode == kTriggerOnce && t.length == 0) t.length = 1000;
    t.groups   &= (1u << kMaxGroups) - 1;
    t.reserved  = 0;
}

// Where the item `idx` of a list lands after the list is edited; -1 when it was
// deleted. Keeps what refers to it on the same item, not the same slot.
enum class SceneEdit : uint8_t { Delete, Move };
inline int remap_scene_index(int idx, SceneEdit op, size_t a, size_t b = 0) {
    if (idx < 0) return idx;
    const auto i = static_cast<size_t>(idx);
    if (op == SceneEdit::Delete) {
        if (i == a) return -1;
        return i > a ? idx - 1 : idx;
    }
    if (i == a) return static_cast<int>(b);        // the moved one
    if (a < b && i > a && i <= b) return idx - 1;  // moved down: gap closes up
    if (b < a && i >= b && i < a) return idx + 1;  // moved up: others shift down
    return idx;
}

// ────────────────────────────────────────────────────────────────────────────
// Per-channel configuration
// ────────────────────────────────────────────────────────────────────────────

// Bit clock a fresh channel starts on, and what a zero (pre-clock NVS blob)
// migrates to. Bounds live in led_protocols: they follow from the frame cap.
constexpr uint32_t kDefaultClockHz = 4'000'000;

// What an output is made of: see led::Fixture.
using led::Fixture;
using led::fixture_count;
using led::kMaxFixtures;
using led::kMaxGrouping;
constexpr uint16_t kDefaultFixtureLeds = 144;  // the one fixture of a fresh output
constexpr size_t kMaxProfiles          = 8;    // of a ProfileBank

inline Fixture make_fixture(uint16_t pos, uint16_t len, bool reversed = false,
                            uint8_t profile = 0) {
    return Fixture{ pos, len, 255, { 255, 255, 255 }, 1, 0, profile, reversed };
}
// `f` at another place, as long as it was or not: its settings stay.
inline Fixture moved_fixture(Fixture f, uint32_t pos, uint32_t len) {
    f.pos = static_cast<uint16_t>(pos);
    f.len = static_cast<uint16_t>(len);
    return f;
}

// Sorts by position, drops empty / out-of-range / overlapping fixtures (the
// later one of an overlap goes) and packs the rest first. Returns the count.
inline size_t normalize_fixtures(Fixture* f, size_t n) {
    size_t used = 0;
    for (size_t i = 0; i < n; ++i)
        if (f[i].len && f[i].pos < led::kMaxPixelsPerChannel) f[used++] = f[i];
    for (size_t i = 1; i < used; ++i)
        for (size_t j = i; j > 0 && f[j].pos < f[j - 1].pos; --j) {
            const Fixture t = f[j];
            f[j]            = f[j - 1];
            f[j - 1]        = t;
        }
    size_t out = 0;
    for (size_t i = 0; i < used; ++i) {
        if (out && f[i].pos < static_cast<uint32_t>(f[out - 1].pos) + f[out - 1].len) continue;
        f[out++] = f[i];
    }
    for (size_t i = out; i < n; ++i)
        f[i] = Fixture{};
    return out;
}

// How a channel's pixels fill its DMX universes (ChannelConfig::packing).
constexpr uint8_t kPackContinuous  = 0;  // byte after byte: a pixel may straddle two universes
constexpr uint8_t kPackWholePixels = 1;  // whole pixels only (170 RGB / 128 RGBW per universe)
constexpr uint8_t kPackPerFixture  = 2;  // each fixture from slot 1 of a new universe, whole pixels
constexpr uint8_t kPackFixtureColour = 3;  // one colour per fixture: 3 (RGBW: 4) channels a bar
constexpr uint8_t kPackCount         = 4;
// ChannelConfig::packing also carries what drives the output from the network,
// each on its own address range:
//   pixel mapping    every LED has its DMX channels, from (universe_start,
//                    dmx_start), laid out as the low bits say — on unless
//                    kChanNoPixelMap;
//   fixture control  each fixture takes the channels of its DMX profile, one
//                    after the other from the fixture address (fix_universe,
//                    fix_dmx_start); a fixture never straddles two universes,
//                    kChanFixtureCtl.
// Both: a fixture whose Effect channel is at 0 shows its pixels, under its
// dimmer and shutter; above 0 it plays the effect of the bank. Neither: the
// output takes no universe and only plays scenes. Zero is pixel mapping alone.
constexpr uint8_t kPackLayoutMask = 0x07;
constexpr uint8_t kChanFixtureCtl = 0x40;
constexpr uint8_t kChanNoPixelMap = 0x80;
// What an RGBW fixture does with its white LED (Fixture::white), for the colours
// the box makes itself (effects, scenes, fixtures, failsafe, identify) — never the
// pixels a desk sends: substitute takes the white the three colours share off them
// and onto W, add puts it on W as well (brighter, pastels whiten), off leaves W
// dark. On a RibBit line the bar does it, and keeps the setting.
constexpr uint8_t kWhiteSubstitute = 0;
constexpr uint8_t kWhiteOff        = 1;
constexpr uint8_t kWhiteAdd        = 2;
constexpr uint8_t kWhiteCount      = 3;
inline const char* white_mode_id(uint8_t m) {
    static const char* const kIds[] = { "substitute", "off", "add" };
    return m < kWhiteCount ? kIds[m] : kIds[0];
}
inline int white_mode_from_id(const char* s) {
    for (uint8_t m = 0; m < kWhiteCount; ++m)
        if (std::strcmp(s, white_mode_id(m)) == 0) return m;
    return -1;
}
// Ids of the layouts. packing_id() takes the layout bits of a packing byte.
inline const char* packing_id(uint8_t p) {
    static const char* const kIds[]  = { "continuous", "whole", "fixture", "colour" };
    p                               &= kPackLayoutMask;
    return p < kPackCount ? kIds[p] : "continuous";
}
inline int packing_from_id(const char* s) {
    for (uint8_t p = 0; p < kPackCount; ++p)
        if (std::strcmp(s, packing_id(p)) == 0) return p;
    return -1;
}

struct ChannelConfig {
    led::Protocol protocol;
    led::ColorOrder color_order;
    uint16_t universe_start;  // 1..32767; what a DMX512 port copies
    uint16_t dmx_start;       // 1..512; of a DMX512 port, its first slot
    // Pixels an effect or a desk writes: what the fixtures add up to (see
    // led::fixture_pixels), never set by hand.
    uint16_t pixel_count;
    uint32_t clock_hz;      // only for clocked protocols
    uint16_t fix_universe;  // the fixture address
    uint16_t fix_slot;      // 0..511
    // How the pixels fill the DMX universes (kPack*), and the kChan* switches.
    uint8_t packing;
    uint8_t gamma_x10;  // 10 = linear .. 40 = gamma 4.0
    // Dead LEDs (normalized: sorted, merged, used slots first).
    led::PixelGap gaps[led::kMaxPixelGaps];
    // Fixtures (normalized, one at least). Last: a record stops with the last one
    // in use (channel_bytes).
    Fixture fixtures[kMaxFixtures];
};
inline size_t channel_bytes(const ChannelConfig& c) {
    return offsetof(ChannelConfig, fixtures) +
           fixture_count(c.fixtures, kMaxFixtures) * sizeof(Fixture);
}

// The pixel layout (kPackContinuous .. kPackFixtureColour).
inline uint8_t pixel_layout(const ChannelConfig& c) {
    const uint8_t l = c.packing & kPackLayoutMask;
    return l < kPackCount ? l : kPackContinuous;
}
inline bool pixel_mapped(const ChannelConfig& c) {
    return !(c.packing & kChanNoPixelMap);
}
inline bool fixture_controlled(const ChannelConfig& c) {
    return (c.packing & kChanFixtureCtl) != 0;
}
// Where the fixtures' channels start.
inline uint16_t fix_universe(const ChannelConfig& c) {
    return c.fix_universe;
}
inline uint16_t fix_dmx_start(const ChannelConfig& c) {  // 1..512
    return static_cast<uint16_t>(c.fix_slot + 1);
}
inline void set_fix_address(ChannelConfig& c, uint16_t universe, uint16_t dmx_start) {
    c.fix_universe = static_cast<uint16_t>(universe & 0x7FFF);
    c.fix_slot     = dmx_start >= 1 && dmx_start <= 512 ? static_cast<uint16_t>(dmx_start - 1)
                                                        : uint16_t{ 0 };
}
inline void set_pixel_layout(ChannelConfig& c, uint8_t layout) {
    c.packing = static_cast<uint8_t>((c.packing & ~kPackLayoutMask) |
                                     (layout < kPackCount ? layout : kPackContinuous));
}
// Which of the two drive the output; the pixel layout and both addresses stay.
inline void set_dmx_modes(ChannelConfig& c, bool pixels, bool fixtures) {
    c.packing = static_cast<uint8_t>(pixel_layout(c) | (pixels ? 0 : kChanNoPixelMap) |
                                     (fixtures ? kChanFixtureCtl : 0));
}

// Where the output ends on the wire: just past its last fixture (physical).
inline uint16_t fixtures_end(const ChannelConfig& c) {
    const size_t n = fixture_count(c.fixtures, kMaxFixtures);
    return n ? static_cast<uint16_t>(c.fixtures[n - 1].pos + c.fixtures[n - 1].len) : 0;
}
// LEDs of a fixture that light: not the dead ones.
inline uint32_t live_leds(const ChannelConfig& c, const Fixture& f) {
    const size_t ng = led::gap_count(c.gaps, led::kMaxPixelGaps);
    return led::live_within(uint32_t{ f.pos } + f.len, c.gaps, ng) -
           led::live_within(f.pos, c.gaps, ng);
}
inline uint32_t live_leds(const ChannelConfig& c) {
    uint32_t n = 0;
    for (size_t k = 0; k < fixture_count(c.fixtures, kMaxFixtures); ++k)
        n += live_leds(c, c.fixtures[k]);
    return n;
}
// Brings pixel_count in step with the fixtures.
inline void count_pixels(ChannelConfig& c) {
    uint32_t n = 0;
    for (size_t k = 0; k < fixture_count(c.fixtures, kMaxFixtures); ++k)
        n += led::fixture_pixels(live_leds(c, c.fixtures[k]), c.fixtures[k].grouping);
    c.pixel_count = static_cast<uint16_t>(n);
}
// The output with the first `leds` LEDs of its wire alone.
inline void cut_wire(ChannelConfig& c, uint32_t leds) {
    if (fixtures_end(c) <= leds) return;
    for (Fixture& f : c.fixtures) {
        if (f.pos >= leds)
            f = Fixture{};
        else if (uint32_t{ f.pos } + f.len > leds)
            f.len = static_cast<uint16_t>(leds - f.pos);
    }
    count_pixels(c);
}

// One fixture over the first `leds` LEDs: the plainest output there is.
inline void set_one_fixture(ChannelConfig& c, uint16_t leds) {
    std::memset(c.fixtures, 0, sizeof(c.fixtures));
    c.fixtures[0] = make_fixture(0, leds);
    count_pixels(c);
}

// Fixtures in order, one at least, none past the last LED of the wire, their
// settings within bounds; and pixel_count, what they come to.
inline void sanitize_fixtures(ChannelConfig& c) {
    for (Fixture& f : c.fixtures) {
        if (f.pos < led::kMaxPixelsPerChannel &&
            f.pos + size_t{ f.len } > led::kMaxPixelsPerChannel)
            f.len = static_cast<uint16_t>(led::kMaxPixelsPerChannel - f.pos);
        if (f.grouping < 1) f.grouping = 1;
        if (f.grouping > kMaxGrouping) f.grouping = kMaxGrouping;
        if (f.white >= kWhiteCount) f.white = kWhiteSubstitute;
        if (f.profile >= kMaxProfiles) f.profile = 0;
    }
    if (!normalize_fixtures(c.fixtures, kMaxFixtures))
        c.fixtures[0] = make_fixture(0, kDefaultFixtureLeds);
    // Every LED marked dead would leave an output with nothing to drive.
    if (live_leds(c) == 0) std::memset(c.gaps, 0, sizeof(c.gaps));
    count_pixels(c);
}

// On a RibBit line the fixtures are its bars, in the order of the cable, as many as
// the output can send, and no LED is dead. Each keeps the settings of the fixture
// that was there, when it is as long: a bar that replaces another takes its place.
// Its white LED does what the bar says. Returns how many; 0 when no bar is known,
// and the output stays as it was.
inline size_t take_bars(ChannelConfig& c, const ribbit::Line& line) {
    Fixture bars[kMaxFixtures]{};
    size_t n    = 0;
    uint16_t at = 0;
    for (int i; n < kMaxFixtures && (i = ribbit::card_of_bar(line, n)) >= 0; ++n) {
        const ribbit::Card& card = line.cards[i];
        const Fixture& was       = c.fixtures[n];
        bars[n]                  = was.len == card.pixels ? moved_fixture(was, at, was.len)
                                                          : make_fixture(at, card.pixels);
        bars[n].white = ribbit::has_white(card) ? ribbit::white_mode(card) : kWhiteSubstitute;
        at            = static_cast<uint16_t>(at + card.pixels);
    }
    if (!n) return 0;
    std::memcpy(c.fixtures, bars, sizeof(c.fixtures));
    std::memset(c.gaps, 0, sizeof(c.gaps));
    count_pixels(c);
    return n;
}
// Whether fixture `k` of an output has a white LED to set: all those of an RGBW
// strip, the bars of a line (`line`, in the order of the cable) that carry one.
inline bool has_white_led(const ChannelConfig& c, const ribbit::Line& line, size_t k) {
    if (!led::is_line(c.protocol)) return led::is_rgbw(c.protocol);
    const int card = ribbit::card_of_bar(line, k);
    return card >= 0 && ribbit::has_white(line.cards[card]);
}
// The same LEDs in the same fixtures, whatever their settings.
inline bool same_leds(const ChannelConfig& a, const ChannelConfig& b) {
    for (size_t k = 0; k < kMaxFixtures; ++k)
        if (a.fixtures[k].len != b.fixtures[k].len ||
            (a.fixtures[k].len && a.fixtures[k].pos != b.fixtures[k].pos))
            return false;
    return led::gap_count(a.gaps, led::kMaxPixelGaps) ==
               led::gap_count(b.gaps, led::kMaxPixelGaps) &&
           std::memcmp(a.gaps, b.gaps, sizeof(a.gaps)) == 0;
}

// Every value within its bounds. Called after every load and before every save.
inline void sanitize_channel(ChannelConfig& c, bool v2_shield = false) {
    // What this box has not (RibBit and DMX512 without the V2 shield, an unknown
    // value) leaves the output off.
    if (!led::offered(c.protocol, v2_shield)) c.protocol = led::Protocol::Off;
    // A clock under led::kMinClockHz inflates a clocked frame past
    // kMaxSamplesPerFrame, and the output backend then refuses every frame —
    // the channel goes dark.
    if (c.clock_hz == 0)
        c.clock_hz = kDefaultClockHz;
    else if (c.clock_hz < led::kMinClockHz)
        c.clock_hz = led::kMinClockHz;
    else if (c.clock_hz > led::kMaxClockHz)
        c.clock_hz = led::kMaxClockHz;
    if (c.gamma_x10 < 10 || c.gamma_x10 > 40) c.gamma_x10 = 10;
    // Keep color_order in range (the name table is indexed by it). Index 8 is
    // RBGW now; the RGBWW order it held until 2026-06 (v0.1.x) was dropped.
    if (static_cast<uint8_t>(c.color_order) >= static_cast<uint8_t>(led::ColorOrder::COUNT))
        c.color_order = led::ColorOrder::RGBW;
    // An order of the other family (a protocol changed, a console or API set)
    // would send a dark W on a colour wire, or no W at all.
    c.color_order = led::order_for_protocol(c.protocol, c.color_order);
    for (auto& g : c.gaps)
        if (g.pos >= led::kMaxPixelsPerChannel) g.len = 0;
    led::normalize_gaps(c.gaps, led::kMaxPixelGaps);
    sanitize_fixtures(c);
    c.fix_universe &= 0x7FFF;
    if (c.fix_slot > 511) c.fix_slot = 0;
    c.packing &= kPackLayoutMask | kChanNoPixelMap | kChanFixtureCtl;
    if ((c.packing & kPackLayoutMask) >= kPackCount)
        c.packing = static_cast<uint8_t>(c.packing & ~kPackLayoutMask);
}

// ────────────────────────────────────────────────────────────────────────────
// API
// ────────────────────────────────────────────────────────────────────────────

// The shield under the controller, as the boot read it (shield::look).
enum class Shield : uint8_t {
    V1,         // every shield before V2: nothing on it says so
    V2,         // isolated outputs, RibBit lines
    Unknown,    // the bus it is read on did not work: the one of the last boot
    Simulated,  // bench build: a V1 that offers what a V2 does, on cards that do not exist
};
// Before init(), which settles Unknown and remembers a V2.
void set_shield(Shield seen);
// What needs the V2 shield is offered by this alone: RibBit, its search for the
// cards, the 48 V line screen, the DMX512 ports.
bool shield_v2();
// Whether it is there for real: its pins, its one clock, its inverted DATA.
bool shield_v2_wired();
bool shield_simulated();

// The cards of the RibBit line of an output, as the search found them. Empty on
// any other output, and without the V2 shield. Setting them makes their bars the
// fixtures of an output that is on RibBit.
const ribbit::Line& get_line(size_t channel_index);
bool set_line(size_t channel_index, const ribbit::Line& line);
// Why `c` is no change for an output whose bars are known: it moves or resizes
// its fixtures. Null when it is fine. set_channel keeps to the bars either way.
const char* refuse_fixtures(size_t channel_index, const ChannelConfig& c);

// Must be called once before any other API. Initializes NVS partition and
// loads defaults if the namespace is empty.
void init();

// Read-only access to current cached config (returns reference into static storage).
// Holds the config lock (recursive) for a read-modify-write:
//   { config::ScopedLock lock; auto g = config::get_global(); g.x = 1; config::set_global(g); }
class ScopedLock {
  public:
    ScopedLock();
    ~ScopedLock();
    ScopedLock(const ScopedLock&)            = delete;
    ScopedLock& operator=(const ScopedLock&) = delete;
};

const GlobalConfig& get_global();
const ChannelConfig& get_channel(size_t channel_index);

// Mutating helpers — write to NVS and update the cache atomically.
// Return true on success.
bool set_global(const GlobalConfig& cfg);
bool set_channel(size_t channel_index, const ChannelConfig& cfg);

// Effect bank (RAM-cached, NVS-persisted like channels). Out-of-range reads
// return a blank (black, still) effect rather than aliasing another one.
size_t num_effects();
const Effect& get_effect(size_t effect_index);
// A consistent copy without the config lock (render path). False, with `out`
// blanked, past the last effect.
bool copy_effect(size_t effect_index, Effect& out);
bool set_effect(size_t effect_index, const Effect& effect);
// add_effect returns the new index, -1 when the bank is full.
int add_effect(const Effect& effect);
// True while a scene part or a trigger plays the effect.
bool effect_in_use(size_t effect_index);
// Refused (false) while the effect is in use: the scenes would lose their look.
// The parts that pointed past it follow their effect.
bool delete_effect(size_t effect_index);
bool move_effect(size_t from, size_t to);
// Replaces the whole bank (backup restore). count is clamped to kMaxEffects.
bool replace_effects(const Effect* effects, size_t count);

// Palette bank, with the effect bank's rules: a palette a scene part or a trigger
// uses is not deleted, and they follow the list's edits.
size_t num_palettes();
const Palette& get_palette(size_t palette_index);
bool copy_palette(size_t palette_index, Palette& out);
bool set_palette(size_t palette_index, const Palette& palette);
int add_palette(const Palette& palette);  // the new index, -1 = full
bool palette_in_use(size_t palette_index);
bool delete_palette(size_t palette_index);
bool move_palette(size_t from, size_t to);
bool replace_palettes(const Palette* palettes, size_t count);  // backup restore

// Scene list. Out-of-range reads return a blank scene (no part).
size_t num_scenes();
const Scene& get_scene(size_t scene_index);
// A consistent copy of a scene without the config lock (render path).
// False, with `out` blanked, past the last scene.
bool copy_scene(size_t scene_index, Scene& out);
// What scene `scene_index` plays on `row` of a layer (scene_part_for): its part
// there, and the part's effect in the part's colours. `bank` and `palette` (-1 =
// the scene's own) put another effect or palette of the banks in their place.
// Read in one go, so a list edit on another task cannot pair a part with the
// wrong effect. False, with both blanked, when the scene has nothing on that
// layer; a part whose effect is gone gives a blank one. `which`: the effect's
// place in the bank, or k*Effect.
constexpr int kNoPalette = -2;  // as `palette`: the effect in its own colours
bool copy_scene_look(size_t scene_index, size_t layer, uint8_t row, Effect& effect, ScenePart& part,
                     int bank = -1, int palette = -1, uint8_t* which = nullptr);
// The effect of a part that is in no scene (the live controls', a trigger's).
void copy_part_look(const ScenePart& part, Effect& effect, int bank = -1, int palette = -1,
                    uint8_t* which = nullptr);
bool set_scene(size_t scene_index, const Scene& scene);  // one that plays: dmx::scene_edit()
// Structural edits also remap boot_scene / failsafe_scene and the triggers'; a
// deleted reference is cleared (boot → none, failsafe scene mode → blackout).
// The playing scene lives in dmx_manager: callers remap it with
// dmx::scene_list_edited(). add_scene returns the new index, -1 when full.
int add_scene(const Scene& scene);
bool delete_scene(size_t scene_index);
bool move_scene(size_t from, size_t to);
// Replaces the whole list (backup restore). count is clamped to kMaxScenes.
bool replace_scenes(const Scene* scenes, size_t count);

// Trigger list. Out-of-range reads return a blank one. Edits move the MIDI links
// to them; what is pressed lives in dmx_manager (dmx::trigger_list_edited).
size_t num_triggers();
const Trigger& get_trigger(size_t index);
bool copy_trigger(size_t index, Trigger& out);
bool set_trigger(size_t index, const Trigger& trigger);
int add_trigger(const Trigger& trigger);  // the new index, -1 = full
bool delete_trigger(size_t index);
bool move_trigger(size_t from, size_t to);
bool replace_triggers(const Trigger* triggers, size_t count);  // backup restore

// ── Web UI admin password ───────────────────────────────────────────────────
// Empty/null password clears the hash (auth disabled). Setting a password
// generates a fresh random salt and stores PBKDF2-HMAC-SHA256(password, salt,
// kWebAuthIterations). A hash from an older firmware (single SHA-256) still
// checks, and is upgraded on the first successful check.
// All three are ui_task/console-context only (NVS write path).
// Longer than kMaxWebPasswordLen is refused (false, nothing changes): every
// path that sets or checks a password must see the same string.
constexpr size_t kMaxWebPasswordLen = 63;
bool set_web_password(const char* password);
bool web_password_set();
bool check_web_password(const char* password);

// PBKDF2-HMAC-SHA256 with a 32-byte output (one block), exposed for tests.
void pbkdf2_sha256(const uint8_t* password, size_t password_len, const uint8_t* salt,
                   size_t salt_len, uint32_t iterations, uint8_t out[32]);

// ────────────────────────────────────────────────────────────────────────────
// DMX control universe ("personality")
// ────────────────────────────────────────────────────────────────────────────
// A user-composed fixture mode: from `address` in `universe`, each slot takes
// one DMX channel (two for a 16-bit Master) and drives one show function on
// everything or on a fixture group. The list order is the channel order.

constexpr size_t kMaxControlSlots = 32;

// Persisted: append only, never renumber.
enum class CtlFn : uint8_t {
    None      = 0,  // spare channel (keeps the layout of a desk profile)
    Master    = 1,  // intensity 0..100 % (16-bit with kCtlFlagFine)
    Blackout  = 2,  // >= 128 = outputs dark
    Strobe    = 3,  // 0 = off, 1..255 = 1..25 Hz
    Scene     = 4,  // bands of 8: 0-7 = no scene, 8-15 = scene 1, ...
    Speed     = 5,  // 0 = the effect's own, 1..255 = override
    Param     = 6,  // 0 = the effect's own, 1..255 = override
    Red       = 7,  // colour `index` override (R, G and B all 0 = the effect's own)
    Green     = 8,
    Blue      = 9,
    Effect    = 10,  // generator: 0 = the effect's own, 1..255 spread over the generators
    Fade      = 11,  // scene crossfade, value × 100 ms
    Fseq      = 12,  // bands of 8: 0-7 = stop, 8-15 = file 1, ...
    Direction = 13,  // 0 = the part's own, 1-127 = forward, 128-255 = from the far end
    FixMode   = 14,  // 0 = the part's own, 1-63 each, 64-127 chain, 128-191 mirror,
                     // 192-255 step
    // What follows acts, like Speed and Param, on the effect a scene plays.
    Bank     = 15,  // bands of 8: 0-7 = the scene's own effect, 8-15 = effect 1 of the bank, ...
    PhWave   = 16,  // bands of 8: 0-7 = the effect's own, 8-15 = no phaser, 16-23 = sine, ...
    PhRate   = 17,  // 0 = the effect's own, 1..255 = override
    PhSpread = 18,
    PhWidth  = 19,
    Block    = 20,  // 0 = the effect's own, 1 = off, 2..255 = N
    Groups   = 21,
    Wings    = 22,
    PhAttack = 23,  // 0 = the effect's own, 1 = none, 2..255 = override
    PhDecay  = 24,
    Palette  = 25,  // bands of 4: 0-3 = the scene's own colours, 4-7 = palette 1, ...
    // Over the stage (Across), 0 = the part's own each.
    Across = 26,   // 1-31 along its fixtures, 32-63 sweep, 64-95 circles, 96-127 radar;
                   // 128-159, 160-191 and 192-255 the same, only the phaser crossing
    Turn    = 27,  // 1 = to the right, 65 down, 129 left, 193 up, and between
    CentreX = 28,  // 1 = the left edge, 128 the middle, 255 the right edge
    CentreY = 29,  // 1 = the top, 255 the bottom
    Trigger = 30,  // trigger `index`: pressed from 128 on
    Layer   = 31,  // the level of the slot's layer, 0..100 %
    Count,
};
constexpr uint8_t kCtlFlagFine  = 0x01;  // Master only: coarse + fine channel
constexpr uint8_t kCtlLayerBits = 0x30;  // the layer a look function, or Layer, acts on

// Lower-case ids (console, REST, backup) — indexed by CtlFn.
inline const char* ctl_fn_id(uint8_t fn) {
    static const char* const kIds[] = { "none",    "master",  "blackout", "strobe",    "scene",
                                        "speed",   "param",   "red",      "green",     "blue",
                                        "effect",  "fade",    "fseq",     "direction", "fixmode",
                                        "bank",    "ph_wave", "ph_rate",  "ph_spread", "ph_width",
                                        "block",   "groups",  "wings",    "ph_attack", "ph_decay",
                                        "palette", "across",  "turn",     "centre_x",  "centre_y",
                                        "trigger", "layer" };
    static_assert(sizeof(kIds) / sizeof(kIds[0]) == static_cast<size_t>(CtlFn::Count),
                  "one id per control function");
    return fn < static_cast<uint8_t>(CtlFn::Count) ? kIds[fn] : "none";
}
// -1 when unknown.
inline int ctl_fn_from_id(const char* s) {
    for (uint8_t i = 0; i < static_cast<uint8_t>(CtlFn::Count); ++i)
        if (std::strcmp(s, ctl_fn_id(i)) == 0) return i;
    return -1;
}

struct ControlSlot {
    uint8_t fn;     // CtlFn
    uint8_t row;    // kRowEverything or row_of_group; Fade, Fseq, Trigger and Layer have none
    uint8_t index;  // Red/Green/Blue: colour 0..kSceneColorsMax-1; Trigger: which one
    uint8_t flags;  // kCtlFlag*, the layer
};
inline uint8_t control_slot_layer(const ControlSlot& s) {
    return static_cast<uint8_t>((s.flags & kCtlLayerBits) >> 4);
}
// Whether the function acts at a place, and on a layer of it.
inline bool ctl_fn_placed(CtlFn fn) {
    return fn != CtlFn::None && fn != CtlFn::Fade && fn != CtlFn::Fseq && fn != CtlFn::Trigger &&
           fn != CtlFn::Layer;
}
inline bool ctl_fn_layered(CtlFn fn) {
    return fn == CtlFn::Layer ||
           (ctl_fn_placed(fn) && fn != CtlFn::Master && fn != CtlFn::Blackout &&
            fn != CtlFn::Strobe && fn != CtlFn::Scene);
}

struct ControlConfig {
    uint8_t enabled;
    uint8_t count;      // slots in use
    uint16_t universe;  // Art-Net port-address / sACN universe
    uint16_t address;   // first DMX channel, 1..512
    uint8_t reserved[2];
    ControlSlot slots[kMaxControlSlots];
};

constexpr uint16_t kDefaultControlUniverse = 100;

inline uint8_t control_slot_width(const ControlSlot& s) {
    return (s.fn == static_cast<uint8_t>(CtlFn::Master) && (s.flags & kCtlFlagFine)) ? 2 : 1;
}

// DMX channels the whole mode occupies.
inline size_t control_footprint(const ControlConfig& c) {
    size_t n = 0;
    for (size_t i = 0; i < c.count && i < kMaxControlSlots; ++i)
        n += control_slot_width(c.slots[i]);
    return n;
}

inline ControlSlot control_slot(CtlFn fn, uint8_t row = kRowEverything, uint8_t index = 0,
                                uint8_t flags = 0) {
    return ControlSlot{ static_cast<uint8_t>(fn), row, index, flags };
}

// Starting points for the editor. They replace the slot list only.
enum class ControlPreset : uint8_t { Simple, Full };
inline void control_apply_preset(ControlConfig& c, ControlPreset p) {
    std::memset(c.slots, 0, sizeof(c.slots));
    size_t n     = 0;
    c.slots[n++] = control_slot(CtlFn::Master, kRowEverything, 0, kCtlFlagFine);
    c.slots[n++] = control_slot(CtlFn::Blackout);
    c.slots[n++] = control_slot(CtlFn::Strobe);
    c.slots[n++] = control_slot(CtlFn::Scene);
    if (p == ControlPreset::Full) {
        c.slots[n++] = control_slot(CtlFn::Speed);
        c.slots[n++] = control_slot(CtlFn::Param);
        c.slots[n++] = control_slot(CtlFn::Effect);
        for (uint8_t k = 0; k < 2; ++k) {
            c.slots[n++] = control_slot(CtlFn::Red, kRowEverything, k);
            c.slots[n++] = control_slot(CtlFn::Green, kRowEverything, k);
            c.slots[n++] = control_slot(CtlFn::Blue, kRowEverything, k);
        }
    }
    c.slots[n++] = control_slot(CtlFn::Fade);
    if (p == ControlPreset::Full) c.slots[n++] = control_slot(CtlFn::Fseq);
    c.count = static_cast<uint8_t>(n);
}

inline ControlConfig default_control() {
    ControlConfig c{};
    c.enabled  = 0;
    c.universe = kDefaultControlUniverse;
    c.address  = 1;
    control_apply_preset(c, ControlPreset::Simple);
    return c;
}

// Keeps every field meaningful: unknown functions become spare channels, a
// fine flag only stays on Master, and the mode is trimmed so it ends inside
// the universe. Called on load and on every set.
inline void sanitize_control(ControlConfig& c) {
    c.enabled = c.enabled ? 1 : 0;
    if (c.universe > 0x7FFF) c.universe = kDefaultControlUniverse;
    if (c.address < 1 || c.address > 512) c.address = 1;
    if (c.count > kMaxControlSlots) c.count = kMaxControlSlots;
    for (size_t i = 0; i < kMaxControlSlots; ++i) {
        ControlSlot& s = c.slots[i];
        if (i >= c.count) {
            s = ControlSlot{};
            continue;
        }
        if (s.fn >= static_cast<uint8_t>(CtlFn::Count)) s.fn = static_cast<uint8_t>(CtlFn::None);
        const auto fn = static_cast<CtlFn>(s.fn);
        if (s.row >= kRows || !ctl_fn_placed(fn)) s.row = kRowEverything;
        const size_t indexes = fn == CtlFn::Trigger ? kMaxTriggers : kSceneColorsMax;
        if (s.index >= indexes) s.index = 0;
        uint8_t keep = fn == CtlFn::Master ? kCtlFlagFine : uint8_t{ 0 };
        if (ctl_fn_layered(fn)) keep |= kCtlLayerBits;
        s.flags &= keep;
    }
    size_t used = 0, keep = 0;
    for (; keep < c.count; ++keep) {
        const size_t w = control_slot_width(c.slots[keep]);
        if (c.address - 1u + used + w > 512) break;
        used += w;
    }
    for (size_t i = keep; i < c.count; ++i)
        c.slots[i] = ControlSlot{};
    c.count = static_cast<uint8_t>(keep);
}

const ControlConfig& get_control();
bool set_control(const ControlConfig& cfg);

// ── FSEQ playlist ───────────────────────────────────────────────────────────
// Files of the SD card played in order, each `repeat` times; `loop` starts
// over after the last one; `autostart` plays it as soon as the card mounts at
// boot. A file to loop at boot = a one-item looping playlist. Own NVS blob,
// absent on an upgrade (= empty, nothing autostarts).
constexpr size_t kPlaylistMax     = 16;
constexpr size_t kPlaylistNameLen = 64;  // = fseq::kMaxNameLen
struct PlaylistItem {
    char name[kPlaylistNameLen];  // file in the card root, NUL-terminated
    uint8_t repeat;               // plays in a row, 1..255
    uint8_t reserved[3];
};
struct FseqPlaylist {
    uint8_t count;  // items in use
    uint8_t loop;
    uint8_t autostart;
    uint8_t reserved;
    PlaylistItem items[kPlaylistMax];
};

// Booleans to 0/1, count capped, repeat at least 1, names terminated, empty
// names dropped (the rest close up), unused items zeroed.
inline void sanitize_playlist(FseqPlaylist& p) {
    p.loop      = p.loop ? 1 : 0;
    p.autostart = p.autostart ? 1 : 0;
    p.reserved  = 0;
    if (p.count > kPlaylistMax) p.count = kPlaylistMax;
    size_t keep = 0;
    for (size_t i = 0; i < p.count; ++i) {
        PlaylistItem it               = p.items[i];
        it.name[kPlaylistNameLen - 1] = '\0';
        if (!it.name[0]) continue;
        if (it.repeat == 0) it.repeat = 1;
        std::memset(it.reserved, 0, sizeof(it.reserved));
        p.items[keep++] = it;
    }
    for (size_t i = keep; i < kPlaylistMax; ++i)
        p.items[i] = PlaylistItem{};
    p.count = static_cast<uint8_t>(keep);
}

const FseqPlaylist& get_playlist();
bool set_playlist(const FseqPlaylist& p);

// ── Fixture DMX profiles ────────────────────────────────────────────────────
// A fixture driven like a conventional luminaire.
// A profile is the ordered list of DMX channels a fixture answers to. Each
// fixture references one (Fixture::profile), up to kMaxProfiles are kept.

// Channel functions. Persisted: append only, never renumber.
enum class FixFn : uint8_t {
    None    = 0,  // spare channel
    Dimmer  = 1,  // intensity (16-bit with kProfileArgFine); full when the profile has none
    Red     = 2,  // colour `arg & 3` of the effect; all three at 0 = the effect's own
    Green   = 3,
    Blue    = 4,
    White   = 5,   // the white LED of an RGBW strip, when no effect plays
    Shutter = 6,   // pro: 0-31 closed, 32-63 open, 64-95 strobe, 96-127 open, 128-159 pulse,
                   // 160-191 open, 192-223 random strobe, 224-255 open (see dmx_logic)
    Bank     = 7,  // bands of 8: 0-7 = no effect (plain colour 1), 8-15 = effect 1 of the bank, ...
    Speed    = 8,  // 0 = the effect's own, 1..255 = override
    Param    = 9,
    PhWave   = 10,  // bands of 8: 0-7 = the effect's own, 8-15 = no phaser, 16-23 = sine, ...
    PhRate   = 11,  // 0 = the effect's own, 1..255 = override
    PhSpread = 12,
    PhWidth  = 13,
    Block    = 14,  // 0 = the effect's own, 1 = off, 2..255 = N
    Groups   = 15,
    Wings    = 16,
    PhAttack = 17,  // 0 = the effect's own, 1 = none, 2..255 = override
    PhDecay  = 18,
    FxFade   = 19,  // effect transition: 0 = cut, 1..255 = crossfade 0.1..25.5 s
    Strobe   = 20,  // manual: 0-9 none, 10-255 strobe 1..25 Hz (what Shutter was before v1)
    Count,
};
constexpr uint8_t kProfileArgColor = 0x03;  // Red/Green/Blue: colour 0..kSceneColorsMax-1
constexpr uint8_t kProfileArgFine  = 0x80;  // Dimmer: coarse + fine channel

// The manual strobe's dead band (CtlFn::Strobe, FixFn::Strobe): 0..9 = none.
constexpr uint8_t kStrobeDeadBand = 10;

// Lower-case ids (console, REST, backup) — indexed by FixFn.
inline const char* fix_fn_id(uint8_t fn) {
    static const char* const kIds[] = { "none",    "dimmer",  "red",       "green",    "blue",
                                        "white",   "shutter", "bank",      "speed",    "param",
                                        "ph_wave", "ph_rate", "ph_spread", "ph_width", "block",
                                        "groups",  "wings",   "ph_attack", "ph_decay", "fx_fade",
                                        "strobe" };
    static_assert(sizeof(kIds) / sizeof(kIds[0]) == static_cast<size_t>(FixFn::Count),
                  "one id per profile function");
    return fn < static_cast<uint8_t>(FixFn::Count) ? kIds[fn] : "none";
}
// -1 when unknown.
inline int fix_fn_from_id(const char* s) {
    for (uint8_t i = 0; i < static_cast<uint8_t>(FixFn::Count); ++i)
        if (std::strcmp(s, fix_fn_id(i)) == 0) return i;
    return -1;
}

constexpr size_t kMaxProfileSlots = 24;
constexpr size_t kProfileNameMax  = 16;

struct ProfileSlot {
    uint8_t fn;   // FixFn
    uint8_t arg;  // kProfileArg*
};
struct Profile {
    char name[kProfileNameMax];  // NUL-terminated
    uint8_t count;               // slots in use
    uint8_t reserved[3];
    ProfileSlot slots[kMaxProfileSlots];
};
// ProfileBank::format: 0 = written before the Shutter was split in two (its
// slots then meant the manual strobe, now FixFn::Strobe); 1 = today.
constexpr uint8_t kProfileFormat = 1;
struct ProfileBank {
    uint8_t count;   // profiles in use, 1..kMaxProfiles
    uint8_t format;  // kProfileFormat (was reserved: 0 in an older record)
    uint8_t reserved[2];
    Profile profiles[kMaxProfiles];
};
static_assert(sizeof(Profile) == 68, "Profile is an NVS record: bytes only, no padding");
static_assert(sizeof(ProfileBank) == 4 + kMaxProfiles * sizeof(Profile), "ProfileBank is packed");

inline ProfileSlot profile_slot(FixFn fn, uint8_t arg = 0) {
    return ProfileSlot{ static_cast<uint8_t>(fn), arg };
}
// DMX channels a slot takes: 2 for a 16-bit dimmer, else 1.
inline size_t profile_slot_width(const ProfileSlot& s) {
    return s.fn == static_cast<uint8_t>(FixFn::Dimmer) && (s.arg & kProfileArgFine) ? 2 : 1;
}
// The profile's footprint in DMX channels.
inline size_t profile_footprint(const Profile& p) {
    size_t n = 0;
    for (size_t i = 0; i < p.count && i < kMaxProfileSlots; ++i)
        n += profile_slot_width(p.slots[i]);
    return n;
}

// Starting points for the editor. They replace the name and the slot list.
enum class ProfilePreset : uint8_t { Rgb, DimRgb, RgbFx, Full, Count };
inline const char* profile_preset_id(ProfilePreset p) {
    static const char* const kIds[] = { "rgb", "dim_rgb", "rgb_fx", "full" };
    return kIds[static_cast<size_t>(p) < 4 ? static_cast<size_t>(p) : 0];
}
inline void profile_apply_preset(Profile& pr, ProfilePreset p) {
    static const char* const kNames[] = { "RGB", "Dim RGB", "RGB FX", "Full" };
    pr                                = Profile{};
    std::strncpy(pr.name, kNames[static_cast<size_t>(p) < 4 ? static_cast<size_t>(p) : 0],
                 kProfileNameMax - 1);
    size_t n = 0;
    auto add = [&](FixFn fn, uint8_t arg = 0) { pr.slots[n++] = profile_slot(fn, arg); };
    auto rgb = [&](uint8_t colour) {
        add(FixFn::Red, colour);
        add(FixFn::Green, colour);
        add(FixFn::Blue, colour);
    };
    switch (p) {
    case ProfilePreset::DimRgb:
        add(FixFn::Dimmer);
        rgb(0);
        break;
    case ProfilePreset::RgbFx:  // R, G, B, effect bank, effect speed, strobe
        rgb(0);
        add(FixFn::Bank);
        add(FixFn::Speed);
        add(FixFn::Strobe);
        break;
    case ProfilePreset::Full:  // 16 channels
        add(FixFn::Dimmer, kProfileArgFine);
        add(FixFn::Shutter);
        rgb(0);
        rgb(1);
        add(FixFn::Bank);
        add(FixFn::Speed);
        add(FixFn::Param);
        add(FixFn::PhWave);
        add(FixFn::PhRate);
        add(FixFn::PhSpread);
        add(FixFn::PhWidth);
        break;
    default: rgb(0); break;
    }
    pr.count = static_cast<uint8_t>(n);
}

// A bank written before the split: its Shutter slots were the manual strobe.
inline void migrate_profiles_format(ProfileBank& b) {
    if (b.format >= kProfileFormat) return;
    for (auto& p : b.profiles)
        for (auto& s : p.slots)
            if (s.fn == static_cast<uint8_t>(FixFn::Shutter))
                s.fn = static_cast<uint8_t>(FixFn::Strobe);
    b.format = kProfileFormat;
}

inline ProfileBank default_profiles() {
    ProfileBank b{};
    b.format = kProfileFormat;
    b.count  = static_cast<uint8_t>(ProfilePreset::Count);
    for (uint8_t i = 0; i < b.count; ++i)
        profile_apply_preset(b.profiles[i], static_cast<ProfilePreset>(i));
    return b;
}

// Keeps every field meaningful: the bank is never empty (a fixture's profile
// index must land somewhere), unknown functions become spare channels, flags
// stay on the functions they belong to, an empty profile becomes plain RGB,
// and the slots past the counts are cleared. Called on load and on every set.
inline void sanitize_profiles(ProfileBank& b) {
    if (b.count == 0 || b.count > kMaxProfiles) {
        if (b.count == 0) b = default_profiles();
        if (b.count > kMaxProfiles) b.count = static_cast<uint8_t>(kMaxProfiles);
    }
    b.format = kProfileFormat;  // a bank in hand is in today's format (loads migrate first)
    std::memset(b.reserved, 0, sizeof(b.reserved));
    for (size_t i = 0; i < kMaxProfiles; ++i) {
        Profile& p = b.profiles[i];
        if (i >= b.count) {
            p = Profile{};
            continue;
        }
        close_name(p.name);
        std::memset(p.reserved, 0, sizeof(p.reserved));
        if (p.count > kMaxProfileSlots) p.count = static_cast<uint8_t>(kMaxProfileSlots);
        if (p.count == 0) {
            char name[kProfileNameMax];
            std::memcpy(name, p.name, sizeof(name));
            profile_apply_preset(p, ProfilePreset::Rgb);
            if (name[0]) std::memcpy(p.name, name, sizeof(name));
        }
        for (size_t k = 0; k < kMaxProfileSlots; ++k) {
            ProfileSlot& s = p.slots[k];
            if (k >= p.count) {
                s = ProfileSlot{};
                continue;
            }
            if (s.fn >= static_cast<uint8_t>(FixFn::Count)) s.fn = 0;
            const auto fn       = static_cast<FixFn>(s.fn);
            const bool colour   = fn == FixFn::Red || fn == FixFn::Green || fn == FixFn::Blue;
            const uint8_t allow = colour              ? kProfileArgColor
                                : fn == FixFn::Dimmer ? kProfileArgFine
                                                      : uint8_t{ 0 };
            s.arg               = static_cast<uint8_t>(s.arg & allow);
        }
    }
}

const ProfileBank& get_profiles();
bool set_profiles(const ProfileBank& b);

// ── Fixture groups ──────────────────────────────────────────────────────────
// Named, ordered sets of fixtures taken on any outputs ("Top", "Bottom",
// "Centre", one bar…): where a scene plays. The order is the virtual strip a
// scene runs along (chain / mirror), whatever the wiring. A member is a
// fixture by output and index in that output's strip order — editing an
// output's fixture list can shift what a group points at.
constexpr size_t kMaxGroupMembers = 64;
constexpr size_t kGroupNameMax    = 16;
struct FixtureRef {
    uint8_t output;   // 0..kNumChannels-1
    uint8_t fixture;  // 0..kMaxFixtures-1, in the output's strip order
};
struct FixtureGroup {
    char name[kGroupNameMax];  // NUL-terminated
    uint8_t count;             // members in use
    uint8_t reserved[3];
    FixtureRef members[kMaxGroupMembers];
};
struct GroupsConfig {
    uint8_t count;  // groups in use
    uint8_t reserved[3];
    FixtureGroup groups[kMaxGroups];
};

// Counts capped, names terminated, members out of range or repeated dropped
// (the rest close up), unused slots zeroed. A group keeps its place even
// when empty (scenes and the desk refer to groups by index).
inline void sanitize_groups(GroupsConfig& g) {
    if (g.count > kMaxGroups) g.count = kMaxGroups;
    std::memset(g.reserved, 0, sizeof(g.reserved));
    for (size_t i = 0; i < kMaxGroups; ++i) {
        FixtureGroup& fg = g.groups[i];
        if (i >= g.count) {
            fg = FixtureGroup{};
            continue;
        }
        close_name(fg.name);
        std::memset(fg.reserved, 0, sizeof(fg.reserved));
        if (fg.count > kMaxGroupMembers) fg.count = kMaxGroupMembers;
        size_t keep = 0;
        for (size_t m = 0; m < fg.count; ++m) {
            const FixtureRef r = fg.members[m];
            bool dup           = r.output >= kNumChannels || r.fixture >= kMaxFixtures;
            for (size_t k = 0; k < keep && !dup; ++k)
                dup = fg.members[k].output == r.output && fg.members[k].fixture == r.fixture;
            if (!dup) fg.members[keep++] = r;
        }
        for (size_t m = keep; m < kMaxGroupMembers; ++m)
            fg.members[m] = FixtureRef{};
        fg.count = static_cast<uint8_t>(keep);
    }
}

const GroupsConfig& get_groups();
bool set_groups(const GroupsConfig& g);

// ── Stage plan ──────────────────────────────────────────────────────────────
// Where the strips and the fixtures hang, seen from the front of the stage:
// what the web UI draws the rig on, and what an effect that crosses the stage
// crosses (Across; everything else plays the same with or without it). An item
// puts one fixture, or the LEDs an output has outside its fixtures (all of them
// when it has none), on a shape:
//   Path  2..8 points, the LEDs evenly along the line through them.
//         arg 1 = closed, back to the first point
//   Ring  the centre, then the first LED. arg 1 = counter-clockwise
//   Grid  the first LED's corner, the end of the first row, the start of the
//         last one. arg = rows, plus kStageSameWay when they all run the same
//         way (default: back and forth)
// Points are in quarters of an LED pitch, x to the right and y down. What has
// no item is laid out in rows (stage::lay_out). Packed, so a plan of bars costs 13 bytes a
// bar; own NVS blob, absent on an upgrade (= nothing placed).
enum StageShape : uint8_t { kStagePath = 0, kStageRing = 1, kStageGrid = 2 };
constexpr uint8_t kStageShapeCount = 3;
constexpr uint8_t kStageSameWay    = 0x80;
constexpr size_t kStagePointsMax   = 8;
constexpr size_t kStageBytesMax    = 2044;
struct StageItem {
    uint8_t output;   // 0..kNumChannels-1
    uint8_t fixture;  // 0..kMaxFixtures-1 in the order of the wire
    uint8_t shape;    // kStage*
    uint8_t arg;
    uint8_t count;  // points in use
    int16_t points[kStagePointsMax][2];
};
struct StageConfig {
    uint16_t bytes;  // of data in use
    uint8_t reserved[2];
    uint8_t data[kStageBytesMax];
};

inline const char* stage_shape_id(uint8_t shape) {
    static const char* const kIds[kStageShapeCount] = { "path", "ring", "grid" };
    return shape < kStageShapeCount ? kIds[shape] : "?";
}
constexpr size_t kStageItemHead = 5;
inline size_t stage_item_bytes(uint8_t count) {
    return kStageItemHead + count * 2 * sizeof(int16_t);
}

inline bool stage_item_valid(const StageItem& it) {
    if (it.output >= kNumChannels || it.shape >= kStageShapeCount) return false;
    if (it.fixture >= kMaxFixtures) return false;
    if (it.shape == kStageRing) return it.count == 2;
    if (it.shape == kStageGrid) return it.count == 3 && (it.arg & ~kStageSameWay) != 0;
    return it.count >= 2 && it.count <= kStagePointsMax;
}

// The item at `at` in the packed plan; returns where the next one starts, 0
// past the last one or on anything that is not an item.
inline size_t stage_read(const StageConfig& s, size_t at, StageItem& out) {
    const size_t end = s.bytes < kStageBytesMax ? s.bytes : kStageBytesMax;
    if (at + kStageItemHead > end) return 0;
    const uint8_t* p = s.data + at;
    out              = StageItem{ p[0], p[1], p[2], p[3], p[4], {} };
    if (!stage_item_valid(out)) return 0;
    const size_t next = at + stage_item_bytes(out.count);
    if (next > end) return 0;
    std::memcpy(out.points, p + kStageItemHead, next - at - kStageItemHead);
    return next;
}

// Adds an item. False, the plan unchanged, when it is not valid, does not fit
// or places something the plan has already.
inline bool stage_add(StageConfig& s, const StageItem& it) {
    if (!stage_item_valid(it) || s.bytes + stage_item_bytes(it.count) > kStageBytesMax)
        return false;
    StageItem other;
    for (size_t at = 0; (at = stage_read(s, at, other)) != 0;)
        if (other.output == it.output && other.fixture == it.fixture) return false;
    uint8_t* p = s.data + s.bytes;
    p[0]       = it.output;
    p[1]       = it.fixture;
    p[2]       = it.shape;
    p[3]       = it.arg;
    p[4]       = it.count;
    std::memcpy(p + kStageItemHead, it.points, it.count * 2 * sizeof(int16_t));
    s.bytes = static_cast<uint16_t>(s.bytes + stage_item_bytes(it.count));
    return true;
}

// Keeps the items up to the first that is not one, zeroes the rest.
inline void sanitize_stage(StageConfig& s) {
    StageItem it;
    size_t end = 0;
    for (size_t at = 0; (at = stage_read(s, at, it)) != 0;)
        end = at;
    s.bytes = static_cast<uint16_t>(end);
    std::memset(s.reserved, 0, sizeof(s.reserved));
    std::memset(s.data + end, 0, kStageBytesMax - end);
}

// The plan (empty until set). A reader holds the config lock: a set replaces
// it in place.
const StageConfig& get_stage();
bool set_stage(const StageConfig& s);

// ── MIDI map ────────────────────────────────────────────────────────────────
// What a pad, a button or a fader of a MIDI controller — or a key of the
// computer — does on the web UI's Live screen, where it is not what that
// screen gives it by itself. The browser has the controller; the box keeps the
// map, so that any computer finds it, the backup carries it, and a pad stays
// on its scene when the list is reordered. Both enums are persisted: append only.
enum class MidiFrom : uint8_t {
    Note,     // the MIDI messages, on a channel
    Control,  // a control change
    Bend,     // the pitch bend: the faders of some desks
    Apc,      // an APC mini's own numbers, the same for both models
    Key,      // the key's USB HID usage
    Count
};
enum class MidiDo : uint8_t {
    None,  // nothing: takes away what the screen would give it
    // On an item of a list; for a palette and an effect, kMidiOwn too: the scene's own again
    Scene,
    Palette,
    Effect,
    Trigger,
    // At a place, which the link names
    Level,
    Pick,
    Dark,
    // One of a few
    Wave,
    Mode,
    Across,
    Layer,       // the one the screen acts on
    LayerLevel,  // a slider
    // The sliders
    Speed,
    Param,
    Rate,
    Spread,
    Width,
    Attack,
    Decay,
    Block,
    Groups,
    Wings,
    Turn,
    CentreX,
    CentreY,
    Bpm,
    Strobe,
    Fade,
    // The buttons
    Reverse,
    PhaserOnly,
    Beat,
    Half,
    Double,
    Freeze,
    Clear,
    Stop,
    Count
};
constexpr uint8_t kMidiOwn     = 0xFF;  // MidiLink::arg
constexpr uint8_t kMidiHere    = 0;     // MidiLink::at: where the screen points; else a row + 1
constexpr size_t kMaxMidiLinks = 128;
struct MidiLink {
    uint8_t from;    // MidiFrom << 4 | the MIDI channel, 0 where there is none
    uint8_t number;  // 0..127, 0 for a bend
    uint8_t does;    // MidiDo
    uint8_t arg;     // 0 for an action that takes none
    uint8_t at;      // kMidiHere, or the row it acts on + 1
};
struct MidiMap {
    uint8_t count;
    uint8_t reserved[3];
    MidiLink links[kMaxMidiLinks];
};
static_assert(sizeof(MidiMap) == 4 + kMaxMidiLinks * 5, "MidiMap is packed");

// How many arguments an action takes besides kMidiOwn, 0 = none at all.
inline uint8_t midi_args(MidiDo d) {
    switch (d) {
    case MidiDo::Scene: return kMaxScenes;
    case MidiDo::Palette: return kMaxPalettes;
    case MidiDo::Effect: return kMaxEffects;
    case MidiDo::Trigger: return kMaxTriggers;
    case MidiDo::Wave: return kPhaserWaveCount;
    case MidiDo::Mode: return kFixtureModeCount;
    case MidiDo::Across: return kAcrossCount;
    case MidiDo::Layer:
    case MidiDo::LayerLevel: return kLayers;
    default: return 0;
    }
}
// Whether it takes a place, and whether it must.
inline bool midi_needs_place(MidiDo d) {
    return d == MidiDo::Level || d == MidiDo::Pick || d == MidiDo::Dark;
}
inline bool midi_takes_place(MidiDo d) {
    switch (d) {
    case MidiDo::None:
    case MidiDo::Trigger:
    case MidiDo::Layer:
    case MidiDo::LayerLevel:
    case MidiDo::Bpm:
    case MidiDo::Fade:
    case MidiDo::Beat:
    case MidiDo::Half:
    case MidiDo::Double:
    case MidiDo::Freeze: return false;
    default: return d < MidiDo::Count;
    }
}
inline bool midi_link_valid(const MidiLink& l) {
    const uint8_t from = l.from >> 4, channel = l.from & 0x0F;
    if (from >= static_cast<uint8_t>(MidiFrom::Count) ||
        l.does >= static_cast<uint8_t>(MidiDo::Count))
        return false;
    if (l.number > 127 || (channel && from > static_cast<uint8_t>(MidiFrom::Bend))) return false;
    if (l.number && from == static_cast<uint8_t>(MidiFrom::Bend)) return false;
    const auto d = static_cast<MidiDo>(l.does);
    if (l.at > kRows || (l.at && !midi_takes_place(d))) return false;
    if (!l.at && midi_needs_place(d)) return false;
    const uint8_t args = midi_args(d);
    if (l.arg < args || (args == 0 && l.arg == 0)) return true;
    if (d == MidiDo::Effect && (l.arg == kSteadyEffect || l.arg == kBlackEffect)) return true;
    return l.arg == kMidiOwn && (d == MidiDo::Palette || d == MidiDo::Effect);
}

// Adds a link. False, the map unchanged, when it is not one, does not fit or
// is about a control the map has already.
inline bool midi_add(MidiMap& m, const MidiLink& l) {
    if (!midi_link_valid(l) || m.count >= kMaxMidiLinks) return false;
    for (size_t i = 0; i < m.count; ++i)
        if (m.links[i].from == l.from && m.links[i].number == l.number) return false;
    m.links[m.count++] = l;
    return true;
}

// Drops what is not a link, or repeats one; zeroes the rest.
inline void sanitize_midi(MidiMap& m) {
    MidiMap kept{};
    for (size_t i = 0; i < m.count && i < kMaxMidiLinks; ++i)
        midi_add(kept, m.links[i]);
    m = kept;
}

// Follows the links to an item of a list through an edit of it; the links to a
// deleted one go with it. True when the map changed.
inline bool remap_midi(MidiMap& m, MidiDo list, SceneEdit op, size_t a, size_t b) {
    bool changed = false;
    size_t keep  = 0;
    for (size_t i = 0; i < m.count; ++i) {
        MidiLink l = m.links[i];
        if (static_cast<MidiDo>(l.does) == list && l.arg < midi_args(list)) {
            const int to  = remap_scene_index(l.arg, op, a, b);
            changed      |= to != l.arg;
            if (to < 0) continue;
            l.arg = static_cast<uint8_t>(to);
        }
        m.links[keep++] = l;
    }
    for (size_t i = keep; i < m.count; ++i)
        m.links[i] = MidiLink{};
    m.count = static_cast<uint8_t>(keep);
    return changed;
}

// The map (empty until set). A reader holds the config lock: a set, or an edit
// of the scenes, effects and palettes, changes it in place.
const MidiMap& get_midi();
bool set_midi(const MidiMap& m);

// ── Live layout ─────────────────────────────────────────────────────────────
// Which blocks the Live screen shows, in which order and how wide, as the page
// writes it: JSON the box keeps without reading it, so that every screen opens
// on the same one. Empty = the page's own.
constexpr size_t kLiveLayoutMax = 2000;
struct LiveLayout {
    uint16_t bytes;
    char text[kLiveLayoutMax + 1];  // NUL-terminated
};
const LiveLayout& get_live_layout();
bool set_live_layout(const char* text, size_t bytes);  // false = too long

// Restore defaults (factory reset). Does NOT reboot.
void reset_to_defaults();

// True if config_store successfully opened the NVS namespace at boot and
// is able to persist subsequent set_global/set_channel writes. False if
// NVS was corrupt beyond recovery and we're running on hard-coded RAM
// defaults — in that mode all setters update the cache but return false
// because nothing is written to flash.
bool is_persistence_ok();

// ── OTA rollback record ─────────────────────────────────────────────────────
// The last firmware image the bootloader rejected (a new OTA image that reset
// before confirming itself). Kept in NVS so it outlives the boot that noticed
// it — and a factory reset: it is diagnostics, not configuration — until the
// user acknowledges it.
struct RollbackRecord {
    char rejected_version[32];  // esp_app_desc_t::version of the rejected image
    char rejected_slot[16];     // its OTA partition label
    char running_version[32];   // what booted instead
    uint8_t rejected_sha[8];    // elf SHA-256 prefix: identifies the image
    uint8_t reset_reason;       // esp_reset_reason_t of the boot that rolled back
    uint8_t acknowledged;       // 1 once seen by the user (web / console)
};

// False when no rollback was ever recorded.
bool get_rollback(RollbackRecord& out);
bool set_rollback(const RollbackRecord& rec);

}  // namespace pixfrog::config
