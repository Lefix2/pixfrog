// /api/ribbit: the RibBit lines of the V2 shield — the cards of each, the search
// that asks those of one line who they are. Without that shield they answer 404.
// The settings of the bars are those of their fixtures: POST /api/channel/N.

#include "web_internal.h"

namespace pixfrog::web::impl {

namespace {

const char* step_id(shield::Step s) {
    static const char* const kIds[] = { "idle", "running", "done", "failed" };
    return kIds[static_cast<size_t>(s)];
}
const char* found_id(ribbit::Found f) {
    static const char* const kIds[] = { "cards", "nobody", "unread", "overflow" };
    return kIds[static_cast<size_t>(f)];
}

cJSON* card_json(const ribbit::Card& c) {
    cJSON* j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "model",
                            c.model == ribbit::kBar      ? "bar"
                            : c.model == ribbit::kSupply ? "supply"
                                                         : "other");
    char text[12];
    snprintf(text, sizeof(text), "%02x%02x%02x%02x%02x", c.serial[0], c.serial[1], c.serial[2],
             c.serial[3], c.serial[4]);
    cJSON_AddStringToObject(j, "serial", text);
    snprintf(text, sizeof(text), "%u.%u", c.fw[0], c.fw[1]);
    cJSON_AddStringToObject(j, "version", text);
    if (c.model == ribbit::kSupply) {
        cJSON_AddNumberToObject(j, "amps", c.most / 1000.0);
    } else {
        cJSON_AddNumberToObject(j, "pixels", c.pixels);
        if (ribbit::has_white(c))
            cJSON_AddStringToObject(j, "white", config::white_mode_id(ribbit::white_mode(c)));
        cJSON_AddNumberToObject(j, "watts", c.most / 10.0);
    }
    return j;
}

bool has_lines(httpd_req_t* req) {
    if (config::shield_v2()) return true;
    send_err(req, 404, "needs the V2 shield");
    return false;
}

}  // namespace

// {"search": {"step", "output", "cards"[, "found", "supplies", ...][, "why"]},
//  "simulated", "lines": [{"output", "cards": [...]}]} — one line per RibBit output.
esp_err_t handle_get_ribbit(httpd_req_t* req) {
    if (!has_lines(req)) return ESP_OK;
    const shield::Search s = shield::last_search();
    cJSON* root            = cJSON_CreateObject();
    cJSON* js              = cJSON_AddObjectToObject(root, "search");
    cJSON_AddStringToObject(js, "step", step_id(s.step));
    cJSON_AddNumberToObject(js, "output", s.output);
    cJSON_AddNumberToObject(js, "cards", s.cards);
    cJSON_AddBoolToObject(js, "setting", s.setting);
    if (s.step == shield::Step::Done && !s.setting) {
        cJSON_AddStringToObject(js, "found", found_id(s.found));
        cJSON_AddNumberToObject(js, "supplies", s.setup.supplies);
        cJSON_AddNumberToObject(js, "bars", s.setup.bars);
        cJSON_AddNumberToObject(js, "fixtures", s.setup.fixtures);
        cJSON_AddNumberToObject(js, "unset", s.setup.unset);
        cJSON_AddNumberToObject(js, "leds", s.setup.leds);
    }
    if (s.step == shield::Step::Failed) cJSON_AddStringToObject(js, "why", s.why ? s.why : "");
    cJSON_AddBoolToObject(root, "simulated", config::shield_simulated());
    cJSON* jl = cJSON_AddArrayToObject(root, "lines");
    for (size_t i = 0; i < config::kNumChannels; ++i) {
        if (!led::is_line(config::get_channel(i).protocol)) continue;
        const ribbit::Line& l = config::get_line(i);
        cJSON* line           = cJSON_CreateObject();
        cJSON_AddNumberToObject(line, "output", static_cast<double>(i));
        cJSON* cards = cJSON_AddArrayToObject(line, "cards");
        for (size_t k = 0; k < l.count; ++k)
            cJSON_AddItemToArray(cards, card_json(l.cards[k]));
        cJSON_AddItemToArray(jl, line);
    }
    return send_json(req, root);
}

namespace {

// A whole number of `j` in [lo, hi], `or_else` when it is not there; -1 when it
// is something else.
int whole(const cJSON* j, const char* key, int lo, int hi, int or_else) {
    const cJSON* v = cJSON_GetObjectItemCaseSensitive(j, key);
    if (!v) return or_else;
    return cJSON_IsNumber(v) && v->valuedouble >= lo && v->valuedouble <= hi ? v->valueint : -1;
}

}  // namespace

// {"output": 0..7}: the output must be on RibBit already. Answers at once, the
// search goes on: read /api/ribbit.
esp_err_t handle_ribbit_detect(httpd_req_t* req) {
    if (!require_auth(req) || !has_lines(req)) return ESP_OK;
    char body[64];
    const size_t n   = read_body(req, body, sizeof(body) - 1);
    body[n]          = '\0';
    cJSON* j         = cJSON_Parse(body);
    const int output = whole(j, "output", 0, config::kNumChannels - 1, -1);
    cJSON_Delete(j);
    if (output < 0) return send_err(req, 400, "output: 0..7");
    if (const char* why = shield::detect(static_cast<size_t>(output)))
        return send_err(req, 409, why);
    return send_ok(req);
}

}  // namespace pixfrog::web::impl
