// The stage plan: where the strips and the fixtures hang (config::StageConfig),
// for the web UI's stage view.

#include "web_internal.h"

namespace pixfrog::web::impl {

// [[output, fixture, "shape", arg, x1, y1, x2, y2, ...], ...] — 0-based,
// fixture -1 = the LEDs of no fixture; the shapes and what `arg` means for each
// are config::StageShape's; the points in LED pitches, to a quarter. A full
// plan is ~1200 numbers: as text it is one allocation, not one a number.

static size_t put_quarters(char* p, size_t cap, int v) {
    static const char* const kFraction[4] = { "", ".25", ".5", ".75" };
    const int a                           = v < 0 ? -v : v;
    return static_cast<size_t>(
        std::snprintf(p, cap, ",%s%d%s", v < 0 ? "-" : "", a / 4, kFraction[a % 4]));
}

cJSON* build_stage_json() {
    // An item is 13..37 bytes packed and at most ~5 characters a byte as text.
    constexpr size_t kCap = config::kStageBytesMax * 5 + 64;
    char* text            = static_cast<char*>(heap_caps_malloc(kCap, MALLOC_CAP_SPIRAM));
    if (!text) return cJSON_CreateArray();
    size_t n  = 0;
    text[n++] = '[';
    {
        config::ScopedLock lock;
        const config::StageConfig& s = config::get_stage();
        config::StageItem it;
        for (size_t at = 0; (at = config::stage_read(s, at, it)) != 0;) {
            const int fixture = it.fixture == config::kStageRest ? -1 : it.fixture;
            n += static_cast<size_t>(std::snprintf(text + n, kCap - n, "%s[%u,%d,\"%s\",%u",
                                                   n > 1 ? "," : "", it.output, fixture,
                                                   config::stage_shape_id(it.shape), it.arg));
            for (size_t k = 0; k < it.count * 2u; ++k)
                n += put_quarters(text + n, kCap - n, it.points[k / 2][k % 2]);
            text[n++] = ']';
        }
    }
    std::snprintf(text + n, kCap - n, "]");
    cJSON* raw = cJSON_CreateRaw(text);
    heap_caps_free(text);
    return raw;
}

static bool parse_stage(const cJSON* j, config::StageConfig& s, const char** why) {
    if (!cJSON_IsArray(j)) {
        *why = "stage: a list of [output, fixture, shape, arg, x, y, ...]";
        return false;
    }
    for (const cJSON* ji = j->child; ji; ji = ji->next) {
        config::StageItem it{};
        const cJSON* head[4];
        const cJSON* p = cJSON_IsArray(ji) ? ji->child : nullptr;
        for (const cJSON*& h : head) {
            h = p;
            if (p) p = p->next;
        }
        size_t n = 0;  // coordinates
        for (; cJSON_IsNumber(p) && n < config::kStagePointsMax * 2; p = p->next, ++n) {
            const double q          = p->valuedouble * 4;
            it.points[n / 2][n % 2] = static_cast<int16_t>(q <= INT16_MIN   ? INT16_MIN
                                                           : q >= INT16_MAX ? INT16_MAX
                                                           : q < 0          ? q - 0.5
                                                                            : q + 0.5);
        }
        const auto in = [](const cJSON* v, int lo, int hi) {
            return cJSON_IsNumber(v) && v->valuedouble >= lo && v->valuedouble <= hi;
        };
        bool ok = !p && n % 2 == 0 && in(head[0], 0, config::kNumChannels - 1) &&
                  in(head[1], -1, config::kMaxFixtures - 1) && cJSON_IsString(head[2]) &&
                  in(head[3], 0, 255);
        if (ok) {
            it.output  = static_cast<uint8_t>(head[0]->valueint);
            it.fixture = head[1]->valueint < 0 ? config::kStageRest
                                               : static_cast<uint8_t>(head[1]->valueint);
            it.arg     = static_cast<uint8_t>(head[3]->valueint);
            it.count   = static_cast<uint8_t>(n / 2);
            while (it.shape < config::kStageShapeCount &&
                   std::strcmp(head[2]->valuestring, config::stage_shape_id(it.shape)) != 0)
                ++it.shape;
            ok = config::stage_item_valid(it);
        }
        if (!ok) {
            *why = "stage: [output 0..7, fixture -1..31, path|ring|grid, arg, 2..8 points]";
            return false;
        }
        if (!config::stage_add(s, it)) {
            *why = "stage: the plan is full, or places something twice";
            return false;
        }
    }
    return true;
}

// Shared by POST /api/stage and the restore. All or nothing, like the groups.
bool set_stage_json(const cJSON* j, const char** why) {
    auto* s = static_cast<config::StageConfig*>(
        heap_caps_calloc(1, sizeof(config::StageConfig), MALLOC_CAP_SPIRAM));
    if (!s) {
        *why = "out of memory";
        return false;
    }
    const bool ok = parse_stage(j, *s, why);
    if (ok) config::set_stage(*s);
    heap_caps_free(s);
    return ok;
}

// ── POST /api/stage ─────────────────────────────────────────────────────────
// {"stage": [...]} replaces the whole plan.
esp_err_t handle_post_stage(httpd_req_t* req) {
    if (!require_auth(req)) return ESP_OK;
    char* buf = big_body_buffer();
    if (!buf) return send_err(req, 500, "out of memory");
    if (!read_body(req, buf, kBigBodyMax - 1)) return send_err(req, 400, "body too large or empty");
    cJSON* j = cJSON_Parse(buf);
    if (!j) return send_err(req, 400, "invalid JSON");
    const char* why = nullptr;
    const bool ok   = set_stage_json(cJSON_GetObjectItemCaseSensitive(j, "stage"), &why);
    cJSON_Delete(j);
    if (!ok) return send_err(req, 400, why);
    cJSON* root = cJSON_CreateObject();
    cJSON_AddItemToObject(root, "stage", build_stage_json());
    return send_json(req, root);
}

}  // namespace pixfrog::web::impl
