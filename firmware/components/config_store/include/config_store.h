// config_store — persistent configuration for pixfrog.
//
// Blobs, each its own NVS key (a grown struct loads zero-filled):
//   GlobalConfig   : network, Art-Net identity, refresh, services, display…
//   ChannelConfig  : per-LED-channel settings (×8)
//   EffectBank     : the looks (generator, palette, phaser, MAtricks)
//   PaletteBank    : the colours the scenes and the desk play them in
//   SceneBank      : the standalone scenes — which effect plays where
//   ControlConfig  : the DMX control universe
//   FseqPlaylist   : the FSEQ playlist
//   GroupsConfig   : ordered sets of fixtures, on any outputs
//   ProfileBank    : the DMX channels a fixture answers to
//   StageConfig    : where the strips and the fixtures hang
//   MidiMap        : what a MIDI controller's pads and faders do on the web UI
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
// Fixed slot count of the v1/v2 layouts, kept for their migration.
constexpr size_t kLegacyNumScenes = 8;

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

constexpr size_t kSceneColorsMax = 4;

// How a scene's effect spreads over a channel's fixtures (Scene::fixture_mode).
// Per fixture is the default (zero): on an output of one fixture, every mode is
// the whole strip.
constexpr uint8_t kFixtureModeEach   = 0;  // each fixture plays the effect on its own
constexpr uint8_t kFixtureModeStrip  = 1;  // over the whole strip, fixtures ignored
constexpr uint8_t kFixtureModeChain  = 2;  // fixtures chained into one strip, end to end
constexpr uint8_t kFixtureModeMirror = 3;  // chained over the first half, mirrored on the rest
constexpr uint8_t kFixtureModeCount  = 4;
inline const char* fixture_mode_id(uint8_t m) {
    static const char* const kIds[] = { "each", "strip", "chain", "mirror" };
    return m < kFixtureModeCount ? kIds[m] : "each";
}

// A fixture-mode byte packs three settings:
//   bits 0-1  the mode above
//   bit  2    reverse: the effect runs from the far end (edges → centre)
//   bits 3-7  the fixture group + 1 it plays on (0 = none: on its outputs)
// In a scene part (ScenePart::fixture_mode) as in a v3 scene, whose layout is
// frozen (SceneV3::fixture_mode).
constexpr uint8_t kSceneReverseBit = 0x04;
inline uint8_t scene_mode_of(uint8_t packed) {
    return packed & 0x03;
}
inline bool scene_reverse_of(uint8_t packed) {
    return (packed & kSceneReverseBit) != 0;
}
inline int scene_group_of(uint8_t packed) {
    return static_cast<int>(packed >> 3) - 1;
}
inline uint8_t pack_scene_mode(uint8_t mode, bool reverse, int group) {
    const int g = group < 0 || group > 30 ? 0 : group + 1;
    return static_cast<uint8_t>((mode & 0x03) | (reverse ? kSceneReverseBit : 0) | (g << 3));
}

// Display names, indexed by effect id (fixture profiles, TFT).
inline const char* scene_fx_label(uint8_t fx) {
    static const char* const kLabels[] = { "Solid",    "Chase", "Rainbow", "Blobs",
                                           "Gradient", "Fade",  "Twinkle", "Fire",
                                           "Scanner",  "Wave",  "Stripes" };
    static_assert(sizeof(kLabels) / sizeof(kLabels[0]) == kSceneFxCount, "one label per effect");
    return fx < kSceneFxCount ? kLabels[fx] : "Solid";
}

// ── Layouts v1..v3 (legacy) ─────────────────────────────────────────────────
// Up to v3 a scene was a look and its target outputs in one record. Kept to
// read the NVS blob and the backups of those firmwares (migrate_scenes_v3).
// The first 25 bytes are the pre-palette layout, unchanged (see
// migrate_scenes_v1): colour 1 stays in r/g/b, colours 2.. are appended.
struct SceneV3 {
    char name[kSceneNameMax];               // null-padded
    uint8_t channel_mask;                   // bit n = channel n participates
    uint8_t effect;                         // kSceneFx*
    uint8_t r, g, b;                        // colour 1
    uint8_t speed;                          // per effect, in the generator's own units
    uint8_t param;                          // per effect; 0 = the effect's default
    uint8_t num_colors;                     // 1..kSceneColorsMax; 0 (pre-palette blob) reads as 1
    uint8_t fixture_mode;                   // kFixtureMode*: how the effect spreads over fixtures
    uint8_t extra[kSceneColorsMax - 1][3];  // colours 2..kSceneColorsMax, RGB
};

constexpr size_t kSceneV1Size = 25;
static_assert(offsetof(SceneV3, num_colors) == 23, "pre-palette SceneV3 layout moved");
static_assert(sizeof(SceneV3) == kSceneV1Size + 9, "SceneV3 layout changed");

inline uint8_t scene_num_colors(const SceneV3& s) {
    if (s.num_colors == 0) return 1;
    return s.num_colors > kSceneColorsMax ? static_cast<uint8_t>(kSceneColorsMax) : s.num_colors;
}

// Colour k (0-based) as RGB; k past the configured count reads as black.
inline void scene_color(const SceneV3& s, size_t k, uint8_t rgb[3]) {
    if (k == 0) {
        rgb[0] = s.r;
        rgb[1] = s.g;
        rgb[2] = s.b;
    } else if (k < scene_num_colors(s)) {
        rgb[0] = s.extra[k - 1][0];
        rgb[1] = s.extra[k - 1][1];
        rgb[2] = s.extra[k - 1][2];
    } else {
        rgb[0] = rgb[1] = rgb[2] = 0;
    }
}

inline void set_scene_color(SceneV3& s, size_t k, uint8_t r, uint8_t g, uint8_t b) {
    if (k == 0) {
        s.r = r;
        s.g = g;
        s.b = b;
    } else if (k < kSceneColorsMax) {
        s.extra[k - 1][0] = r;
        s.extra[k - 1][1] = g;
        s.extra[k - 1][2] = b;
    }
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

// One unit of Effect::speed is worth two of the v3 scale: twice the top speed,
// half the resolution. Solid is the exception — its speed is a strobe
// frequency whose top value means "steady colour 2".
inline uint8_t effect_speed_from_v3(uint8_t generator, uint8_t speed) {
    return generator == kSceneFxSolid ? speed : static_cast<uint8_t>((speed + 1) / 2);
}

// The look of a v3 scene, without its target, at the same apparent speed.
inline Effect effect_from_scene_v3(const SceneV3& s) {
    Effect e{};
    std::memcpy(e.name, s.name, kEffectNameMax);
    e.name[kEffectNameMax - 1] = '\0';
    e.generator                = s.effect < kSceneFxCount ? s.effect : kSceneFxSolid;
    e.speed                    = effect_speed_from_v3(e.generator, s.speed);
    e.param                    = s.param;
    e.num_colors               = scene_num_colors(s);
    for (size_t k = 0; k < kSceneColorsMax; ++k)
        scene_color(s, k, e.colors[k]);
    return e;
}

// v1 stored exactly kLegacyNumScenes × 25-byte records in one blob; the grown
// record no longer lines up with it, so it is re-packed record by record.
// Solid used to ignore speed, which now drives its strobe: an upgraded solid
// scene must stay static. Returns false unless old_size is that exact layout.
inline bool migrate_scenes_v1(const uint8_t* old_data, size_t old_size, SceneV3* dst) {
    if (old_size != kLegacyNumScenes * kSceneV1Size) return false;
    for (size_t i = 0; i < kLegacyNumScenes; ++i) {
        std::memset(&dst[i], 0, sizeof(SceneV3));
        std::memcpy(&dst[i], old_data + i * kSceneV1Size, kSceneV1Size);
        dst[i].name[kSceneNameMax - 1] = '\0';
        dst[i].num_colors              = 1;
        dst[i].fixture_mode            = kFixtureModeEach;
        if (dst[i].effect >= kSceneFxCount) dst[i].effect = kSceneFxSolid;
        if (dst[i].effect == kSceneFxSolid) dst[i].speed = 0;
    }
    return true;
}

// NVS image of the v3 scene list: a count byte, then that many records.
// SceneV3 is byte-aligned, so the struct has no padding and the blob is the
// first 1 + count × sizeof(SceneV3) bytes of it. v1 (200 B) and v2 (8 fixed
// records, 272 B) sizes can never be 1 + k × 34, so the three never collide.
struct SceneBankV3 {
    uint8_t count;
    SceneV3 scenes[kMaxScenes];
};
static_assert(sizeof(SceneBankV3) == 1 + kMaxScenes * sizeof(SceneV3), "SceneBankV3 is packed");

inline size_t scene_bank_v3_bytes(size_t count) {
    return 1 + count * sizeof(SceneV3);
}

// Parses a stored scene blob of any known layout into `bank`. Returns false
// for an unknown size or an inconsistent count (caller falls back to defaults).
inline bool load_scene_bank_v3(const uint8_t* blob, size_t size, SceneBankV3& bank) {
    std::memset(&bank, 0, sizeof(bank));
    if (migrate_scenes_v1(blob, size, bank.scenes)) {
        bank.count = kLegacyNumScenes;
    } else if (size == kLegacyNumScenes * sizeof(SceneV3)) {
        std::memcpy(bank.scenes, blob, size);
        bank.count = kLegacyNumScenes;
    } else if (size >= 1 && blob[0] <= kMaxScenes && size == scene_bank_v3_bytes(blob[0])) {
        std::memcpy(&bank, blob, size);
    } else {
        return false;
    }
    for (size_t i = 0; i < bank.count; ++i) {
        SceneV3& sc                = bank.scenes[i];
        sc.name[kSceneNameMax - 1] = '\0';
        sc.num_colors              = scene_num_colors(sc);
        if (sc.effect >= kSceneFxCount) sc.effect = kSceneFxSolid;
    }
    return true;
}

// ── Effect bank and scenes (v4) ─────────────────────────────────────────────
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
// 31 for the same reason as the effects. NVS image: the header then `count`
// records.
constexpr size_t kMaxPalettes = 31;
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
// sends one effect of the bank to a set of outputs, or along a fixture group;
// an output or a group belongs to one part at most.
constexpr size_t kMaxSceneParts = 8;
// In place of an effect of the bank: the colours alone, still — one over the
// whole run, or several blended along it. White without a palette.
constexpr uint8_t kSteadyEffect = 0xFE;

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
    uint8_t mask;          // bit n = output n; 0 for a part on a group
    uint8_t effect;        // index in the effect bank, or kSteadyEffect; a missing one is black
    uint8_t fixture_mode;  // pack_scene_mode: kFixtureMode*, the direction, the group
    uint8_t palette;       // index in the palette bank + 1; 0 (or missing) = the effect's colours
    Across across;         // over the stage; the mode then holds for what does not cross it
};
static_assert(sizeof(ScenePart) == 8, "bytes only: parts are compared and packed as they are");
struct Scene {
    char name[kSceneNameMax];  // NUL-terminated
    uint8_t num_parts;
    // The group (+ 1) an older record or client gave the whole scene, which
    // played its first part there and nothing else. sanitize_scene turns it
    // into that part's group: always 0 in the bank.
    uint8_t legacy_group;
    uint8_t reserved[2];
    ScenePart parts[kMaxSceneParts];
};

struct SceneBank {
    uint8_t count;
    uint8_t reserved[3];
    Scene scenes[kMaxScenes];
};

// What NVS keeps of a scene. Its size is frozen: a rolled-back firmware that
// does not read its list writes the factory scenes and effects over the user's.
// How the parts cross the stage is therefore a record of its own, below.
struct SceneRecord {
    char name[kSceneNameMax];
    uint8_t num_parts, legacy_group, reserved[2];
    uint8_t parts[kMaxSceneParts][4];  // the first four bytes of a ScenePart
};
static_assert(sizeof(SceneRecord) == 52 && offsetof(ScenePart, across) == 4,
              "SceneRecord is an NVS record");
struct SceneBankRecord {
    uint8_t count;
    uint8_t reserved[3];
    SceneRecord scenes[kMaxScenes];
};
static_assert(sizeof(SceneBankRecord) == 4 + kMaxScenes * sizeof(SceneRecord),
              "SceneBankRecord is packed");
inline size_t scene_bank_bytes(size_t count) {
    return 4 + count * sizeof(SceneRecord);
}
inline SceneRecord scene_record(const Scene& s) {
    SceneRecord r{};
    std::memcpy(r.name, s.name, sizeof(r.name));
    r.num_parts    = s.num_parts;
    r.legacy_group = s.legacy_group;
    for (size_t k = 0; k < kMaxSceneParts; ++k)
        std::memcpy(r.parts[k], &s.parts[k], sizeof(r.parts[k]));
    return r;
}
inline Scene scene_from_record(const SceneRecord& r) {
    Scene s{};
    std::memcpy(s.name, r.name, sizeof(s.name));
    s.num_parts    = r.num_parts;
    s.legacy_group = r.legacy_group;
    for (size_t k = 0; k < kMaxSceneParts; ++k)
        std::memcpy(&s.parts[k], r.parts[k], sizeof(r.parts[k]));
    return s;
}

// How the scenes cross the stage, as NVS keeps it: a version, then for each
// scene with parts that do its index, those parts (a bit each), a sum of its
// record and an Across a part. A firmware that knows nothing of this may have
// moved or changed the scenes since: the sum says which one each belongs to,
// and one that is no longer there is left out.
constexpr uint8_t kAcrossVersion = 1;
constexpr size_t kAcrossBytesMax = 1 + kMaxScenes * (4 + kMaxSceneParts * sizeof(Across));
inline uint16_t record_sum(const SceneRecord& r) {  // FNV-1a, folded
    uint32_t h    = 2166136261u;
    const auto* b = reinterpret_cast<const uint8_t*>(&r);
    for (size_t i = 0; i < sizeof(r); ++i)
        h = (h ^ b[i]) * 16777619u;
    return static_cast<uint16_t>(h ^ (h >> 16));
}
// Returns the bytes written to `out` (kAcrossBytesMax at most), 0 when no part
// crosses it.
inline size_t pack_across(const SceneBank& bank, uint8_t* out) {
    size_t n = 1;
    out[0]   = kAcrossVersion;
    for (size_t i = 0; i < bank.count && i < kMaxScenes; ++i) {
        const Scene& s = bank.scenes[i];
        size_t at      = n + 4;
        uint8_t mask   = 0;
        for (size_t k = 0; k < s.num_parts && k < kMaxSceneParts; ++k) {
            if (across_shape(s.parts[k].across) == kAcrossOff) continue;
            mask |= static_cast<uint8_t>(1u << k);
            std::memcpy(out + at, &s.parts[k].across, sizeof(Across));
            at += sizeof(Across);
        }
        if (!mask) continue;
        const uint16_t sum = record_sum(scene_record(s));
        out[n]             = static_cast<uint8_t>(i);
        out[n + 1]         = mask;
        out[n + 2]         = static_cast<uint8_t>(sum);
        out[n + 3]         = static_cast<uint8_t>(sum >> 8);
        n                  = at;
    }
    return n > 1 ? n : 0;
}
inline void unpack_across(const uint8_t* in, size_t bytes, SceneBank& bank) {
    if (bytes < 1 || in[0] != kAcrossVersion) return;
    const size_t scenes = bank.count < kMaxScenes ? bank.count : kMaxScenes;
    for (size_t n = 1; n + 4 <= bytes;) {
        const size_t index  = in[n];
        const uint8_t mask  = in[n + 1];
        const auto sum      = static_cast<uint16_t>(in[n + 2] | (in[n + 3] << 8));
        n                  += 4;
        // Its own place first: two scenes may well be the same.
        Scene* s = nullptr;
        for (size_t k = 0; k < scenes && !s; ++k) {
            Scene& at = bank.scenes[(index + k) % scenes];
            if (record_sum(scene_record(at)) == sum) s = &at;
        }
        for (size_t k = 0; k < kMaxSceneParts; ++k) {
            if (!((mask >> k) & 1)) continue;
            if (n + sizeof(Across) > bytes) return;
            if (s && k < s->num_parts) std::memcpy(&s->parts[k].across, in + n, sizeof(Across));
            n += sizeof(Across);
        }
    }
}

// The fixture group a part plays on, -1 = its outputs.
inline int part_group(const ScenePart& p) {
    return scene_group_of(p.fixture_mode);
}

// The palette a part gives its effect, -1 = the effect's own colours.
inline int part_palette(const ScenePart& p) {
    return static_cast<int>(p.palette) - 1;
}

// Every output the scene plays on.
inline uint8_t scene_mask(const Scene& s) {
    uint8_t m = 0;
    for (size_t i = 0; i < s.num_parts && i < kMaxSceneParts; ++i)
        m |= s.parts[i].mask;
    return m;
}

// Every fixture group it plays on, bit g = group g.
inline uint32_t scene_groups(const Scene& s) {
    uint32_t m = 0;
    for (size_t i = 0; i < s.num_parts && i < kMaxSceneParts; ++i)
        if (const int g = part_group(s.parts[i]); g >= 0) m |= 1u << g;
    return m;
}

// The part that holds `output`, nullptr when the scene leaves it alone.
inline const ScenePart* scene_part_for(const Scene& s, size_t output) {
    for (size_t i = 0; i < s.num_parts && i < kMaxSceneParts; ++i)
        if ((s.parts[i].mask >> output) & 1) return &s.parts[i];
    return nullptr;
}

// The part a scene plays on `group`: the one aimed at it, else the first —
// any scene can be called on any group. nullptr when it has no part.
inline const ScenePart* scene_part_for_group(const Scene& s, int group) {
    for (size_t i = 0; i < s.num_parts && i < kMaxSceneParts; ++i)
        if (part_group(s.parts[i]) == group) return &s.parts[i];
    return s.num_parts ? &s.parts[0] : nullptr;
}

// Puts `p` in place of the scene's part `k` (num_parts = a new one). The other
// parts give up the outputs or the group it asks for, and go when nothing is
// left of them. Returns its index then, -1 (nothing done) when the scene is full.
inline int scene_set_part(Scene& s, size_t k, const ScenePart& p) {
    ScenePart kept[kMaxSceneParts] = {};
    size_t n                       = 0;
    int at                         = -1;
    for (size_t i = 0; i < s.num_parts || i == k; ++i) {
        ScenePart q = i == k ? p : s.parts[i];
        if (i == k) {
            at = static_cast<int>(n);
        } else if (part_group(q) >= 0) {
            if (part_group(q) == part_group(p)) continue;
        } else if ((q.mask = static_cast<uint8_t>(q.mask & ~p.mask)) == 0) {
            continue;
        }
        if (n == kMaxSceneParts) return -1;
        kept[n++] = q;
    }
    std::memcpy(s.parts, kept, sizeof(kept));
    s.num_parts = static_cast<uint8_t>(n);
    return at;
}

// Parts without a target go; an output or a group claimed twice stays with
// the first part. A scene left with none keeps its first part, aimed nowhere:
// it is still the look the scene plays when it is called on a group.
inline void sanitize_scene(Scene& s) {
    close_name(s.name);
    size_t n = s.num_parts > kMaxSceneParts ? kMaxSceneParts : s.num_parts;
    if (n && s.legacy_group && s.legacy_group <= kMaxGroups && part_group(s.parts[0]) < 0) {
        s.parts[0].fixture_mode = pack_scene_mode(scene_mode_of(s.parts[0].fixture_mode),
                                                  scene_reverse_of(s.parts[0].fixture_mode),
                                                  s.legacy_group - 1);
        n                       = 1;
    }
    s.legacy_group  = 0;
    uint8_t seen    = 0;
    uint32_t groups = 0;
    size_t out      = 0;
    for (size_t i = 0; i < n; ++i) {
        ScenePart p = s.parts[i];
        int g       = part_group(p);
        if (g >= static_cast<int>(kMaxGroups)) g = -1;
        p.fixture_mode = pack_scene_mode(scene_mode_of(p.fixture_mode),
                                         scene_reverse_of(p.fixture_mode), g);
        p.across       = sanitize_across(p.across);
        if (p.palette > kMaxPalettes) p.palette = 0;
        p.mask = g >= 0 ? 0 : static_cast<uint8_t>(p.mask & ~seen);
        if (i == 0) s.parts[0] = p;
        const bool homeless = g >= 0 ? ((groups >> g) & 1) != 0 : p.mask == 0;
        if (homeless) continue;
        if (g >= 0) groups |= 1u << g;
        seen           |= p.mask;
        s.parts[out++]  = p;
    }
    if (out == 0 && n > 0) out = 1;
    for (size_t i = out; i < kMaxSceneParts; ++i)
        s.parts[i] = ScenePart{};
    s.num_parts = static_cast<uint8_t>(out);
    std::memset(s.reserved, 0, sizeof(s.reserved));
}

// A one-part scene: `effect` on the outputs of `mask`, or on `group` when it
// is not -1. `fixture_mode` may carry the reverse bit.
inline Scene make_scene(const char* name, uint8_t mask, uint8_t effect,
                        uint8_t fixture_mode = kFixtureModeEach, int group = -1) {
    Scene s{};
    for (size_t i = 0; i + 1 < kSceneNameMax && name[i]; ++i)
        s.name[i] = name[i];
    s.num_parts = 1;
    s.parts[0]  = ScenePart{ mask,
                            effect,
                            pack_scene_mode(scene_mode_of(fixture_mode),
                                             scene_reverse_of(fixture_mode), group),
                            0,
                             {} };
    sanitize_scene(s);
    return s;
}

// A v3 list becomes one effect and one single-part scene per entry, at the
// same index — references to a scene (boot, failsafe) keep pointing at it.
inline void migrate_scenes_v3(const SceneBankV3& old, EffectBank& effects, SceneBank& scenes) {
    std::memset(&effects, 0, sizeof(effects));
    std::memset(&scenes, 0, sizeof(scenes));
    const size_t n = old.count > kMaxScenes ? kMaxScenes : old.count;
    for (size_t i = 0; i < n; ++i) {
        const SceneV3& o   = old.scenes[i];
        effects.effects[i] = effect_from_scene_v3(o);
        // The v3 byte held the mode, the direction and the default group.
        scenes.scenes[i] = make_scene(effects.effects[i].name, o.channel_mask,
                                      static_cast<uint8_t>(i), o.fixture_mode,
                                      scene_group_of(o.fixture_mode));
    }
    effects.count = static_cast<uint8_t>(n);
    scenes.count  = static_cast<uint8_t>(n);
}

// Where scene `idx` lands after the list is edited; -1 when it was deleted.
// Keeps boot/failsafe/active references on the same scene, not the same slot.
enum class SceneEdit : uint8_t { Delete, Move };
inline int remap_scene_index(int idx, SceneEdit op, size_t a, size_t b = 0) {
    if (idx < 0) return idx;
    const auto i = static_cast<size_t>(idx);
    if (op == SceneEdit::Delete) {
        if (i == a) return -1;
        return i > a ? idx - 1 : idx;
    }
    if (i == a) return static_cast<int>(b);        // the moved scene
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

// A fixture: a run of physical LEDs the scenes treat as one luminaire (a bar,
// a tube). Physical positions, like the gaps (pixel 0 = first on the wire);
// fixtures never overlap each other, a gap inside one only shortens it.
//
// An output is its fixtures: it has one at least and ends with the last of
// them. Nothing else says how long it is.
constexpr size_t kMaxFixtures          = 32;
constexpr uint16_t kDefaultFixtureLeds = 144;  // the one fixture of a fresh output
struct Fixture {
    uint16_t pos;  // first physical LED, 0-based
    uint16_t len;  // LEDs (0 = unused slot) | profile << 12 | kFixtureReversed
};
// In Fixture::len: the fixture is mounted the other way round — the scenes run
// through it backwards (its LEDs on the wire are untouched). A flag bit, not a
// field, so the NVS layout and the sort keep it for free.
constexpr uint16_t kFixtureReversed = 0x8000;
// Likewise in Fixture::len, the fixture's DMX profile (index in the
// ProfileBank), on the three bits a length never reaches: a fixture is at
// most led::kMaxPixelsPerChannel LEDs long. Zero — any blob written before
// the profiles — is the first profile.
constexpr unsigned kFixtureProfileShift = 12;
constexpr uint16_t kFixtureProfileMask  = 0x7000;
constexpr uint16_t kFixtureLenMask      = 0x0FFF;
inline uint16_t fixture_len(const Fixture& f) {
    return f.len & kFixtureLenMask;
}
inline bool fixture_reversed(const Fixture& f) {
    return (f.len & kFixtureReversed) != 0;
}
inline uint8_t fixture_profile(const Fixture& f) {
    return static_cast<uint8_t>((f.len & kFixtureProfileMask) >> kFixtureProfileShift);
}
inline Fixture make_fixture(uint16_t pos, uint16_t len, bool reversed = false,
                            uint8_t profile = 0) {
    return Fixture{ pos, static_cast<uint16_t>(
                             (len & kFixtureLenMask) |
                             ((profile << kFixtureProfileShift) & kFixtureProfileMask) |
                             (reversed ? kFixtureReversed : 0)) };
}

// Sorts by position, drops empty / out-of-range / overlapping fixtures (the
// later one of an overlap goes) and packs the rest first. Returns the count.
inline size_t normalize_fixtures(Fixture* f, size_t n) {
    size_t used = 0;
    for (size_t i = 0; i < n; ++i)
        if (fixture_len(f[i]) && f[i].pos < led::kMaxPixelsPerChannel) f[used++] = f[i];
    for (size_t i = 1; i < used; ++i)
        for (size_t j = i; j > 0 && f[j].pos < f[j - 1].pos; --j) {
            const Fixture t = f[j];
            f[j]            = f[j - 1];
            f[j - 1]        = t;
        }
    size_t out = 0;
    for (size_t i = 0; i < used; ++i) {
        if (out && f[i].pos < static_cast<uint32_t>(f[out - 1].pos) + fixture_len(f[out - 1]))
            continue;
        f[out++] = f[i];
    }
    for (size_t i = out; i < n; ++i)
        f[i] = Fixture{ 0, 0 };
    return out;
}

inline size_t fixture_count(const Fixture* f, size_t n) {
    size_t k = 0;
    while (k < n && f[k].len)
        ++k;
    return k;
}

// How a channel's pixels fill its DMX universes (ChannelConfig::packing).
constexpr uint8_t kPackContinuous  = 0;  // byte after byte: a pixel may straddle two universes
constexpr uint8_t kPackWholePixels = 1;  // whole pixels only (170 RGB / 128 RGBW per universe)
constexpr uint8_t kPackPerFixture  = 2;  // each fixture from slot 1 of a new universe, whole pixels
constexpr uint8_t kPackFixtureColour = 3;  // one colour per fixture: 3 (RGBW: 4) channels a bar
// Legacy: "DMX control mode" used to be a fifth layout value — no pixel data,
// the fixtures on their profiles from (universe_start, dmx_start). It is now
// two switches of its own (see the flags below); sanitize_channel converts a
// stored 4, and the accessors read a raw one the old way.
constexpr uint8_t kPackControl = 4;
constexpr uint8_t kPackCount   = 5;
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
// output takes no universe and only plays scenes. Zero — any blob written
// before these bits — is pixel mapping alone, as it always was; a firmware
// that does not know them reads an unknown layout, which it sanitizes to
// continuous pixel mapping.
constexpr uint8_t kPackLayoutMask = 0x07;
constexpr uint8_t kChanFixtureCtl = 0x40;
constexpr uint8_t kChanNoPixelMap = 0x80;
// An RGBW output's white LED, for the colours the box makes itself (effects,
// scenes, fixtures, failsafe, identify) — never the pixels a desk sends:
// substitute takes the white the three colours share off them and onto W,
// add puts it on W as well (brighter, pastels whiten), off leaves W dark.
// Bits 3-4 of packing; 0, every blob of before, is substitute.
constexpr uint8_t kChanWhiteShift  = 3;
constexpr uint8_t kChanWhiteMask   = 0x18;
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
// Ids of the layouts ("control" for a backup or a command of before the
// switches). packing_id() takes the layout bits of a packing byte.
inline const char* packing_id(uint8_t p) {
    static const char* const kIds[]  = { "continuous", "whole", "fixture", "colour", "control" };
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
    uint16_t universe_start;  // 1..32767
    uint16_t dmx_start;       // 1..512
    uint16_t pixel_count;     // 1..1024 live LEDs: what the fixtures add up to, never set by hand
    uint8_t brightness;       // 0..255
    uint8_t grouping;         // 1..8
    bool invert_direction;
    uint32_t clock_hz;  // only for clocked protocols

    // Gamma correction + white balance, applied at encode time (LED
    // protocols only). Appended for NVS tail migration; 0 = unset.
    uint8_t gamma_x10;  // 10 = linear .. 40 = gamma 4.0; 0 → sanitized to 10
    uint8_t wb_r;       // 255 = unity; 0 → sanitized to 255
    uint8_t wb_g;
    uint8_t wb_b;
    // Dead physical pixels (normalized: sorted, merged, used slots first;
    // zero-fill migration = none). pixel_count counts LIVE pixels.
    led::PixelGap gaps[led::kMaxPixelGaps];
    // Fixtures (normalized, one at least; see adopt_led_count for the records
    // of an output that had none).
    Fixture fixtures[kMaxFixtures];
    // How the pixels fill the DMX universes (kPack*), and the kChan* switches.
    // Zero-fill migration = continuous pixel mapping, all there was before.
    uint8_t packing;
    // The fixture address, 24 bits little-endian: universe << 9 | (slot - 1).
    // These were the struct's tail padding: the record keeps its size, so an
    // older firmware still loads it (see fix_universe / set_fix_address).
    uint8_t fix_addr[3];
};
static_assert(sizeof(ChannelConfig) == 184, "ChannelConfig is an NVS record: its size is frozen");

// The pixel layout (kPackContinuous .. kPackFixtureColour).
inline uint8_t pixel_layout(const ChannelConfig& c) {
    const uint8_t l = c.packing & kPackLayoutMask;
    return l < kPackControl ? l : kPackContinuous;
}
inline bool legacy_control(const ChannelConfig& c) {
    return (c.packing & kPackLayoutMask) == kPackControl;
}
inline bool pixel_mapped(const ChannelConfig& c) {
    return !(c.packing & kChanNoPixelMap) && !legacy_control(c);
}
inline bool fixture_controlled(const ChannelConfig& c) {
    return (c.packing & kChanFixtureCtl) != 0 || legacy_control(c);
}
// Where the fixtures' channels start (a raw legacy value: the channel's own).
inline uint16_t fix_universe(const ChannelConfig& c) {
    if (legacy_control(c)) return c.universe_start;
    return static_cast<uint16_t>(((c.fix_addr[1] | (c.fix_addr[2] << 8)) >> 1) & 0x7FFF);
}
inline uint16_t fix_dmx_start(const ChannelConfig& c) {  // 1..512
    if (legacy_control(c)) return c.dmx_start;
    return static_cast<uint16_t>(((c.fix_addr[0] | (c.fix_addr[1] << 8)) & 0x1FF) + 1);
}
inline void set_fix_address(ChannelConfig& c, uint16_t universe, uint16_t dmx_start) {
    const uint32_t slot = dmx_start >= 1 && dmx_start <= 512 ? dmx_start - 1u : 0u;
    const uint32_t v    = (static_cast<uint32_t>(universe & 0x7FFF) << 9) | slot;
    c.fix_addr[0]       = static_cast<uint8_t>(v);
    c.fix_addr[1]       = static_cast<uint8_t>(v >> 8);
    c.fix_addr[2]       = static_cast<uint8_t>(v >> 16);
}
inline void set_pixel_layout(ChannelConfig& c, uint8_t layout) {
    c.packing = static_cast<uint8_t>((c.packing & ~kPackLayoutMask) |
                                     (layout < kPackControl ? layout : kPackContinuous));
}
// Which of the two drive the output; the pixel layout, the white mode and both
// addresses stay.
inline void set_dmx_modes(ChannelConfig& c, bool pixels, bool fixtures) {
    c.packing = static_cast<uint8_t>(pixel_layout(c) | (c.packing & kChanWhiteMask) |
                                     (pixels ? 0 : kChanNoPixelMap) |
                                     (fixtures ? kChanFixtureCtl : 0));
}
inline uint8_t white_mode(const ChannelConfig& c) {
    const uint8_t m = (c.packing & kChanWhiteMask) >> kChanWhiteShift;
    return m < kWhiteCount ? m : kWhiteSubstitute;
}
inline void set_white_mode(ChannelConfig& c, uint8_t m) {
    c.packing = static_cast<uint8_t>((c.packing & ~kChanWhiteMask) |
                                     ((m < kWhiteCount ? m : 0) << kChanWhiteShift));
}

// Where the output ends on the wire: just past its last fixture (physical).
inline uint16_t fixtures_end(const ChannelConfig& c) {
    const size_t n = fixture_count(c.fixtures, kMaxFixtures);
    return n ? static_cast<uint16_t>(c.fixtures[n - 1].pos + fixture_len(c.fixtures[n - 1])) : 0;
}

// One fixture over the first `leds` LEDs: the plainest output there is.
inline void set_one_fixture(ChannelConfig& c, uint16_t leds) {
    std::memset(c.fixtures, 0, sizeof(c.fixtures));
    c.fixtures[0] = make_fixture(0, leds);
    c.pixel_count = static_cast<uint16_t>(
        led::live_within(leds, c.gaps, led::gap_count(c.gaps, led::kMaxPixelGaps)));
}

// Fixtures in order, one at least, none past the wire's last LED; and
// pixel_count, the live LEDs they come to.
inline void sanitize_fixtures(ChannelConfig& c) {
    for (Fixture& f : c.fixtures)
        if (f.pos < led::kMaxPixelsPerChannel &&
            f.pos + size_t{ fixture_len(f) } > led::kMaxPixelsPerChannel)
            f = make_fixture(f.pos, static_cast<uint16_t>(led::kMaxPixelsPerChannel - f.pos),
                             fixture_reversed(f), fixture_profile(f));
    if (!normalize_fixtures(c.fixtures, kMaxFixtures))
        c.fixtures[0] = make_fixture(0, kDefaultFixtureLeds);
    const uint16_t end = fixtures_end(c);
    const auto live    = [&] {
        return led::live_within(end, c.gaps, led::gap_count(c.gaps, led::kMaxPixelGaps));
    };
    // Every LED marked dead would leave an output with nothing to drive.
    if (live() == 0) std::memset(c.gaps, 0, sizeof(c.gaps));
    c.pixel_count = static_cast<uint16_t>(live());
}

// An NVS record or a backup of before the fixtures were mandatory: pixel_count
// was the output's length, with fixtures on some of it or none. The LEDs after
// the last fixture become one, which is all of them when there was none; the
// fixtures past the end, which nothing lit, go. Returns the new fixture's
// index, -1 when every LED had its own — any record written since then.
inline int adopt_led_count(ChannelConfig& c) {
    led::normalize_gaps(c.gaps, led::kMaxPixelGaps);
    const size_t ng    = led::gap_count(c.gaps, led::kMaxPixelGaps);
    const uint32_t cap = led::kMaxPixelsPerChannel;
    uint32_t end       = led::physical_count(c.pixel_count, c.gaps, ng);
    if (end > cap) end = cap;
    for (Fixture& f : c.fixtures) {
        if (f.pos >= end)
            f = Fixture{};
        else if (f.pos + uint32_t{ fixture_len(f) } > end)
            f = make_fixture(f.pos, static_cast<uint16_t>(end - f.pos), fixture_reversed(f),
                             fixture_profile(f));
    }
    const size_t n = normalize_fixtures(c.fixtures, kMaxFixtures);
    uint32_t from  = fixtures_end(c);
    while (n && from < end && led::live_index(from, c.gaps, ng) < 0)
        ++from;
    if (from >= end || n == kMaxFixtures) return -1;
    c.fixtures[n] = make_fixture(static_cast<uint16_t>(from), static_cast<uint16_t>(end - from));
    return static_cast<int>(n);
}

// Zero-filled tails from pre-gamma NVS blobs must read as identity — a wb of
// 0 would silently black a colour out. Called after every NVS load.
inline void sanitize_channel(ChannelConfig& c) {
    // Protocol 9 was DMX512 output, moved to the DMX node firmware: such a
    // channel (or any unknown value) comes back disabled rather than emitting
    // its slot count as LED pixels.
    if (static_cast<uint8_t>(c.protocol) >= static_cast<uint8_t>(led::Protocol::COUNT))
        c.protocol = led::Protocol::Off;
    // A clock under led::kMinClockHz inflates a clocked frame past
    // kMaxSamplesPerFrame, and the output backend then refuses every frame —
    // the channel goes dark. 0 means a pre-clock NVS blob rather than a slow
    // request, so it takes the default; clamping it to the floor would quietly
    // drop a legacy channel from 4 MHz to 500 kHz.
    if (c.clock_hz == 0)
        c.clock_hz = kDefaultClockHz;
    else if (c.clock_hz < led::kMinClockHz)
        c.clock_hz = led::kMinClockHz;
    else if (c.clock_hz > led::kMaxClockHz)
        c.clock_hz = led::kMaxClockHz;
    if (c.gamma_x10 < 10 || c.gamma_x10 > 40) c.gamma_x10 = 10;
    if (c.wb_r == 0) c.wb_r = 255;
    if (c.wb_g == 0) c.wb_g = 255;
    if (c.wb_b == 0) c.wb_b = 255;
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
    // A stored "control" layout becomes the two switches: no pixel mapping,
    // the fixtures on their profiles where the channel was addressed.
    if (legacy_control(c)) {
        set_fix_address(c, c.universe_start, c.dmx_start);
        c.packing = static_cast<uint8_t>(kPackContinuous | kChanNoPixelMap | kChanFixtureCtl |
                                         (c.packing & kChanWhiteMask));
    }
    c.packing &= kPackLayoutMask | kChanWhiteMask | kChanNoPixelMap | kChanFixtureCtl;
    if (((c.packing & kChanWhiteMask) >> kChanWhiteShift) >= kWhiteCount)
        c.packing = static_cast<uint8_t>(c.packing & ~kChanWhiteMask);
    if ((c.packing & kPackLayoutMask) >= kPackControl)
        c.packing = static_cast<uint8_t>(c.packing & ~kPackLayoutMask);
}

// ────────────────────────────────────────────────────────────────────────────
// API
// ────────────────────────────────────────────────────────────────────────────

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
// True while a scene part plays the effect.
bool effect_in_use(size_t effect_index);
// Refused (false) while the effect is in use: the scenes would lose their look.
// The parts that pointed past it follow their effect.
bool delete_effect(size_t effect_index);
bool move_effect(size_t from, size_t to);
// Replaces the whole bank (backup restore). count is clamped to kMaxEffects.
bool replace_effects(const Effect* effects, size_t count);

// Palette bank, with the effect bank's rules: a palette a scene part uses is
// not deleted, and the parts follow the list's edits.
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
// What scene `scene_index` plays on `output`: its part there, and the part's
// effect in the part's colours. `bank` and `palette` (-1 = the scene's own) put
// another effect or palette of the banks in their place. Read in one go, so a
// list edit on another task cannot pair a part with the wrong effect. False,
// with both blanked, when the scene leaves that output alone; a part whose
// effect is gone gives a blank one. `which`: the effect's place in the bank, or
// kSteadyEffect.
constexpr int kNoPalette = -2;  // as `palette`: the effect in its own colours
bool copy_scene_part(size_t scene_index, size_t output, Effect& effect, ScenePart& part,
                     int bank = -1, int palette = -1, uint8_t* which = nullptr);
// The same on a fixture group (scene_part_for_group). False when the scene has
// no part.
bool copy_scene_look(size_t scene_index, int group, Effect& effect, ScenePart& part, int bank = -1,
                     int palette = -1, uint8_t* which = nullptr);
// The effect of a part that is in no scene (the live controls').
void copy_part_look(const ScenePart& part, Effect& effect, int bank = -1, int palette = -1,
                    uint8_t* which = nullptr);
bool set_scene(size_t scene_index, const Scene& scene);
// Structural edits also remap boot_scene / failsafe_scene; a deleted
// reference is cleared (boot → none, failsafe scene mode → blackout).
// The playing scene lives in dmx_manager: callers remap it with
// dmx::scene_list_edited(). add_scene returns the new index, -1 when full.
int add_scene(const Scene& scene);
bool delete_scene(size_t scene_index);
bool move_scene(size_t from, size_t to);
// Replaces the whole list (backup restore). count is clamped to kMaxScenes.
bool replace_scenes(const Scene* scenes, size_t count);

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
// the outputs in its mask. The list order is the channel order.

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
    FixMode   = 14,  // 0 = the part's own, 1-63 each, 64-127 chain, 128-191 mirror, 192+ strip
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
    Palette  = 25,  // bands of 8: 0-7 = the scene's own colours, 8-15 = palette 1, ...
    // Over the stage (Across), 0 = the part's own each.
    Across = 26,   // 1-31 along its fixtures, 32-63 sweep, 64-95 circles, 96-127 radar;
                   // 128-159, 160-191 and 192-255 the same, only the phaser crossing
    Turn    = 27,  // 1 = to the right, 65 down, 129 left, 193 up, and between
    CentreX = 28,  // 1 = the left edge, 128 the middle, 255 the right edge
    CentreY = 29,  // 1 = the top, 255 the bottom
    Count,
};
constexpr uint8_t kCtlFlagFine = 0x01;  // Master only: coarse + fine channel
// The slot acts on a fixture group instead of outputs: `mask` holds the group
// index (every function but Strobe, Fade and Fseq, which ignore it).
constexpr uint8_t kCtlFlagGroup = 0x02;

// Lower-case ids (console, REST, backup) — indexed by CtlFn.
inline const char* ctl_fn_id(uint8_t fn) {
    static const char* const kIds[] = { "none",    "master",  "blackout", "strobe",    "scene",
                                        "speed",   "param",   "red",      "green",     "blue",
                                        "effect",  "fade",    "fseq",     "direction", "fixmode",
                                        "bank",    "ph_wave", "ph_rate",  "ph_spread", "ph_width",
                                        "block",   "groups",  "wings",    "ph_attack", "ph_decay",
                                        "palette", "across",  "turn",     "centre_x",  "centre_y" };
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
    uint8_t mask;   // outputs it acts on (bit n = output n); 0 reads as all
    uint8_t index;  // Red/Green/Blue: colour 0..kSceneColorsMax-1
    uint8_t flags;  // kCtlFlag*
};

struct ControlConfig {
    uint8_t enabled;
    uint8_t count;      // slots in use
    uint16_t universe;  // Art-Net port-address / sACN universe
    uint16_t address;   // first DMX channel, 1..512
    uint8_t reserved[2];
    ControlSlot slots[kMaxControlSlots];
};

constexpr uint16_t kDefaultControlUniverse = 100;

// The group a slot targets, -1 = its outputs.
inline int control_slot_group(const ControlSlot& s) {
    return (s.flags & kCtlFlagGroup) ? s.mask : -1;
}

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

inline ControlSlot control_slot(CtlFn fn, uint8_t mask = 0xFF, uint8_t index = 0,
                                uint8_t flags = 0) {
    return ControlSlot{ static_cast<uint8_t>(fn), mask, index, flags };
}

// Starting points for the editor. They replace the slot list only.
enum class ControlPreset : uint8_t { Simple, Full };
inline void control_apply_preset(ControlConfig& c, ControlPreset p) {
    std::memset(c.slots, 0, sizeof(c.slots));
    size_t n     = 0;
    c.slots[n++] = control_slot(CtlFn::Master, 0xFF, 0, kCtlFlagFine);
    c.slots[n++] = control_slot(CtlFn::Blackout);
    c.slots[n++] = control_slot(CtlFn::Strobe);
    c.slots[n++] = control_slot(CtlFn::Scene);
    if (p == ControlPreset::Full) {
        c.slots[n++] = control_slot(CtlFn::Speed);
        c.slots[n++] = control_slot(CtlFn::Param);
        c.slots[n++] = control_slot(CtlFn::Effect);
        for (uint8_t k = 0; k < 2; ++k) {
            c.slots[n++] = control_slot(CtlFn::Red, 0xFF, k);
            c.slots[n++] = control_slot(CtlFn::Green, 0xFF, k);
            c.slots[n++] = control_slot(CtlFn::Blue, 0xFF, k);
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
        // A group target needs a group (its index in `mask`) and a function
        // that acts on one.
        const auto fn       = static_cast<CtlFn>(s.fn);
        const bool group_fn = fn != CtlFn::None && fn != CtlFn::Strobe && fn != CtlFn::Fade &&
                              fn != CtlFn::Fseq;
        const bool group_valid = (s.flags & kCtlFlagGroup) && group_fn && s.mask < kMaxGroups;
        if (!group_valid) s.flags &= static_cast<uint8_t>(~kCtlFlagGroup);
        if (!group_valid && s.mask == 0) s.mask = 0xFF;
        if (s.index >= kSceneColorsMax) s.index = 0;
        if (s.fn != static_cast<uint8_t>(CtlFn::Master))
            s.flags &= static_cast<uint8_t>(~kCtlFlagFine);
        s.flags &= kCtlFlagFine | kCtlFlagGroup;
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
// fixture references one (Fixture::len), up to kMaxProfiles are kept.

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

constexpr size_t kMaxProfiles     = 8;  // 3 bits in Fixture::len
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
// output's fixture list can shift what a group points at. Own NVS blob,
// absent on an upgrade (= no groups).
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
constexpr uint8_t kStageRest       = 0xFF;  // StageItem::fixture: the LEDs of no fixture
constexpr uint8_t kStageSameWay    = 0x80;
constexpr size_t kStagePointsMax   = 8;
constexpr size_t kStageBytesMax    = 2044;
struct StageItem {
    uint8_t output;   // 0..kNumChannels-1
    uint8_t fixture;  // 0..kMaxFixtures-1 in the output's strip order, or kStageRest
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
    if (it.fixture >= kMaxFixtures && it.fixture != kStageRest) return false;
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

// What the plan placed as the LEDs of no fixture on `output` is `fixture` now
// (see adopt_led_count). False when it placed nothing of the kind.
inline bool stage_adopt(StageConfig& s, uint8_t output, uint8_t fixture) {
    StageItem it;
    for (size_t at = 0, next; (next = stage_read(s, at, it)) != 0; at = next)
        if (it.output == output && it.fixture == kStageRest) {
            s.data[at + 1] = fixture;
            return true;
        }
    return false;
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
// stage_adopt() on the stored plan.
void adopt_on_stage(size_t output, int fixture);

// ── MIDI map ────────────────────────────────────────────────────────────────
// What a pad, a button or a fader of a MIDI controller — or a key of the
// computer — does on the web UI's Live screen, where it is not what that
// screen gives it by itself. The browser has the controller; the box keeps the
// map, so that any computer finds it, the backup carries it, and a pad stays
// on its scene when the list is reordered. Own NVS blob, absent on an upgrade
// (= nothing mapped). Both enums are persisted: append only.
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
    // On an item of a list, or kMidiAll for the scene's own again
    Scene,
    Palette,
    Effect,
    // At a place: an output, kNumChannels + a group, or kMidiAll
    Level,
    Pick,
    Dark,
    // One of a few
    Bump,
    Wave,
    Mode,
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
    Bpm,
    Strobe,
    Fade,
    // The buttons
    Reverse,
    Beat,
    Half,
    Double,
    Freeze,
    Clear,
    Stop,
    Flash,
    // Over the stage: one of its shapes, three sliders, a button
    Across,
    Turn,
    CentreX,
    CentreY,
    PhaserOnly,
    Count
};
constexpr uint8_t kMidiAll     = 0xFF;  // MidiLink::arg
constexpr uint8_t kMidiHeld    = 0x80;  // in MidiLink::does: only while it is held
constexpr uint8_t kMidiBumps   = 3;     // white, strobe, dark
constexpr size_t kMaxMidiLinks = 128;
struct MidiLink {
    uint8_t from;    // MidiFrom << 4 | the MIDI channel, 0 where there is none
    uint8_t number;  // 0..127, 0 for a bend
    uint8_t does;    // MidiDo, with kMidiHeld
    uint8_t arg;     // 0 for an action that takes none
};
struct MidiMap {
    uint8_t count;
    uint8_t reserved[3];
    MidiLink links[kMaxMidiLinks];
};
static_assert(sizeof(MidiMap) == 4 + kMaxMidiLinks * 4, "MidiMap is packed");

// How many arguments an action takes besides kMidiAll, 0 = none at all.
inline uint8_t midi_args(MidiDo d) {
    switch (d) {
    case MidiDo::Scene: return kMaxScenes;
    case MidiDo::Palette: return kMaxPalettes;
    case MidiDo::Effect: return kMaxEffects;
    case MidiDo::Level:
    case MidiDo::Pick:
    case MidiDo::Dark: return kNumChannels + kMaxGroups;
    case MidiDo::Bump: return kMidiBumps;
    case MidiDo::Wave: return kPhaserWaveCount;
    case MidiDo::Mode: return kFixtureModeCount;
    case MidiDo::Across: return kAcrossCount;
    default: return 0;
    }
}
inline bool midi_link_valid(const MidiLink& l) {
    const uint8_t from = l.from >> 4, channel = l.from & 0x0F, does = l.does & 0x7F;
    if (from >= static_cast<uint8_t>(MidiFrom::Count) ||
        does >= static_cast<uint8_t>(MidiDo::Count))
        return false;
    if (l.number > 127 || (channel && from > static_cast<uint8_t>(MidiFrom::Bend))) return false;
    if (l.number && from == static_cast<uint8_t>(MidiFrom::Bend)) return false;
    const auto d       = static_cast<MidiDo>(does);
    const uint8_t args = midi_args(d);
    if (l.arg < args || (args == 0 && l.arg == 0)) return true;
    if (d == MidiDo::Effect && l.arg == kSteadyEffect) return true;
    // The scenes have no "own": what stops them is an action of its own.
    return l.arg == kMidiAll && d >= MidiDo::Palette && d <= MidiDo::Dark;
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
        if (static_cast<MidiDo>(l.does & 0x7F) == list && l.arg < midi_args(list)) {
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
