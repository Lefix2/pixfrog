#include "config_store.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mbedtls/sha256.h"
#include "nvs.h"
#include "nvs_flash.h"

namespace pixfrog::config {

namespace {

constexpr const char* TAG        = "CFG";
constexpr const char* kNamespace = "pixfrog";
constexpr const char* kKeyGlobal = "global";

GlobalConfig g_global{};
ChannelConfig g_channels[kNumChannels]{};
EffectBank g_fx{};
EXT_RAM_BSS_ATTR PaletteBank g_palettes{};
EXT_RAM_BSS_ATTR SceneBank g_bank{};
EXT_RAM_BSS_ATTR TriggerBank g_triggers{};
EXT_RAM_BSS_ATTR LiveLayout g_layout{};
ControlConfig g_control{};
FseqPlaylist g_playlist{};
GroupsConfig g_groups{};
ProfileBank g_profiles{};
// In PSRAM, unlike the rest: only the web UI reads it. Null when there was no
// memory for it — the plan then reads empty and refuses to be set.
StageConfig* g_stage = nullptr;
MidiMap g_midi{};
bool g_nvs_ok = false;

Shield g_shield = Shield::V1;
// The cards of each RibBit line, in PSRAM: null without the V2 shield.
ribbit::Line* g_lines = nullptr;

// The config lock (see ScopedLock). Created by init(); before that (and if
// creation failed) locking is a no-op — boot is single-threaded until then.
SemaphoreHandle_t g_mux = nullptr;

// Seqlock over the effect, palette, scene and trigger banks' RAM images, for the
// copy_*() readers: odd while an edit of one is in flight. Writers already
// hold the config lock; 32-bit for the P4.
std::atomic<uint32_t> g_bank_seq{ 0 };
struct BankEdit {
    BankEdit() { g_bank_seq.fetch_add(1, std::memory_order_acq_rel); }
    ~BankEdit() { g_bank_seq.fetch_add(1, std::memory_order_release); }
    BankEdit(const BankEdit&)            = delete;
    BankEdit& operator=(const BankEdit&) = delete;
};

constexpr const char* kKeyEffects  = "effects";
constexpr const char* kKeyPalettes = "palettes";
constexpr const char* kKeyScenes   = "scenes5";
constexpr const char* kKeyTriggers = "triggers";
constexpr const char* kKeyRollback = "rollback";
constexpr const char* kKeyControl  = "control2";
constexpr const char* kKeyPlaylist = "playlist";
constexpr const char* kKeyGroups   = "groups";
constexpr const char* kKeyProfiles = "profiles";
constexpr const char* kKeyStage    = "stage";
constexpr const char* kKeyMidi     = "midi2";
constexpr const char* kKeyLayout   = "live";
constexpr const char* kKeyShield   = "shield";
// Of the firmwares whose scenes played on outputs: not read.
constexpr const char* kKeysBefore[] = {
    "scenes", "v_scenes", "scenes4", "across", "control", "midi"
};

GlobalConfig make_default_global() {
    GlobalConfig g{};
    g.use_dhcp = true;
    std::strncpy(g.short_name, "pixfrog", kArtnetNameShortMax - 1);
    std::strncpy(g.long_name, "pixfrog LED controller", kArtnetNameLongMax - 1);
    g.artnet_poll_reply_unicast = false;
    g.refresh_rate_hz           = kDefaultRefreshHz;
    g.home_timeout_s            = 30;
    // Fresh installs dim the panel once idle — the ER-TFT2.79-1 backlight is
    // rated 30 000 h at its typical current. A config migrated from a
    // pre-dimming firmware zero-fills instead, keeping its always-bright look.
    g.tft_brightness  = 100;
    g.tft_idle_dim    = 60;
    g.tft_dim_delay_s = 30;
    return g;
}

ChannelConfig make_default_channel(size_t idx) {
    ChannelConfig c{};
    c.protocol       = led::Protocol::Off;  // channels start disabled; opt-in per channel
    c.color_order    = led::ColorOrder::GRB;
    c.universe_start = static_cast<uint16_t>(1 +
                                             idx * 6);  // give each channel 6 universes by default
    c.dmx_start      = 1;
    c.clock_hz       = kDefaultClockHz;
    c.gamma_x10      = 10;  // linear
    set_one_fixture(c, kDefaultFixtureLeds);
    return c;
}

// Usable starter set: one effect per showcase generator, and a scene that
// plays each on everything.
void fill_default_scenes() {
    BankEdit edit;
    std::memset(&g_fx, 0, sizeof(g_fx));
    std::memset(&g_bank, 0, sizeof(g_bank));
    struct Def {
        const char* name;
        uint8_t generator, speed, param, n;
        uint8_t rgb[kSceneColorsMax][3];
    };
    static const Def kDefs[] = {
        { "Warm white", kSceneFxSolid, 0, 0, 1, { { 255, 180, 110 } } },
        { "Chase", kSceneFxChase, 30, 3, 2, { { 255, 255, 255 }, { 255, 120, 0 } } },
        { "Rainbow", kSceneFxRainbow, 25, 1, 1, { { 255, 255, 255 } } },
        { "Blobs", kSceneFxBlobs, 20, 4, 3, { { 0, 90, 255 }, { 255, 0, 140 }, { 0, 255, 160 } } },
        { "Fire",
          kSceneFxFire,
          30,
          0,
          4,
          { { 180, 16, 0 }, { 255, 80, 0 }, { 255, 170, 20 }, { 255, 240, 150 } } },
        { "Twinkle", kSceneFxTwinkle, 30, 60, 2, { { 255, 200, 120 }, { 160, 200, 255 } } },
        { "Scanner", kSceneFxScanner, 40, 0, 1, { { 255, 0, 0 } } },
        { "Strobe", kSceneFxSolid, 0, 0, 2, { { 0, 0, 0 }, { 255, 255, 255 } } },
    };
    constexpr size_t kCount = sizeof(kDefs) / sizeof(kDefs[0]);
    for (size_t i = 0; i < kCount; ++i) {
        const Def& d = kDefs[i];
        Effect& e    = g_fx.effects[i];
        std::strncpy(e.name, d.name, kEffectNameMax - 1);
        e.generator  = d.generator;
        e.speed      = d.speed;
        e.param      = d.param;
        e.num_colors = d.n;
        std::memcpy(e.colors, d.rgb, sizeof(e.colors));
        g_bank.scenes[i] = make_scene(d.name, static_cast<uint8_t>(i));
    }
    g_fx.count   = static_cast<uint8_t>(kCount);
    g_bank.count = static_cast<uint8_t>(kCount);
}

// Two rows of eight, the width of a pad controller: the solids, then the whites
// and the palettes.
void fill_default_palettes() {
    struct Def {
        const char* name;
        uint8_t n;
        uint8_t rgb[kSceneColorsMax][3];
    };
    static const Def kDefs[] = {
        { "Red", 1, { { 255, 0, 0 } } },
        { "Orange", 1, { { 255, 80, 0 } } },
        { "Yellow", 1, { { 255, 190, 0 } } },
        { "Green", 1, { { 0, 255, 0 } } },
        { "Cyan", 1, { { 0, 220, 255 } } },
        { "Blue", 1, { { 0, 30, 255 } } },
        { "Violet", 1, { { 130, 0, 255 } } },
        { "Pink", 1, { { 255, 0, 120 } } },
        { "Warm white", 1, { { 255, 180, 110 } } },
        { "White", 1, { { 255, 255, 255 } } },
        { "Fire", 4, { { 180, 16, 0 }, { 255, 80, 0 }, { 255, 170, 20 }, { 255, 240, 150 } } },
        { "Ice", 3, { { 0, 60, 255 }, { 0, 200, 255 }, { 255, 255, 255 } } },
        { "Ocean", 3, { { 0, 20, 160 }, { 0, 110, 255 }, { 0, 255, 190 } } },
        { "Sunset", 3, { { 255, 60, 0 }, { 255, 0, 90 }, { 110, 0, 255 } } },
        { "Forest", 3, { { 0, 90, 10 }, { 40, 255, 0 }, { 190, 255, 0 } } },
        { "Party", 4, { { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 }, { 255, 190, 0 } } },
    };
    constexpr size_t kCount = sizeof(kDefs) / sizeof(kDefs[0]);
    BankEdit edit;
    std::memset(&g_palettes, 0, sizeof(g_palettes));
    for (size_t i = 0; i < kCount; ++i) {
        Palette& p = g_palettes.palettes[i];
        std::strncpy(p.name, kDefs[i].name, kEffectNameMax - 1);
        p.num_colors = kDefs[i].n;
        std::memcpy(p.colors, kDefs[i].rgb, sizeof(p.colors));
    }
    g_palettes.count = static_cast<uint8_t>(kCount);
}

// What a console starts with under its fingers.
void fill_default_triggers() {
    BankEdit edit;
    std::memset(&g_triggers, 0, sizeof(g_triggers));
    size_t n       = 0;
    const auto add = [&](const char* name, uint8_t effect, uint8_t mode) -> Trigger& {
        Trigger& t = g_triggers.triggers[n++];
        std::snprintf(t.name, sizeof(t.name), "%s", name);
        t.effect = effect;
        t.mode   = mode;
        return t;
    };
    // Indexes in the factory effects and palettes.
    constexpr uint8_t kTwinkle = 5, kScanner = 6, kWarmWhite = 8, kWhite = 9;
    add("White strobe", kSteadyEffect, kTriggerHeld).strobe_hz10 = 120;
    Trigger& beat    = add("Strobe the look", kSteadyEffect, kTriggerHeld);
    beat.blend       = kBlendMask;
    beat.strobe_hz10 = 100;
    Trigger& blind   = add("Blinder", kSteadyEffect, kTriggerHeld);
    blind.palette    = kWarmWhite + 1;
    blind.blend      = kBlendAdd;
    blind.fade_out   = 400;
    Trigger& sparks  = add("Sparkle", kTwinkle, kTriggerToggle);
    sparks.palette   = kWhite + 1;
    sparks.blend     = kBlendAdd;
    sparks.fade_in = sparks.fade_out = 300;
    Trigger& sweep                   = add("Sweep", kScanner, kTriggerOnce);
    sweep.palette                    = kWhite + 1;
    sweep.fixture_mode               = pack_scene_mode(kFixtureModeChain);
    sweep.blend                      = kBlendAdd;
    sweep.length                     = 1500;
    sweep.fade_out                   = 200;
    add("Black", kBlackEffect, kTriggerHeld);
    g_triggers.count = static_cast<uint8_t>(n);
}

// Loads a blob from NVS into dst (size bytes). Handles forward migration: if
// the stored blob is smaller than size (struct grew), the tail is zero-filled
// so new fields get their safe zero default. Returns false only on hard error
// or if the stored blob is *larger* than expected (downgrade scenario). A struct
// whose layout changes (fields moved, resized) takes another key.
bool nvs_load_blob(nvs_handle_t handle, const char* key, void* dst, size_t size) {
    size_t actual = 0;
    esp_err_t err = nvs_get_blob(handle, key, nullptr, &actual);
    if (err != ESP_OK) return false;
    if (actual > size) return false;  // stored blob larger than struct — reject
    std::memset(dst, 0, size);
    err = nvs_get_blob(handle, key, dst, &actual);
    return err == ESP_OK;
}

void nvs_save_blob(nvs_handle_t handle, const char* key, const void* src, size_t size) {
    esp_err_t err = nvs_set_blob(handle, key, src, size);
    if (err != ESP_OK) ESP_LOGE(TAG, "nvs_set_blob(%s) failed: %d", key, err);
}

void save_effects(nvs_handle_t h) {
    nvs_save_blob(h, kKeyEffects, &g_fx, effect_bank_bytes(g_fx.count));
}

void save_palettes(nvs_handle_t h) {
    nvs_save_blob(h, kKeyPalettes, &g_palettes, palette_bank_bytes(g_palettes.count));
}

void save_scenes(nvs_handle_t h) {
    auto* packed = static_cast<uint8_t*>(std::malloc(kSceneBytesMax));
    if (!packed) {
        ESP_LOGE(TAG, "no memory to save the scenes");
        return;
    }
    nvs_save_blob(h, kKeyScenes, packed, pack_scenes(g_bank, packed));
    std::free(packed);
}

void save_triggers(nvs_handle_t h) {
    nvs_save_blob(h, kKeyTriggers, &g_triggers, trigger_bank_bytes(g_triggers.count));
}

// One blob, already up to date in RAM; false = not persisted.
bool save_one(const char* key, const void* src, size_t size) {
    if (!g_nvs_ok) return false;
    nvs_handle_t h;
    if (nvs_open(kNamespace, NVS_READWRITE, &h) != ESP_OK) return false;
    nvs_save_blob(h, key, src, size);
    nvs_commit(h);
    nvs_close(h);
    return true;
}

// The lists that rarely fill up are stored to their last item in use: the NVS
// partition is small, and the loader zero-fills the rest.
bool save_groups() {
    return save_one(kKeyGroups, &g_groups,
                    offsetof(GroupsConfig, groups) + g_groups.count * sizeof(FixtureGroup));
}
size_t stage_bytes(const StageConfig& s) {
    return offsetof(StageConfig, data) + s.bytes;
}
bool save_stage() {
    return save_one(kKeyStage, g_stage, stage_bytes(*g_stage));
}

void save_midi(nvs_handle_t h) {
    nvs_save_blob(h, kKeyMidi, &g_midi, offsetof(MidiMap, links) + g_midi.count * sizeof(MidiLink));
}

// Persists what an edit touched: a bank, and what refers to it when the edit
// moved those references (the scenes' parts, the triggers, the global config's
// scenes, the MIDI map). RAM is already updated; false = not persisted.
constexpr unsigned kSaveEffects = 1, kSavePalettes = 2, kSaveScenes = 4, kSaveGlobal = 8,
                   kSaveMidi = 16, kSaveTriggers = 32;
bool persist(unsigned what) {
    if (!g_nvs_ok) return false;
    nvs_handle_t h;
    if (nvs_open(kNamespace, NVS_READWRITE, &h) != ESP_OK) return false;
    if (what & kSaveEffects) save_effects(h);
    if (what & kSavePalettes) save_palettes(h);
    if (what & kSaveScenes) save_scenes(h);
    if (what & kSaveGlobal) nvs_save_blob(h, kKeyGlobal, &g_global, sizeof(g_global));
    if (what & kSaveMidi) save_midi(h);
    if (what & kSaveTriggers) save_triggers(h);
    nvs_commit(h);
    nvs_close(h);
    return true;
}

// The list edits the banks share, in RAM: `count` records in use at `a`.
template <typename T> void list_remove(T* a, uint8_t& count, size_t i) {
    std::memmove(&a[i], &a[i + 1], (count - i - 1) * sizeof(T));
    a[--count] = T{};
}
template <typename T> void list_move(T* a, size_t from, size_t to) {
    const T moved = a[from];
    if (from < to)
        std::memmove(&a[from], &a[from + 1], (to - from) * sizeof(T));
    else
        std::memmove(&a[to + 1], &a[to], (from - to) * sizeof(T));
    a[to] = moved;
}

// A stored bank image: the 4-byte header, then exactly `count` records.
template <typename Bank>
bool load_bank(nvs_handle_t h, const char* key, Bank& bank, size_t max_count, size_t record) {
    size_t size = 0;
    if (nvs_get_blob(h, key, nullptr, &size) != ESP_OK) return false;
    if (!nvs_load_blob(h, key, &bank, sizeof(bank))) return false;
    return size >= 4 && bank.count <= max_count && size == 4 + bank.count * record;
}

// False when there is no list this firmware can read.
bool load_scenes(nvs_handle_t h) {
    auto* packed = static_cast<uint8_t*>(std::malloc(kSceneBytesMax));
    // Going on would read as "no list" and write the factory scenes over it.
    ESP_ERROR_CHECK(packed ? ESP_OK : ESP_ERR_NO_MEM);
    size_t n = kSceneBytesMax;
    bool ok  = nvs_get_blob(h, kKeyScenes, packed, &n) == ESP_OK;
    if (ok) {
        BankEdit edit;
        ok = unpack_scenes(packed, n, g_bank);
    }
    std::free(packed);
    return ok;
}

template <typename T> void sanitize_list(T* a, size_t count, size_t cap, void (*fix)(T&)) {
    for (size_t i = 0; i < cap; ++i) {
        if (i < count)
            fix(a[i]);
        else
            a[i] = T{};
    }
}

void sanitize_banks() {
    std::memset(g_fx.reserved, 0, sizeof(g_fx.reserved));
    sanitize_list(g_fx.effects, g_fx.count, kMaxEffects, sanitize_effect);
    std::memset(g_palettes.reserved, 0, sizeof(g_palettes.reserved));
    sanitize_list(g_palettes.palettes, g_palettes.count, kMaxPalettes, sanitize_palette);
    std::memset(g_bank.reserved, 0, sizeof(g_bank.reserved));
    sanitize_list(g_bank.scenes, g_bank.count, kMaxScenes, sanitize_scene);
    std::memset(g_triggers.reserved, 0, sizeof(g_triggers.reserved));
    sanitize_list(g_triggers.triggers, g_triggers.count, kMaxTriggers, sanitize_trigger);
}

// Follows `ref`, an index into a list stored as index + `base`, through an edit of
// that list. True when it changed. What is no index stays: none, k*Effect.
bool remap_ref(uint8_t& ref, int base, size_t count, SceneEdit op, size_t a, size_t b) {
    const int from = ref - base;
    if (from < 0 || from >= static_cast<int>(count)) return false;
    const int to = remap_scene_index(from, op, a, b);
    if (to == from) return false;
    ref = static_cast<uint8_t>(to + base);
    return true;
}
// The same for the parts of the scenes and for the triggers, into the effects or
// the palettes. Returns what then needs persisting too.
unsigned remap_looks(uint8_t ScenePart::* part, uint8_t Trigger::* trigger, int base, size_t count,
                     SceneEdit op, size_t a, size_t b) {
    unsigned changed = 0;
    for (size_t i = 0; i < g_bank.count; ++i)
        for (size_t k = 0; k < g_bank.scenes[i].num_parts; ++k)
            if (remap_ref(g_bank.scenes[i].parts[k].*part, base, count, op, a, b))
                changed |= kSaveScenes;
    for (size_t i = 0; i < g_triggers.count; ++i)
        if (remap_ref(g_triggers.triggers[i].*trigger, base, count, op, a, b))
            changed |= kSaveTriggers;
    return changed;
}
bool look_uses(uint8_t ScenePart::* part, uint8_t Trigger::* trigger, size_t v) {
    for (size_t s = 0; s < g_bank.count; ++s)
        for (size_t k = 0; k < g_bank.scenes[s].num_parts; ++k)
            if (g_bank.scenes[s].parts[k].*part == v) return true;
    for (size_t t = 0; t < g_triggers.count; ++t)
        if (g_triggers.triggers[t].*trigger == v && !g_triggers.triggers[t].scene) return true;
    return false;
}

// Follows boot/failsafe references through a list edit. Returns true when
// either changed (the global config then needs persisting too).
bool remap_global_scene_refs(SceneEdit op, size_t a, size_t b) {
    const int boot      = remap_scene_index(static_cast<int>(g_global.boot_scene) - 1, op, a, b);
    const auto nb       = static_cast<uint8_t>(boot < 0 ? 0 : boot + 1);
    bool changed        = nb != g_global.boot_scene;
    g_global.boot_scene = nb;
    const int fs        = remap_scene_index(g_global.failsafe_scene, op, a, b);
    if (fs < 0) {
        g_global.failsafe_scene = 0;
        if (g_global.failsafe_mode == kFailsafeScene) g_global.failsafe_mode = kFailsafeBlackout;
        changed = true;
    } else if (fs != g_global.failsafe_scene) {
        g_global.failsafe_scene = static_cast<uint8_t>(fs);
        changed                 = true;
    }
    return changed;
}
// And those of the triggers, `count` scenes in the list before the edit.
bool remap_trigger_scenes(size_t count, SceneEdit op, size_t a, size_t b) {
    bool changed = false;
    BankEdit edit;
    for (size_t i = 0; i < g_triggers.count; ++i)
        changed = remap_ref(g_triggers.triggers[i].scene, 1, count, op, a, b) || changed;
    return changed;
}

void channel_key(size_t idx, char buf[8]) {
    std::memcpy(buf, "out", 3);
    buf[3] = static_cast<char>('0' + idx);
    buf[4] = '\0';
}

}  // namespace

namespace {

// Try a hard reset of the NVS partition (erase + re-init). Returns true if
// it succeeds. Used both at boot (to recover from any first-time failure)
// and as a last-ditch repair when nvs_open keeps failing.
bool nvs_hard_reset() {
    ESP_LOGW(TAG, "performing nvs_flash_erase + reinit");
    esp_err_t err = nvs_flash_erase();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_flash_erase failed: %s", esp_err_to_name(err));
        return false;
    }
    err = nvs_flash_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_flash_init after erase failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

void fill_ram_defaults() {
    g_control  = default_control();
    g_playlist = FseqPlaylist{};
    g_groups   = GroupsConfig{};
    g_profiles = default_profiles();
    g_global   = make_default_global();
    for (size_t i = 0; i < kNumChannels; ++i)
        g_channels[i] = make_default_channel(i);
    fill_default_scenes();
    fill_default_palettes();
    fill_default_triggers();
    std::memset(&g_layout, 0, sizeof(g_layout));
    if (g_stage) *g_stage = StageConfig{};
    g_midi = MidiMap{};
    if (g_lines) std::memset(g_lines, 0, kNumChannels * sizeof(ribbit::Line));
}

void line_key(size_t i, char out[8]) {
    std::snprintf(out, 8, "line%u", static_cast<unsigned>(i));
}

// Only a V2 is written down: a box that never had one has nothing of it.
void settle_shield(nvs_handle_t h) {
    uint8_t was       = 0;
    size_t n          = 1;
    const bool stored = nvs_get_blob(h, kKeyShield, &was, &n) == ESP_OK && n == 1;
    if (g_shield == Shield::Simulated) return;  // not to be believed on a next boot
    if (g_shield == Shield::Unknown) {
        g_shield = stored && was == 2 ? Shield::V2 : Shield::V1;
        ESP_LOGW(TAG, "shield not read: taken for a V%d, as on the last boot",
                 g_shield == Shield::V2 ? 2 : 1);
        return;
    }
    const uint8_t is = g_shield == Shield::V2 ? 2 : 1;
    if (stored ? was != is : is == 2) nvs_set_blob(h, kKeyShield, &is, 1);
}

void make_room_for_lines() {
    if (shield_v2() && !g_lines)
        g_lines = static_cast<ribbit::Line*>(
            heap_caps_calloc(kNumChannels, sizeof(ribbit::Line), MALLOC_CAP_SPIRAM));
}

void load_lines(nvs_handle_t h) {
    if (!shield_v2()) return;
    make_room_for_lines();
    char key[8];
    for (size_t i = 0; g_lines && i < kNumChannels; ++i) {
        line_key(i, key);
        if (!nvs_load_blob(h, key, &g_lines[i], sizeof(g_lines[i]))) g_lines[i] = ribbit::Line{};
        ribbit::sanitize_line(g_lines[i]);
    }
}

}  // namespace

void set_shield(Shield seen) {
    g_shield = seen;
}

bool shield_v2() {
    return g_shield == Shield::V2 || g_shield == Shield::Simulated;
}
bool shield_v2_wired() {
    return g_shield == Shield::V2;
}
bool shield_simulated() {
    return g_shield == Shield::Simulated;
}

const ribbit::Line& get_line(size_t i) {
    static const ribbit::Line kEmpty{};
    return shield_v2() && g_lines && i < kNumChannels ? g_lines[i] : kEmpty;
}

bool set_line(size_t i, const ribbit::Line& line) {
    ScopedLock lock;
    if (!shield_v2() || !g_lines || i >= kNumChannels) return false;
    g_lines[i] = line;
    ribbit::sanitize_line(g_lines[i]);
    char key[8];
    line_key(i, key);
    // Only the cards there are: the rest loads as zeros.
    const bool saved = save_one(
        key, &g_lines[i], offsetof(ribbit::Line, cards) + g_lines[i].count * sizeof(ribbit::Card));
    // Its bars are the fixtures of the output, and say what their white LED does.
    return (!led::is_line(g_channels[i].protocol) || set_channel(i, g_channels[i])) && saved;
}

void init() {
    if (!g_mux) g_mux = xSemaphoreCreateRecursiveMutex();
    ScopedLock lock;
    if (!g_stage)
        g_stage = static_cast<StageConfig*>(
            heap_caps_calloc(1, sizeof(StageConfig), MALLOC_CAP_SPIRAM));
    make_room_for_lines();
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        // Any first-init error → erase + retry (covers NO_FREE_PAGES,
        // NEW_VERSION_FOUND, partition corruption, etc.).
        if (!nvs_hard_reset()) {
            ESP_LOGE(TAG, "NVS unrecoverable at boot — running with hard-coded "
                          "defaults; config changes WILL NOT PERSIST. "
                          "Check the partition table and `factory_test_nvs.bin`.");
            fill_ram_defaults();
            g_nvs_ok = false;
            return;
        }
    }

    nvs_handle_t h;
    err = nvs_open(kNamespace, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        // Namespace can't be opened — perform a hard reset and try once more.
        ESP_LOGW(TAG, "nvs_open(%s) failed (%s); attempting recovery", kNamespace,
                 esp_err_to_name(err));
        if (nvs_hard_reset()) {
            err = nvs_open(kNamespace, NVS_READWRITE, &h);
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG,
                     "NVS namespace still not openable (%s) after erase — "
                     "running with hard-coded defaults; config changes "
                     "WILL NOT PERSIST.",
                     esp_err_to_name(err));
            fill_ram_defaults();
            g_nvs_ok = false;
            return;
        }
    }

    settle_shield(h);
    {
        size_t stored_size = 0;
        const bool exists  = nvs_get_blob(h, kKeyGlobal, nullptr, &stored_size) == ESP_OK;
        if (!exists || !nvs_load_blob(h, kKeyGlobal, &g_global, sizeof(g_global))) {
            g_global = make_default_global();
            nvs_save_blob(h, kKeyGlobal, &g_global, sizeof(g_global));
        } else if (stored_size < sizeof(g_global)) {
            // Struct grew (firmware upgrade): persist the zero-filled tail now.
            nvs_save_blob(h, kKeyGlobal, &g_global, sizeof(g_global));
            ESP_LOGI(TAG, "global config migrated (%u→%u bytes)",
                     static_cast<unsigned>(stored_size), static_cast<unsigned>(sizeof(g_global)));
        }
    }

    if (g_global.refresh_rate_hz < kMinRefreshHz || g_global.refresh_rate_hz > kMaxRefreshHz) {
        g_global.refresh_rate_hz = kDefaultRefreshHz;
        nvs_save_blob(h, kKeyGlobal, &g_global, sizeof(g_global));
    }
    close_name(g_global.short_name);
    close_name(g_global.long_name);

    char key[8];
    for (size_t i = 0; i < kNumChannels; ++i) {
        channel_key(i, key);
        const bool stored = nvs_load_blob(h, key, &g_channels[i], sizeof(ChannelConfig));
        if (!stored) g_channels[i] = make_default_channel(i);
        sanitize_channel(g_channels[i], shield_v2());
        if (!stored) nvs_save_blob(h, key, &g_channels[i], channel_bytes(g_channels[i]));
        // The record of a firmware before the settings of each fixture: not read.
        const char before[4] = { 'c', 'h', static_cast<char>('0' + i), '\0' };
        nvs_erase_key(h, before);
    }

    load_lines(h);

    for (const char* before : kKeysBefore)
        nvs_erase_key(h, before);
    // The scenes count on the effects: one without the other is the factory set.
    if (!load_bank(h, kKeyEffects, g_fx, kMaxEffects, sizeof(Effect))) {
        fill_default_scenes();
        save_effects(h);
        save_scenes(h);
    } else if (!load_scenes(h)) {
        save_scenes(h);  // none: the effects are the user's
    }
    if (!load_bank(h, kKeyPalettes, g_palettes, kMaxPalettes, sizeof(Palette))) {
        fill_default_palettes();
        save_palettes(h);
    }
    if (!load_bank(h, kKeyTriggers, g_triggers, kMaxTriggers, sizeof(Trigger))) {
        fill_default_triggers();
        save_triggers(h);
    }
    sanitize_banks();

    // Control universe: absent on a first boot or an upgrade — the default is
    // disabled, so nothing changes until the user turns it on.
    if (!nvs_load_blob(h, kKeyControl, &g_control, sizeof(g_control))) {
        g_control = default_control();
        nvs_save_blob(h, kKeyControl, &g_control, sizeof(g_control));
    }
    sanitize_control(g_control);
    if (g_global.scene_fade_ms > kMaxSceneFadeMs) g_global.scene_fade_ms = kMaxSceneFadeMs;
    if (g_global.ip_fallback > kIpFallbackArtnet) g_global.ip_fallback = kIpFallbackLinkLocal;

    // FSEQ playlist: absent before it existed — empty, nothing autostarts.
    if (!nvs_load_blob(h, kKeyPlaylist, &g_playlist, sizeof(g_playlist)))
        g_playlist = FseqPlaylist{};
    sanitize_playlist(g_playlist);

    // Fixture groups: absent before they existed — none.
    if (!nvs_load_blob(h, kKeyGroups, &g_groups, sizeof(g_groups))) g_groups = GroupsConfig{};
    sanitize_groups(g_groups);

    // Fixture DMX profiles: absent before they existed — the presets (an empty
    // bank reads as the presets too, see sanitize_profiles).
    if (nvs_load_blob(h, kKeyProfiles, &g_profiles, sizeof(g_profiles)))
        migrate_profiles_format(g_profiles);  // an older record: Shutter slots are Strobe
    else
        g_profiles = ProfileBank{};
    sanitize_profiles(g_profiles);

    // Stage plan: absent before it existed — nothing placed.
    if (g_stage) {
        if (!nvs_load_blob(h, kKeyStage, g_stage, sizeof(*g_stage))) *g_stage = StageConfig{};
        sanitize_stage(*g_stage);
    }

    // MIDI map: absent before it existed — nothing mapped.
    if (!nvs_load_blob(h, kKeyMidi, &g_midi, sizeof(g_midi))) g_midi = MidiMap{};
    sanitize_midi(g_midi);
    // What the Live screen shows: the page's own until somebody changed it.
    if (!nvs_load_blob(h, kKeyLayout, &g_layout, sizeof(g_layout)) ||
        g_layout.bytes > kLiveLayoutMax)
        std::memset(&g_layout, 0, sizeof(g_layout));
    g_layout.text[g_layout.bytes] = '\0';
    nvs_commit(h);
    nvs_close(h);
    g_nvs_ok = true;
    ESP_LOGI(TAG, "loaded %u channels + global config from NVS",
             static_cast<unsigned>(kNumChannels));
}

bool is_persistence_ok() {
    return g_nvs_ok;
}

bool get_rollback(RollbackRecord& out) {
    if (!g_nvs_ok) return false;
    nvs_handle_t h;
    if (nvs_open(kNamespace, NVS_READONLY, &h) != ESP_OK) return false;
    size_t n       = sizeof(out);
    const bool got = nvs_get_blob(h, kKeyRollback, &out, &n) == ESP_OK && n == sizeof(out);
    nvs_close(h);
    if (got) {
        out.rejected_version[sizeof(out.rejected_version) - 1] = '\0';
        out.rejected_slot[sizeof(out.rejected_slot) - 1]       = '\0';
        out.running_version[sizeof(out.running_version) - 1]   = '\0';
    }
    return got;
}

bool set_rollback(const RollbackRecord& rec) {
    ScopedLock lock;
    return save_one(kKeyRollback, &rec, sizeof(rec));
}

ScopedLock::ScopedLock() {
    if (g_mux) xSemaphoreTakeRecursive(g_mux, portMAX_DELAY);
}
ScopedLock::~ScopedLock() {
    if (g_mux) xSemaphoreGiveRecursive(g_mux);
}

const GlobalConfig& get_global() {
    return g_global;
}
const ChannelConfig& get_channel(size_t i) {
    return g_channels[i];
}

bool set_global(const GlobalConfig& cfg) {
    ScopedLock lock;
    g_global = cfg;
    close_name(g_global.short_name);
    close_name(g_global.long_name);
    return save_one(kKeyGlobal, &g_global, sizeof(g_global));
}

const char* refuse_fixtures(size_t i, const ChannelConfig& c) {
    const ChannelConfig& is = get_channel(i);
    if (!led::is_line(c.protocol) || !led::is_line(is.protocol) ||
        ribbit::card_of_bar(get_line(i), 0) < 0 || same_leds(c, is))
        return nullptr;
    return "fixtures: on a RibBit line they are its bars, run Autodetect";
}

bool set_channel(size_t i, const ChannelConfig& cfg) {
    ScopedLock lock;
    if (i >= kNumChannels) return false;
    g_channels[i] = cfg;
    sanitize_channel(g_channels[i], shield_v2());
    if (led::is_line(g_channels[i].protocol)) take_bars(g_channels[i], get_line(i));
    char key[8];
    channel_key(i, key);
    return save_one(key, &g_channels[i], channel_bytes(g_channels[i]));
}

namespace {

void sha256(const uint8_t* a, size_t alen, const uint8_t* b, size_t blen, uint8_t out[32]) {
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);  // SHA-256 (not 224)
    mbedtls_sha256_update(&ctx, a, alen);
    if (blen) mbedtls_sha256_update(&ctx, b, blen);
    mbedtls_sha256_finish(&ctx, out);
    mbedtls_sha256_free(&ctx);
}

// HMAC-SHA256 (RFC 2104) over the SHA-256 already in use — no extra mbedtls
// module to enable.
void hmac_sha256(const uint8_t* key, size_t key_len, const uint8_t* msg, size_t msg_len,
                 uint8_t out[32]) {
    uint8_t k[64] = {};
    if (key_len > sizeof(k))
        sha256(key, key_len, nullptr, 0, k);
    else
        std::memcpy(k, key, key_len);
    uint8_t pad[64];
    for (size_t i = 0; i < 64; ++i)
        pad[i] = k[i] ^ 0x36;
    uint8_t inner[32];
    sha256(pad, sizeof(pad), msg, msg_len, inner);
    for (size_t i = 0; i < 64; ++i)
        pad[i] = k[i] ^ 0x5c;
    sha256(pad, sizeof(pad), inner, sizeof(inner), out);
}

void legacy_hash(const uint8_t salt[8], const char* password, uint8_t out[32]) {
    sha256(salt, 8, reinterpret_cast<const uint8_t*>(password), std::strlen(password), out);
}

void kdf_hash(const uint8_t salt[8], const char* password, uint8_t out[32]) {
    pbkdf2_sha256(reinterpret_cast<const uint8_t*>(password), std::strlen(password), salt, 8,
                  kWebAuthIterations, out);
}

bool hash_is_zero(const uint8_t hash[32]) {
    uint8_t acc = 0;
    for (int i = 0; i < 32; ++i)
        acc |= hash[i];
    return acc == 0;
}

}  // namespace

void pbkdf2_sha256(const uint8_t* password, size_t password_len, const uint8_t* salt,
                   size_t salt_len, uint32_t iterations, uint8_t out[32]) {
    // T1 = U1 ^ U2 ^ … ^ Uc, U1 = HMAC(P, S || INT(1)), Ui = HMAC(P, Ui-1).
    uint8_t block[64 + 4];
    const size_t sl = salt_len > 64 ? 64 : salt_len;
    std::memcpy(block, salt, sl);
    block[sl]     = 0;
    block[sl + 1] = 0;
    block[sl + 2] = 0;
    block[sl + 3] = 1;
    uint8_t u[32];
    hmac_sha256(password, password_len, block, sl + 4, u);
    std::memcpy(out, u, 32);
    for (uint32_t i = 1; i < iterations; ++i) {
        hmac_sha256(password, password_len, u, sizeof(u), u);
        for (size_t k = 0; k < 32; ++k)
            out[k] ^= u[k];
    }
}

bool set_web_password(const char* password) {
    ScopedLock lock;
    if (password && std::strlen(password) > kMaxWebPasswordLen) return false;
    GlobalConfig g = g_global;
    if (!password || password[0] == '\0') {
        std::memset(g.web_auth_salt, 0, sizeof(g.web_auth_salt));
        std::memset(g.web_auth_hash, 0, sizeof(g.web_auth_hash));
        g.web_auth_kdf = kWebAuthSha256;
    } else {
        esp_fill_random(g.web_auth_salt, sizeof(g.web_auth_salt));
        kdf_hash(g.web_auth_salt, password, g.web_auth_hash);
        g.web_auth_kdf = kWebAuthPbkdf2;
    }
    return set_global(g);
}

bool web_password_set() {
    return !hash_is_zero(g_global.web_auth_hash);
}

namespace {
// Basic auth re-sends the password with every request and PBKDF2 costs
// ~220 ms on the P4, so a fader would crawl. The last accepted password is
// remembered in RAM as a fast salted SHA-256, tied to the stored hash it was
// checked against (a new password, a restore or a clear drop it). A wrong
// guess never matches it and still pays the full KDF.
uint8_t g_auth_memo[32];
uint8_t g_auth_memo_for[32];  // web_auth_hash the memo was accepted under
bool g_auth_memo_valid = false;

bool same32(const uint8_t* a, const uint8_t* b) {  // constant time
    uint8_t diff = 0;
    for (int i = 0; i < 32; ++i)
        diff |= a[i] ^ b[i];
    return diff == 0;
}
}  // namespace

bool check_web_password(const char* password) {
    ScopedLock lock;
    if (!web_password_set()) return true;  // auth disabled
    if (!password || std::strlen(password) > kMaxWebPasswordLen) return false;
    const bool legacy = g_global.web_auth_kdf == kWebAuthSha256;
    uint8_t fast[32];
    legacy_hash(g_global.web_auth_salt, password, fast);
    if (!legacy && g_auth_memo_valid && same32(g_auth_memo_for, g_global.web_auth_hash) &&
        same32(g_auth_memo, fast))
        return true;
    uint8_t candidate[32];
    if (legacy)
        std::memcpy(candidate, fast, sizeof(candidate));
    else
        kdf_hash(g_global.web_auth_salt, password, candidate);
    if (!same32(candidate, g_global.web_auth_hash)) return false;
    // Right password, weak hash (set by an older firmware): store the KDF one.
    if (legacy) set_web_password(password);
    legacy_hash(g_global.web_auth_salt, password, g_auth_memo);  // salt may be new
    std::memcpy(g_auth_memo_for, g_global.web_auth_hash, sizeof(g_auth_memo_for));
    g_auth_memo_valid = true;
    return true;
}

namespace {

// Lock-free read of the banks for the render path: a config write (NVS
// included) can take tens of ms, a frame cannot wait for it. Retry while an
// edit is in flight; if a writer keeps getting in the way, wait on the lock
// (priority inheritance). `read` must be a plain copy out of the RAM images.
template <typename Read> void read_banks(Read read) {
    for (int tries = 0; tries < 64; ++tries) {
        const uint32_t before = g_bank_seq.load(std::memory_order_acquire);
        if (before & 1) continue;
        read();
        std::atomic_thread_fence(std::memory_order_acquire);
        if (g_bank_seq.load(std::memory_order_relaxed) == before) return;
    }
    ScopedLock lock;
    read();
}

}  // namespace

size_t num_effects() {
    return g_fx.count;
}

const Effect& get_effect(size_t i) {
    static const Effect kBlank{};
    return i < g_fx.count ? g_fx.effects[i] : kBlank;
}

bool copy_effect(size_t i, Effect& out) {
    bool ok = false;
    read_banks([&] {
        ok  = i < g_fx.count;
        out = ok ? g_fx.effects[i] : Effect{};
    });
    return ok;
}

bool set_effect(size_t i, const Effect& effect) {
    ScopedLock lock;
    if (i >= g_fx.count) return false;
    {
        BankEdit edit;
        g_fx.effects[i] = effect;
        sanitize_effect(g_fx.effects[i]);
    }
    return persist(kSaveEffects);
}

int add_effect(const Effect& effect) {
    ScopedLock lock;
    if (g_fx.count >= kMaxEffects) return -1;
    int idx;
    {
        BankEdit edit;
        Effect& e = g_fx.effects[g_fx.count];
        e         = effect;
        sanitize_effect(e);
        idx = g_fx.count++;
    }
    persist(kSaveEffects);
    return idx;
}

bool effect_in_use(size_t i) {
    ScopedLock lock;
    return look_uses(&ScenePart::effect, &Trigger::effect, i);
}

bool delete_effect(size_t i) {
    ScopedLock lock;
    if (i >= g_fx.count || effect_in_use(i)) return false;
    unsigned looks;
    {
        BankEdit edit;
        // An unused trigger may still name it, behind its scene: it lets go.
        looks = remap_looks(&ScenePart::effect, &Trigger::effect, 0, g_fx.count, SceneEdit::Delete,
                            i, 0);
        list_remove(g_fx.effects, g_fx.count, i);
    }
    const bool midi = remap_midi(g_midi, MidiDo::Effect, SceneEdit::Delete, i, 0);
    persist(kSaveEffects | looks | (midi ? kSaveMidi : 0));
    return true;
}

bool move_effect(size_t from, size_t to) {
    ScopedLock lock;
    if (from >= g_fx.count || to >= g_fx.count) return false;
    if (from == to) return true;
    unsigned looks;
    {
        BankEdit edit;
        list_move(g_fx.effects, from, to);
        looks = remap_looks(&ScenePart::effect, &Trigger::effect, 0, g_fx.count, SceneEdit::Move,
                            from, to);
    }
    const bool midi = remap_midi(g_midi, MidiDo::Effect, SceneEdit::Move, from, to);
    persist(kSaveEffects | looks | (midi ? kSaveMidi : 0));
    return true;
}

bool replace_effects(const Effect* effects, size_t count) {
    ScopedLock lock;
    if (count > kMaxEffects) count = kMaxEffects;
    {
        BankEdit edit;
        std::memset(&g_fx, 0, sizeof(g_fx));
        std::memcpy(g_fx.effects, effects, count * sizeof(Effect));
        g_fx.count = static_cast<uint8_t>(count);
        sanitize_list(g_fx.effects, count, kMaxEffects, sanitize_effect);
    }
    return persist(kSaveEffects);
}

size_t num_palettes() {
    return g_palettes.count;
}

const Palette& get_palette(size_t i) {
    static const Palette kBlank{};
    return i < g_palettes.count ? g_palettes.palettes[i] : kBlank;
}

bool copy_palette(size_t i, Palette& out) {
    bool ok = false;
    read_banks([&] {
        ok  = i < g_palettes.count;
        out = ok ? g_palettes.palettes[i] : Palette{};
    });
    return ok;
}

bool set_palette(size_t i, const Palette& palette) {
    ScopedLock lock;
    if (i >= g_palettes.count) return false;
    {
        BankEdit edit;
        g_palettes.palettes[i] = palette;
        sanitize_palette(g_palettes.palettes[i]);
    }
    return persist(kSavePalettes);
}

int add_palette(const Palette& palette) {
    ScopedLock lock;
    if (g_palettes.count >= kMaxPalettes) return -1;
    int idx;
    {
        BankEdit edit;
        Palette& p = g_palettes.palettes[g_palettes.count];
        p          = palette;
        sanitize_palette(p);
        idx = g_palettes.count++;
    }
    persist(kSavePalettes);
    return idx;
}

bool palette_in_use(size_t i) {
    ScopedLock lock;
    return look_uses(&ScenePart::palette, &Trigger::palette, i + 1);
}

bool delete_palette(size_t i) {
    ScopedLock lock;
    if (i >= g_palettes.count || palette_in_use(i)) return false;
    unsigned looks;
    {
        BankEdit edit;
        // An unused trigger may still name it, behind its scene: it lets go.
        looks = remap_looks(&ScenePart::palette, &Trigger::palette, 1, g_palettes.count,
                            SceneEdit::Delete, i, 0);
        list_remove(g_palettes.palettes, g_palettes.count, i);
    }
    const bool midi = remap_midi(g_midi, MidiDo::Palette, SceneEdit::Delete, i, 0);
    persist(kSavePalettes | looks | (midi ? kSaveMidi : 0));
    return true;
}

bool move_palette(size_t from, size_t to) {
    ScopedLock lock;
    if (from >= g_palettes.count || to >= g_palettes.count) return false;
    if (from == to) return true;
    unsigned looks;
    {
        BankEdit edit;
        list_move(g_palettes.palettes, from, to);
        looks = remap_looks(&ScenePart::palette, &Trigger::palette, 1, g_palettes.count,
                            SceneEdit::Move, from, to);
    }
    const bool midi = remap_midi(g_midi, MidiDo::Palette, SceneEdit::Move, from, to);
    persist(kSavePalettes | looks | (midi ? kSaveMidi : 0));
    return true;
}

bool replace_palettes(const Palette* palettes, size_t count) {
    ScopedLock lock;
    if (count > kMaxPalettes) count = kMaxPalettes;
    {
        BankEdit edit;
        std::memset(&g_palettes, 0, sizeof(g_palettes));
        std::memcpy(g_palettes.palettes, palettes, count * sizeof(Palette));
        g_palettes.count = static_cast<uint8_t>(count);
        sanitize_list(g_palettes.palettes, count, kMaxPalettes, sanitize_palette);
    }
    return persist(kSavePalettes);
}

size_t num_scenes() {
    return g_bank.count;
}

const Scene& get_scene(size_t i) {
    static const Scene kBlank{};
    return i < g_bank.count ? g_bank.scenes[i] : kBlank;
}

bool copy_scene(size_t i, Scene& out) {
    bool ok = false;
    read_banks([&] {
        ok  = i < g_bank.count;
        out = ok ? g_bank.scenes[i] : Scene{};
    });
    return ok;
}

namespace {

// Within read_banks(): the look of part `p`, with another effect or palette of
// the banks in place of its own when there is one at `bank` / `palette`.
void part_look(const ScenePart& p, int bank, int palette, Effect& effect, uint8_t* which) {
    const bool other     = bank >= kBlackEffect || (bank >= 0 && bank < g_fx.count);
    const uint8_t own_fx = p.effect == kSameEffect ? kSteadyEffect : p.effect;
    const uint8_t fx     = other ? static_cast<uint8_t>(bank) : own_fx;
    const int own        = palette == kNoPalette ? -1 : part_palette(p);
    const int colour     = palette >= 0 && palette < g_palettes.count ? palette : own;
    const bool tinted    = colour >= 0 && colour < g_palettes.count;
    effect               = fx < g_fx.count ? g_fx.effects[fx] : Effect{};
    if (fx == kSteadyEffect) {
        std::memset(effect.colors, 255, sizeof(effect.colors));
        effect.num_colors = tinted || palette == kNoPalette ? kSceneColorsMax : 1;
    }
    if (tinted && fx != kBlackEffect) apply_palette(effect, g_palettes.palettes[colour]);
    if (which) *which = fx;
}

}  // namespace

void copy_part_look(const ScenePart& part, Effect& effect, int bank, int palette, uint8_t* which) {
    read_banks([&] { part_look(part, bank, palette, effect, which); });
}

bool copy_scene_look(size_t i, size_t layer, uint8_t row, Effect& effect, ScenePart& part, int bank,
                     int palette, uint8_t* which) {
    bool ok = false;
    read_banks([&] {
        const ScenePart* p = i < g_bank.count ? scene_part_for(g_bank.scenes[i], layer, row)
                                              : nullptr;
        ok                 = p != nullptr;
        effect             = Effect{};
        part               = ok ? *p : ScenePart{};
        if (ok) part_look(part, bank, palette, effect, which);
    });
    return ok;
}

bool set_scene(size_t i, const Scene& scene) {
    ScopedLock lock;
    if (i >= g_bank.count) return false;
    {
        BankEdit edit;
        g_bank.scenes[i] = scene;
        sanitize_scene(g_bank.scenes[i]);
    }
    return persist(kSaveScenes);
}

int add_scene(const Scene& scene) {
    ScopedLock lock;
    if (g_bank.count >= kMaxScenes) return -1;
    int idx;
    {
        BankEdit edit;
        Scene& sc = g_bank.scenes[g_bank.count];
        sc        = scene;
        sanitize_scene(sc);
        idx = g_bank.count++;
    }
    persist(kSaveScenes);
    return idx;
}

bool delete_scene(size_t i) {
    ScopedLock lock;
    if (i >= g_bank.count) return false;
    {
        BankEdit edit;
        list_remove(g_bank.scenes, g_bank.count, i);
    }
    const bool refs = remap_global_scene_refs(SceneEdit::Delete, i, 0);
    const bool trig = remap_trigger_scenes(g_bank.count + 1u, SceneEdit::Delete, i, 0);
    const bool midi = remap_midi(g_midi, MidiDo::Scene, SceneEdit::Delete, i, 0);
    persist(kSaveScenes | (refs ? kSaveGlobal : 0) | (trig ? kSaveTriggers : 0) |
            (midi ? kSaveMidi : 0));
    return true;
}

bool move_scene(size_t from, size_t to) {
    ScopedLock lock;
    if (from >= g_bank.count || to >= g_bank.count) return false;
    if (from == to) return true;
    {
        BankEdit edit;
        list_move(g_bank.scenes, from, to);
    }
    const bool refs = remap_global_scene_refs(SceneEdit::Move, from, to);
    const bool trig = remap_trigger_scenes(g_bank.count, SceneEdit::Move, from, to);
    const bool midi = remap_midi(g_midi, MidiDo::Scene, SceneEdit::Move, from, to);
    persist(kSaveScenes | (refs ? kSaveGlobal : 0) | (trig ? kSaveTriggers : 0) |
            (midi ? kSaveMidi : 0));
    return true;
}

bool replace_scenes(const Scene* scenes, size_t count) {
    ScopedLock lock;
    if (count > kMaxScenes) count = kMaxScenes;
    {
        BankEdit edit;
        std::memset(&g_bank, 0, sizeof(g_bank));
        std::memcpy(g_bank.scenes, scenes, count * sizeof(Scene));
        g_bank.count = static_cast<uint8_t>(count);
        sanitize_list(g_bank.scenes, count, kMaxScenes, sanitize_scene);
    }
    return persist(kSaveScenes);
}

size_t num_triggers() {
    return g_triggers.count;
}

const Trigger& get_trigger(size_t i) {
    static const Trigger kBlank{};
    return i < g_triggers.count ? g_triggers.triggers[i] : kBlank;
}

bool copy_trigger(size_t i, Trigger& out) {
    bool ok = false;
    read_banks([&] {
        ok  = i < g_triggers.count;
        out = ok ? g_triggers.triggers[i] : Trigger{};
    });
    return ok;
}

bool set_trigger(size_t i, const Trigger& trigger) {
    ScopedLock lock;
    if (i >= g_triggers.count) return false;
    {
        BankEdit edit;
        g_triggers.triggers[i] = trigger;
        sanitize_trigger(g_triggers.triggers[i]);
    }
    return persist(kSaveTriggers);
}

int add_trigger(const Trigger& trigger) {
    ScopedLock lock;
    if (g_triggers.count >= kMaxTriggers) return -1;
    int idx;
    {
        BankEdit edit;
        Trigger& t = g_triggers.triggers[g_triggers.count];
        t          = trigger;
        sanitize_trigger(t);
        idx = g_triggers.count++;
    }
    persist(kSaveTriggers);
    return idx;
}

namespace {
// The control universe's slots and the MIDI links to a trigger, through an edit.
void follow_triggers(size_t count, SceneEdit op, size_t a, size_t b) {
    const bool midi = remap_midi(g_midi, MidiDo::Trigger, op, a, b);
    persist(kSaveTriggers | (midi ? kSaveMidi : 0));
    bool slots = false;
    for (ControlSlot& s : g_control.slots) {
        if (s.fn != static_cast<uint8_t>(CtlFn::Trigger)) continue;
        if (!remap_ref(s.index, 0, count, op, a, b)) continue;
        slots = true;
        if (s.index == 0xFF) s = ControlSlot{};  // deleted: a spare channel
    }
    if (slots) save_one(kKeyControl, &g_control, sizeof(g_control));
}
}  // namespace

bool delete_trigger(size_t i) {
    ScopedLock lock;
    if (i >= g_triggers.count) return false;
    const size_t count = g_triggers.count;
    {
        BankEdit edit;
        list_remove(g_triggers.triggers, g_triggers.count, i);
    }
    follow_triggers(count, SceneEdit::Delete, i, 0);
    return true;
}

bool move_trigger(size_t from, size_t to) {
    ScopedLock lock;
    if (from >= g_triggers.count || to >= g_triggers.count) return false;
    if (from == to) return true;
    {
        BankEdit edit;
        list_move(g_triggers.triggers, from, to);
    }
    follow_triggers(g_triggers.count, SceneEdit::Move, from, to);
    return true;
}

bool replace_triggers(const Trigger* triggers, size_t count) {
    ScopedLock lock;
    if (count > kMaxTriggers) count = kMaxTriggers;
    {
        BankEdit edit;
        std::memset(&g_triggers, 0, sizeof(g_triggers));
        std::memcpy(g_triggers.triggers, triggers, count * sizeof(Trigger));
        g_triggers.count = static_cast<uint8_t>(count);
        sanitize_list(g_triggers.triggers, count, kMaxTriggers, sanitize_trigger);
    }
    return persist(kSaveTriggers);
}

void reset_to_defaults() {
    ScopedLock lock;
    fill_ram_defaults();
    if (!g_nvs_ok) return;
    nvs_handle_t h;
    if (nvs_open(kNamespace, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_save_blob(h, kKeyGlobal, &g_global, sizeof(g_global));
    char key[8];
    for (size_t i = 0; i < kNumChannels; ++i) {
        channel_key(i, key);
        nvs_save_blob(h, key, &g_channels[i], channel_bytes(g_channels[i]));
    }
    save_effects(h);
    save_palettes(h);
    save_scenes(h);
    save_triggers(h);
    nvs_erase_key(h, kKeyLayout);
    for (size_t i = 0; i < kNumChannels; ++i) {
        line_key(i, key);
        nvs_erase_key(h, key);
    }
    nvs_save_blob(h, kKeyControl, &g_control, sizeof(g_control));
    nvs_save_blob(h, kKeyPlaylist, &g_playlist, sizeof(g_playlist));
    nvs_save_blob(h, kKeyProfiles, &g_profiles, sizeof(g_profiles));
    save_midi(h);
    nvs_commit(h);
    nvs_close(h);
    save_groups();
    if (g_stage) save_stage();
}

const ControlConfig& get_control() {
    return g_control;
}

bool set_control(const ControlConfig& cfg) {
    ScopedLock lock;
    g_control = cfg;
    sanitize_control(g_control);
    return save_one(kKeyControl, &g_control, sizeof(g_control));
}

const ProfileBank& get_profiles() {
    return g_profiles;
}

bool set_profiles(const ProfileBank& b) {
    ScopedLock lock;
    g_profiles = b;
    sanitize_profiles(g_profiles);
    return save_one(kKeyProfiles, &g_profiles, sizeof(g_profiles));
}

const GroupsConfig& get_groups() {
    return g_groups;
}

bool set_groups(const GroupsConfig& g) {
    ScopedLock lock;
    g_groups = g;
    sanitize_groups(g_groups);
    return save_groups();
}

const StageConfig& get_stage() {
    static const StageConfig kEmpty{};
    return g_stage ? *g_stage : kEmpty;
}

bool set_stage(const StageConfig& s) {
    ScopedLock lock;
    if (!g_stage) return false;
    *g_stage = s;
    sanitize_stage(*g_stage);
    return save_stage();
}

const MidiMap& get_midi() {
    return g_midi;
}

bool set_midi(const MidiMap& m) {
    ScopedLock lock;
    g_midi = m;
    sanitize_midi(g_midi);
    return persist(kSaveMidi);
}

const LiveLayout& get_live_layout() {
    return g_layout;
}

bool set_live_layout(const char* text, size_t bytes) {
    ScopedLock lock;
    if (bytes > kLiveLayoutMax) return false;
    std::memset(&g_layout, 0, sizeof(g_layout));
    std::memcpy(g_layout.text, text, bytes);
    g_layout.bytes = static_cast<uint16_t>(bytes);
    save_one(kKeyLayout, &g_layout, offsetof(LiveLayout, text) + bytes);
    return true;
}

const FseqPlaylist& get_playlist() {
    return g_playlist;
}

bool set_playlist(const FseqPlaylist& p) {
    ScopedLock lock;
    g_playlist = p;
    sanitize_playlist(g_playlist);
    return save_one(kKeyPlaylist, &g_playlist, sizeof(g_playlist));
}

}  // namespace pixfrog::config
