// web_config.cpp — the REST API contract through the real handlers: routes,
// JSON shapes, validation, auth + CSRF gate, backup/restore, OTA, scenes,
// FSEQ, logs, core dump, peers. Real config_store/dmx_manager/sacn beneath.

#include <algorithm>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "artnet.h"
#include "cJSON.h"
#include "config_store.h"
#include "dmx_manager.h"
#include "esp_log.h"
#include "esp_system.h"
#include "fakes/fseq_fake.h"
#include "fakes/modules_fake.h"
#include "fakes/net_fake.h"
#include "harness.h"
#include "hub_election.h"
#include "osc.h"
#include "sacn.h"
#include "shim_control.h"
#include "web_config.h"
#include "ws_outbox.h"

using namespace pixfrog;
using Headers = std::map<std::string, std::string>;

namespace {

std::string b64(const std::string& in) {
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    uint32_t val = 0;
    int bits     = -6;
    for (unsigned char c : in) {
        val   = ((val << 8) + c) & 0xFFFFFF;  // only the last 3 bytes are ever read
        bits += 8;
        while (bits >= 0) {
            out.push_back(t[(val >> bits) & 0x3F]);
            bits -= 6;
        }
    }
    if (bits > -6) out.push_back(t[((val << 8) >> (bits + 8)) & 0x3F]);
    while (out.size() % 4)
        out.push_back('=');
    return out;
}

shim::HttpResponse get(const std::string& uri) {
    return shim::http_request("GET", uri);
}
shim::HttpResponse post(const std::string& uri, const std::string& body = "{}",
                        const Headers& h = {}) {
    return shim::http_request("POST", uri, body, h);
}

// Parsed JSON body, freed at the end of the full-expression's scope owner.
struct Json {
    cJSON* j;
    explicit Json(const std::string& s) : j(cJSON_Parse(s.c_str())) {}
    ~Json() { cJSON_Delete(j); }
    const cJSON* operator[](const char* k) const { return cJSON_GetObjectItemCaseSensitive(j, k); }
};

void setup() {
    static bool once = false;
    if (!once) {
        shim::nvs_wipe();
        config::init();
        dmx::init();
        web::start();
        once = true;
    }
    fake::reset_modules();
    fseq::fake::set(fseq::Status::Idle, 0);
    shim::http_recv_chunk(0);
    shim::ota_fail_validation(false);
    shim::coredump_set({});
    shim::mdns_reset();
    if (config::web_password_set()) config::set_web_password("");
}

}  // namespace

TEST(every_route_fits_the_handler_table) {
    // esp_http_server refuses handlers past max_uri_handlers and start()
    // ignores the result: an overflow would silently lose the last routes.
    EXPECT_TRUE(shim::http_running());
    EXPECT_EQ(shim::http_routes(), 52);
    EXPECT_TRUE(post("/api/loglevel", "{\"level\":\"info\"}").handled);  // the last one
}

TEST(root_page_is_gzipped_with_etag_revalidation) {
    const auto r = get("/");
    EXPECT_EQ(r.status, 200);
    EXPECT_STREQ(r.headers.at("Content-Encoding").c_str(), "gzip");
    EXPECT_TRUE(r.body.size() > 50000 && r.body.size() < 260000);
    EXPECT_EQ(static_cast<uint8_t>(r.body[0]), 0x1f);  // gzip magic
    const std::string etag = r.headers.at("ETag");
    const auto again       = shim::http_request("GET", "/", "", { { "If-None-Match", etag } });
    EXPECT_EQ(again.status, 304);
    EXPECT_EQ(again.body.size(), 0);
    EXPECT_EQ(shim::http_request("GET", "/", "", { { "If-None-Match", "\"stale\"" } }).status, 200);
    EXPECT_EQ(get("/?embed=1").status, 200);
}

// The page's drawing engine: the effects' code as WebAssembly, next to it.
TEST(the_drawing_engine_is_served_like_the_page) {
    const auto r = get("/engine.wasm");
    EXPECT_EQ(r.status, 200);
    EXPECT_STREQ(r.content_type.c_str(), "application/wasm");
    EXPECT_STREQ(r.headers.at("Content-Encoding").c_str(), "gzip");
    EXPECT_EQ(static_cast<uint8_t>(r.body[0]), 0x1f);
    const std::string etag = r.headers.at("ETag");
    EXPECT_TRUE(etag != get("/").headers.at("ETag"));
    EXPECT_EQ(shim::http_request("GET", "/engine.wasm", "", { { "If-None-Match", etag } }).status,
              304);
}

TEST(config_json_shape_and_cors) {
    const auto r = get("/api/config");
    EXPECT_EQ(r.status, 200);
    EXPECT_STREQ(r.headers.at("Access-Control-Allow-Origin").c_str(), "*");
    Json j(r.body);
    EXPECT_TRUE(cJSON_IsObject(j["global"]));
    EXPECT_EQ(cJSON_GetArraySize(j["channels"]), 8);
    EXPECT_EQ(cJSON_GetArraySize(j["scenes"]), static_cast<int>(config::num_scenes()));
    const cJSON* ch0 = cJSON_GetArrayItem(j["channels"], 0);
    for (const char* k :
         { "protocol", "pixel_count", "max_pixels", "universe_start", "gaps", "leds", "fixtures" })
        EXPECT_TRUE(cJSON_GetObjectItemCaseSensitive(ch0, k) != nullptr);
}

TEST(status_and_diag_report_the_rollback_until_acknowledged) {
    Json s(get("/api/status").body);
    EXPECT_TRUE(s["fps"] != nullptr);
    EXPECT_TRUE(s["rollback"] == nullptr);
    config::RollbackRecord r{};
    std::strcpy(r.rejected_version, "v9.9.9");
    std::strcpy(r.rejected_slot, "ota_1");
    config::set_rollback(r);
    Json s2(get("/api/status").body);
    EXPECT_TRUE(s2["rollback"] != nullptr);
    EXPECT_EQ(post("/api/rollback/ack").status, 200);
    Json s3(get("/api/status").body);
    EXPECT_TRUE(s3["rollback"] == nullptr);
    dmx::set_decode_time(800, 1500);
    dmx::set_cpu_load(0, dmx::kCpuLoadUnknown);
    dmx::set_cpu_load(1, 37);
    Json d(get("/api/diag").body);
    const cJSON* sys = d["sys"];
    EXPECT_TRUE(cJSON_GetObjectItemCaseSensitive(sys, "last_rollback") != nullptr);
    const cJSON* jr = d["render"];
    EXPECT_EQ(cJSON_GetObjectItem(jr, "decode_max_us")->valueint, 1500);
    EXPECT_TRUE(cJSON_IsNumber(cJSON_GetObjectItem(d["mem"], "dma_free")));
    EXPECT_TRUE(cJSON_IsNumber(cJSON_GetObjectItem(d["mem"], "dma_largest")));
    const cJSON* cpu = cJSON_GetObjectItem(jr, "cpu_load");
    EXPECT_TRUE(cJSON_IsNull(cJSON_GetArrayItem(cpu, 0)));  // not measured yet
    EXPECT_EQ(cJSON_GetArrayItem(cpu, 1)->valueint, 37);
    EXPECT_EQ(dmx::cpu_load_pct(250'000, 1'000'000), 75);
    EXPECT_EQ(dmx::cpu_load_pct(1'200'000, 1'000'000), 0);  // idle past the window: rounding
    EXPECT_EQ(dmx::cpu_load_pct(5, 0), dmx::kCpuLoadUnknown);
}

TEST(post_global_applies_and_validates) {
    EXPECT_EQ(post("/api/global", "{\"refresh_hz\":45,\"short_name\":\"rig-a\"}").status, 200);
    EXPECT_EQ(config::get_global().refresh_rate_hz, 45);
    EXPECT_STREQ(config::get_global().short_name, "rig-a");
    post("/api/global", "{\"refresh_hz\":200}");  // out of range: ignored
    EXPECT_EQ(config::get_global().refresh_rate_hz, 45);
    EXPECT_EQ(post("/api/global", "{not json").status, 400);
    EXPECT_EQ(post("/api/global", "").status, 400);
    post("/api/global", "{\"web_enabled\":true,\"sacn_enabled\":true}");
    EXPECT_TRUE(shim::task_created("sacn_rx"));
    post("/api/global", "{\"refresh_hz\":60,\"sacn_enabled\":false}");
}

TEST(auth_gate_and_brute_force_delay) {
    EXPECT_EQ(post("/api/global", "{\"web_password\":\"pa55\"}").status, 200);
    EXPECT_TRUE(config::web_password_set());
    const int64_t t0 = shim::now_us();
    auto denied      = post("/api/scenes/stop");
    EXPECT_EQ(denied.status, 401);
    EXPECT_TRUE(denied.headers.count("WWW-Authenticate") == 1);
    EXPECT_TRUE(shim::now_us() - t0 >= 500000);  // flat 500 ms
    EXPECT_EQ(post("/api/scenes/stop", "{}", { { "Authorization", "Basic " + b64("admin:nope") } })
                  .status,
              401);
    const Headers ok = { { "Authorization", "Basic " + b64("anyone:pa55") } };
    EXPECT_EQ(post("/api/scenes/stop", "{}", ok).status, 200);
    EXPECT_EQ(get("/api/config").status, 200);  // reads stay open…
    // …except raw RAM and the log ring, which may hold a password or show data.
    EXPECT_EQ(get("/api/logs").status, 401);
    EXPECT_EQ(get("/api/coredump").status, 401);
    EXPECT_EQ(shim::http_request("GET", "/api/logs", "", ok).status, 200);
    EXPECT_EQ(shim::http_request("GET", "/api/coredump", "", ok).status, 404);  // none stored
    EXPECT_EQ(post("/api/global", "{\"web_password\":\"\"}", ok).status, 200);
    EXPECT_FALSE(config::web_password_set());
}

TEST(longest_password_works_one_more_is_refused) {
    // Was truncated to 63 bytes before hashing while the check hashed what the
    // browser sent: a longer password locked the user out (UART recovery only).
    const std::string too_long(64, 'p');
    EXPECT_EQ(post("/api/global", "{\"web_password\":\"" + too_long + "\"}").status, 400);
    EXPECT_FALSE(config::web_password_set());
    EXPECT_FALSE(config::set_web_password(too_long.c_str()));

    const std::string longest(63, 'q');
    EXPECT_EQ(post("/api/global", "{\"web_password\":\"" + longest + "\"}").status, 200);
    EXPECT_TRUE(config::web_password_set());
    // A long user name as well: the Authorization header must still fit.
    const Headers ok = { { "Authorization",
                           "Basic " + b64(std::string(40, 'u') + ":" + longest) } };
    EXPECT_EQ(post("/api/scenes/stop", "{}", ok).status, 200);
    EXPECT_EQ(post("/api/global", "{\"web_password\":\"\"}", ok).status, 200);
}

TEST(cross_origin_writes_are_rejected) {
    const Headers foreign = { { "Origin", "http://evil.example" }, { "Host", "192.168.2.50" } };
    EXPECT_EQ(post("/api/scenes/stop", "{}", foreign).status, 403);
    const Headers same = { { "Origin", "http://192.168.2.50" }, { "Host", "192.168.2.50" } };
    EXPECT_EQ(post("/api/scenes/stop", "{}", same).status, 200);
}

TEST(post_channel_updates_and_ignores_bad_fields) {
    const std::string body =
        "{\"protocol\":\"WS2815\",\"fixtures\":[{\"first\":1,\"count\":147}],\"universe_start\":7,"
        "\"gaps\":[[1,1],[60,2]],\"gamma_x10\":999}";
    EXPECT_EQ(post("/api/channel/1", body).status, 200);
    const auto& c = config::get_channel(1);
    EXPECT_EQ(c.pixel_count, 144);  // 147 LEDs, three of them dead
    EXPECT_EQ(c.universe_start, 7);
    EXPECT_EQ(c.gaps[1].pos, 59);
    EXPECT_TRUE(c.gamma_x10 != 999 % 256);  // out of range: untouched
    EXPECT_EQ(post("/api/channel/9", "{}").status, 400);
    EXPECT_EQ(post("/api/channel/1/identify").status, 200);
    EXPECT_EQ(dmx::identify_channel(), 1);
    dmx::identify_stop();
}

// Fixtures: where each starts, its LEDs, its settings; two sharing an LED are
// refused whole, the stored list kept.
// GET /api/config lists the ranges of the saved patch that share channels.
TEST(the_patch_overlaps_are_listed_in_the_config) {
    config::ChannelConfig saved[config::kNumChannels];
    for (size_t i = 0; i < config::kNumChannels; ++i) {
        saved[i]   = config::get_channel(i);
        auto c     = saved[i];
        c.protocol = i < 2 ? led::Protocol::WS2815 : led::Protocol::Off;
        std::memset(c.gaps, 0, sizeof(c.gaps));
        config::set_one_fixture(c, 10);
        c.universe_start = 5;
        c.dmx_start      = 1;
        c.packing        = 0;
        config::set_channel(i, c);
    }
    const config::ControlConfig ctl = config::get_control();
    auto off                        = ctl;
    off.enabled                     = 0;
    config::set_control(off);
    Json cfg(get("/api/config").body);
    const cJSON* pc = cfg["patch_clashes"];
    EXPECT_EQ(cJSON_GetArraySize(pc), 1);
    const cJSON* c0 = cJSON_GetArrayItem(pc, 0);
    EXPECT_EQ(cJSON_GetObjectItem(cJSON_GetObjectItem(c0, "a"), "output")->valueint, 0);
    EXPECT_TRUE(
        std::string(cJSON_GetObjectItem(cJSON_GetObjectItem(c0, "b"), "range")->valuestring) ==
        "pixels");
    EXPECT_EQ(cJSON_GetObjectItem(cJSON_GetObjectItem(c0, "b"), "output")->valueint, 1);
    EXPECT_EQ(cJSON_GetObjectItem(c0, "universe")->valueint, 5);
    EXPECT_EQ(cJSON_GetObjectItem(c0, "address")->valueint, 1);
    EXPECT_EQ(cJSON_GetObjectItem(c0, "channels")->valueint, 30);
    // The control universe on output 2's channels: a second pair.
    auto on     = off;
    on.enabled  = 1;
    on.universe = 5;
    on.address  = 30;
    config::set_control(on);
    Json both(get("/api/config").body);
    EXPECT_EQ(cJSON_GetArraySize(both["patch_clashes"]), 3);  // with each output
    const cJSON* cc = cJSON_GetArrayItem(both["patch_clashes"], 1);
    EXPECT_TRUE(
        std::string(cJSON_GetObjectItem(cJSON_GetObjectItem(cc, "b"), "range")->valuestring) ==
        "control");
    EXPECT_EQ(cJSON_GetObjectItem(cJSON_GetObjectItem(cc, "b"), "output")->valueint, -1);
    // Output 2 moved past output 1, the desk elsewhere: nothing shared.
    config::set_control(off);
    EXPECT_EQ(post("/api/channel/1", "{\"dmx_start\":31}").status, 200);
    Json clear(get("/api/config").body);
    EXPECT_EQ(cJSON_GetArraySize(clear["patch_clashes"]), 0);
    for (size_t i = 0; i < config::kNumChannels; ++i)
        config::set_channel(i, saved[i]);
    config::set_control(ctl);
}

TEST(channel_fixtures_round_trip_and_overlaps_are_refused) {
    EXPECT_EQ(post("/api/channel/4", "{\"gaps\":[[60,1],[120,1]],"
                                     "\"fixtures\":[{\"first\":1,\"count\":59},{\"first\":61,"
                                     "\"count\":59},{\"first\":121,\"count\":59}]}")
                  .status,
              200);
    const auto& c = config::get_channel(4);
    EXPECT_EQ(config::fixture_count(c.fixtures, config::kMaxFixtures), 3u);
    EXPECT_EQ(c.fixtures[1].pos, 60);
    EXPECT_EQ(c.fixtures[1].len, 59);
    EXPECT_EQ(c.pixel_count, 3 * 59);  // the output is what they add up to
    Json cfg(get("/api/config").body);
    const cJSON* jf = cJSON_GetObjectItem(cJSON_GetArrayItem(cfg["channels"], 4), "fixtures");
    EXPECT_EQ(cJSON_GetArraySize(jf), 3);
    EXPECT_EQ(cJSON_GetObjectItem(cJSON_GetArrayItem(jf, 2), "first")->valueint, 121);
    EXPECT_EQ(cJSON_GetObjectItem(cJSON_GetArrayItem(cfg["channels"], 4), "leds")->valueint, 177);
    // Each has its settings: those that are not said are the defaults.
    EXPECT_EQ(post("/api/channel/4",
                   "{\"protocol\":\"SK6812\",\"fixtures\":[{\"first\":1,\"count\":59},"
                   "{\"first\":61,\"count\":59,\"reversed\":true,\"brightness\":128,"
                   "\"wb\":\"#ff8000\",\"grouping\":2,\"white\":\"add\",\"profile\":3},"
                   "{\"first\":121,\"count\":59}]}")
                  .status,
              200);
    const config::Fixture& set = config::get_channel(4).fixtures[1];
    EXPECT_TRUE(set.reversed);
    EXPECT_EQ(set.len, 59);
    EXPECT_EQ(set.brightness, 128);
    EXPECT_EQ(set.wb[1], 0x80);
    EXPECT_EQ(set.wb[2], 0);
    EXPECT_EQ(set.grouping, 2);
    EXPECT_EQ(set.white, config::kWhiteAdd);
    EXPECT_EQ(set.profile, 3);
    EXPECT_EQ(config::get_channel(4).fixtures[2].brightness, 255);
    EXPECT_EQ(config::get_channel(4).pixel_count, 59 + 30 + 59);
    EXPECT_TRUE(
        get("/api/config")
            .body.find("{\"first\":61,\"count\":59,\"reversed\":true,\"brightness\":128,"
                       "\"wb\":\"#ff8000\",\"grouping\":2,\"white\":\"add\",\"profile\":3}") !=
        std::string::npos);
    for (const char* bad :
         { "\"reversed\":\"x\"", "\"brightness\":256", "\"brightness\":-5", "\"wb\":\"red\"",
           "\"grouping\":0", "\"grouping\":9", "\"white\":\"w\"", "\"white\":1", "\"profile\":8",
           "\"profile\":\"x\"" }) {
        const auto r = post("/api/channel/4", std::string("{\"fixtures\":[{\"first\":1,"
                                                          "\"count\":9,") +
                                                  bad + "}]}");
        EXPECT_EQ(r.status, 400);
        EXPECT_TRUE(r.body.find("fixtures: ") != std::string::npos);
    }
    EXPECT_EQ(post("/api/channel/4", "{\"fixtures\":[{\"first\":1}]}").status, 400);
    EXPECT_EQ(post("/api/channel/4", "{\"fixtures\":[[1,59]]}").status, 400);
    EXPECT_EQ(post("/api/channel/4", "{\"protocol\":\"WS2815\"}").status, 200);
    EXPECT_TRUE(get("/api/config").body.find("\"white\":") == std::string::npos);
    const auto overlap = post(
        "/api/channel/4",
        "{\"fixtures\":[{\"first\":1,\"count\":59},{\"first\":50,\"count\":20}]}");
    EXPECT_EQ(overlap.status, 400);
    EXPECT_TRUE(overlap.body.find("fixtures 1 and 2 overlap") != std::string::npos);
    EXPECT_EQ(post("/api/channel/4", "{\"fixtures\":[{\"first\":0,\"count\":5}]}").status,
              400);  // 1-based
    EXPECT_EQ(post("/api/channel/4", "{\"fixtures\":[{\"first\":1020,\"count\":10}]}").status,
              400);                                                             // past 1024
    EXPECT_EQ(post("/api/channel/4", "{\"fixtures\":{\"a\":1}}").status, 400);  // not a list
    EXPECT_EQ(post("/api/channel/4", "{\"fixtures\":[]}").status, 400);         // one at least
    EXPECT_EQ(post("/api/channel/4", "{\"pixel_count\":60}").status, 400);      // not a setting
    EXPECT_EQ(config::fixture_count(c.fixtures, config::kMaxFixtures), 3u);     // kept
    // 32 fixtures (the most) fit one request, and a full backup restores.
    config::ChannelConfig saved[config::kNumChannels];
    for (size_t ch = 0; ch < config::kNumChannels; ++ch)
        saved[ch] = config::get_channel(ch);
    std::string many = "{\"pixel_count\":1024,\"fixtures\":[";  // as the config lists them
    for (int k = 0; k < 32; ++k)
        many += (k ? ",{\"first\":" : "{\"first\":") + std::to_string(1 + k * 32) +
                ",\"count\":31,\"reversed\":true,\"brightness\":100,\"wb\":\"#a0b0c0\","
                "\"grouping\":8,\"white\":\"substitute\",\"profile\":7}";
    many += "]}";
    for (int ch = 0; ch < 8; ++ch)
        EXPECT_EQ(post("/api/channel/" + std::to_string(ch), many).status, 200);
    const std::string backup = get("/api/backup").body;
    config::reset_to_defaults();
    EXPECT_EQ(post("/api/restore", backup).status, 200);
    EXPECT_EQ(config::fixture_count(config::get_channel(7).fixtures, config::kMaxFixtures), 32u);
    EXPECT_EQ(config::get_channel(7).fixtures[31].wb[2], 0xC0);
    for (size_t ch = 0; ch < config::kNumChannels; ++ch)
        config::set_channel(ch, saved[ch]);
}

// Fixture groups: ordered [output, fixture] lists, replaced whole, in the
// config and the backup; a malformed list is refused and the stored one kept.
TEST(fixture_groups_round_trip_and_bad_lists_are_refused) {
    const auto r = post("/api/groups",
                        "{\"groups\":[{\"name\":\"Top\",\"members\":[[0,4],[0,3],[1,0],[1,1]]},"
                        "{\"name\":\"Bar HG3\",\"members\":[[0,2],[0,2]]}]}");
    EXPECT_EQ(r.status, 200);
    const auto& g = config::get_groups();
    EXPECT_EQ(g.count, 2);
    EXPECT_STREQ(g.groups[0].name, "Top");
    EXPECT_EQ(g.groups[0].count, 4);
    EXPECT_EQ(g.groups[0].members[0].fixture, 4);  // the order is kept
    EXPECT_EQ(g.groups[1].count, 1);               // a repeated member is dropped
    Json cfg(get("/api/config").body);
    EXPECT_EQ(cJSON_GetArraySize(cfg["groups"]), 2);
    EXPECT_EQ(post("/api/groups", "{\"groups\":[{\"name\":\"X\",\"members\":[[8,0]]}]}").status,
              400);  // output 8 does not exist
    EXPECT_EQ(post("/api/groups", "{\"groups\":[{\"members\":[]}]}").status, 400);  // no name
    EXPECT_EQ(post("/api/groups", "{\"groups\":{}}").status, 400);
    EXPECT_EQ(post("/api/groups", "{oops").status, 400);
    EXPECT_EQ(config::get_groups().count, 2);  // kept
    const std::string backup = get("/api/backup").body;
    config::reset_to_defaults();
    EXPECT_EQ(config::get_groups().count, 0);
    EXPECT_EQ(post("/api/restore", backup).status, 200);
    EXPECT_EQ(config::get_groups().count, 2);
    EXPECT_EQ(post("/api/groups", "{\"groups\":[]}").status, 200);
    EXPECT_EQ(config::get_groups().count, 0);
}

// The stage plan: replaced whole, in the config and the backup; a malformed
// one is refused and the stored one kept.
TEST(stage_plan_round_trips_and_bad_plans_are_refused) {
    const std::string plan = "[[0,3,\"path\",0,-1.25,0,58.75,0.5],"
                             "[0,1,\"path\",1,0,0,10,0,10,10,0,10],"
                             "[1,0,\"ring\",1,40,20,40,12.75],"
                             "[2,0,\"grid\",136,0,30,16,30,0,38]]";
    const auto r           = post("/api/stage", "{\"stage\":" + plan + "}");
    EXPECT_EQ(r.status, 200);
    EXPECT_STREQ(r.body.c_str(), ("{\"stage\":" + plan + "}").c_str());  // the same, both ways
    EXPECT_TRUE(get("/api/config").body.find("\"stage\":" + plan) != std::string::npos);
    const std::string backup = get("/api/backup").body;

    // Rounded to a quarter of a pitch, and kept within what the store holds.
    EXPECT_STREQ(
        post("/api/stage", "{\"stage\":[[0,0,\"path\",0,0.3,-0.3,1e9,-1e9]]}").body.c_str(),
        "{\"stage\":[[0,0,\"path\",0,0.25,-0.25,8191.75,-8192]]}");
    const std::string one = get("/api/config").body;
    for (const char* bad :
         { "{}", "{\"stage\":{}}", "{\"stage\":[1]}", "{\"stage\":[[0,0,\"path\",0]]}",
           "{\"stage\":[[8,0,\"path\",0,0,0,1,1]]}", "{\"stage\":[[0,32,\"path\",0,0,0,1,1]]}",
           "{\"stage\":[[0,0,\"blob\",0,0,0,1,1]]}", "{\"stage\":[[0,0,3,0,0,0,1,1]]}",
           "{\"stage\":[[0,0,\"path\",256,0,0,1,1]]}", "{\"stage\":[[0,0,\"path\",0,0,0,1]]}",
           "{\"stage\":[[0,0,\"path\",0,0,0,1,\"1\"]]}",
           "{\"stage\":[[0,0,\"ring\",0,0,0,1,1,2,2]]}",
           "{\"stage\":[[0,0,\"grid\",0,0,0,1,1,2,2]]}",
           "{\"stage\":[[0,0,\"path\",0,0,0,1,1],[0,0,\"path\",0,0,0,2,2]]}",
           "{\"stage\":[[0,0,\"path\",0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8]]}", "{oops" }) {
        EXPECT_EQ(post("/api/stage", bad).status, 400);
    }
    EXPECT_TRUE(get("/api/config").body == one);

    // Every bar of the rig fits several times over; what does not is refused.
    std::string many = "{\"stage\":[";
    for (int o = 0; o < 8; ++o)
        for (int f = 0; f < 32; ++f)
            many += (o + f ? ",[" : "[") + std::to_string(o) + "," + std::to_string(f) +
                    ",\"path\",0,0,0,60,0]";
    EXPECT_EQ(post("/api/stage", many + "]}").status, 400);

    config::reset_to_defaults();
    EXPECT_EQ(config::get_stage().bytes, 0);
    EXPECT_EQ(post("/api/restore", backup).status, 200);
    EXPECT_TRUE(get("/api/config").body.find("\"stage\":" + plan) != std::string::npos);
    config::set_web_password("pa55");
    EXPECT_EQ(post("/api/stage", "{\"stage\":[]}").status, 401);
    config::set_web_password("");
    EXPECT_STREQ(post("/api/stage", "{\"stage\":[]}").body.c_str(), "{\"stage\":[]}");
}

// The MIDI map: one line of text a control, the same both ways, in the config
// and the backup; a line that says nothing refuses the lot.
TEST(midi_map_round_trips_and_bad_maps_are_refused) {
    const std::string map =
        "[\"note:9:36 scene:29@g2\",\"note:0:0 scene:0\",\"cc:0:7 level@all\","
        "\"cc:15:127 level@g7\",\"bend:3 level@g15\",\"apc:63 palette:62\",\"apc:115 palette:own\","
        "\"apc:116 effect:-1\",\"apc:117 effect:own@all\",\"apc:0 effect:30@g0\","
        "\"key:44 beat\",\"key:5 dark@all\",\"key:4 trigger:31\",\"key:6 wave:ramp_up\","
        "\"key:7 mode:step@g1\",\"key:8 pick@g0\",\"key:9 pick@all\",\"key:10 none\","
        "\"key:11 effect:-3\",\"key:12 reverse\",\"key:13 fade\",\"key:14 speed@g3\","
        "\"key:15 across:off\",\"key:16 across:radar@all\",\"cc:0:1 turn\",\"cc:0:2 x\","
        "\"cc:0:3 y\",\"key:17 phaser_only\",\"key:18 layer:3\",\"cc:0:4 layer_level:0\"]";
    const auto r = post("/api/midi", "{\"midi\":" + map + "}");
    EXPECT_EQ(r.status, 200);
    EXPECT_STREQ(r.body.c_str(), ("{\"midi\":" + map + "}").c_str());
    const std::string kept = get("/api/config").body;
    EXPECT_TRUE(kept.find("\"midi\":" + map) != std::string::npos);
    const std::string backup = get("/api/backup").body;

    for (const char* bad : { "1",
                             "",
                             "note",
                             "note:0:36",
                             "note:0:36 ",
                             "note:0:36  scene:1",
                             "note:0 scene:1",
                             "note:16:0 scene:1",
                             "note:0:128 scene:1",
                             "note::1 scene:1",
                             "bend:1:2 scene:1",
                             "cc:0:99999999999 scene:1",
                             "apc:1:2 beat",
                             "drum:1 beat",
                             "key:4 scene:30",
                             "key:4 scene:own",
                             "key:4 scene",
                             "key:4 scene:1x",
                             "key:4 scene:-1",
                             "key:4 level",
                             "key:4 level@",
                             "key:4 level@g16",
                             "key:4 level@g",
                             "key:4 level@all ",
                             "key:4 level@gone",
                             "key:4 level:own@all",
                             "key:4 trigger:32",
                             "key:4 trigger:1@g0",
                             "key:4 layer:4",
                             "key:4 layer_level",
                             "key:4 across",
                             "key:4 across:spiral",
                             "key:4 across:1",
                             "key:4 turn:90",
                             "key:4 beat:1",
                             "key:4 beat@g0",
                             "key:4 beats",
                             "key:4 bea",
                             "key:4 beat held",
                             "key:4 effect:-2",
                             "key:4 palette:-1" }) {
        EXPECT_EQ(
            post("/api/midi", std::string("{\"midi\":[\"key:99 beat\",\"") + bad + "\"]}").status,
            400);
    }
    for (const char* bad : { "{}", "{\"midi\":{}}", "{\"midi\":[3]}", "{\"midi\":\"key:4 beat\"}",
                             "{\"midi\":[\"key:4 beat\",\"key:4 stop\"]}", "{oops" })
        EXPECT_EQ(post("/api/midi", bad).status, 400);
    EXPECT_TRUE(get("/api/config").body == kept);

    // As many as there is room for, and not one more.
    std::string many = "{\"midi\":[\"cc:1:0 half\"";
    for (int n = 1; n < 128; ++n)
        many += ",\"cc:1:" + std::to_string(n) + " half\"";
    EXPECT_EQ(post("/api/midi", many + "]}").status, 200);
    EXPECT_EQ(post("/api/midi", many + ",\"cc:2:0 half\"]}").status, 400);
    EXPECT_EQ(config::get_midi().count, 128);

    config::reset_to_defaults();
    EXPECT_EQ(config::get_midi().count, 0);
    EXPECT_EQ(post("/api/restore", backup).status, 200);
    EXPECT_TRUE(get("/api/config").body.find("\"midi\":" + map) != std::string::npos);
    EXPECT_EQ(post("/api/restore", "{\"midi\":[\"key:4 nonsense\"]}").status, 200);
    EXPECT_EQ(config::get_midi().count, 30);  // a map that says nothing is skipped
    config::set_web_password("pa55");
    EXPECT_EQ(post("/api/midi", "{\"midi\":[]}").status, 401);
    config::set_web_password("");
    EXPECT_STREQ(post("/api/midi", "{\"midi\":[]}").body.c_str(), "{\"midi\":[]}");
}

// What the show says of a place of a layer: what has nothing of its own is left out.
const cJSON* row_of(const cJSON* show, int group, int layer = 0) {
    const cJSON* rows = cJSON_GetObjectItemCaseSensitive(show, "rows");
    for (const cJSON* r = rows ? rows->child : nullptr; r; r = r->next)
        if (cJSON_GetObjectItem(r, "group")->valueint == group &&
            cJSON_GetObjectItem(r, "layer")->valueint == layer)
            return r;
    return nullptr;
}
int scene_at(const cJSON* show, int group, int layer = 0) {
    const cJSON* r = row_of(show, group, layer);
    return r ? cJSON_GetObjectItem(r, "scene")->valueint : -1;
}
const cJSON* ridden(const cJSON* show, int group, const char* field, int layer = 0) {
    const cJSON* r = row_of(show, group, layer);
    return r ? cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItem(r, "set"), field) : nullptr;
}
int rows_of(const cJSON* show) {
    return cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(show, "rows"));
}
double at(const Json& show, const char* list, int i) {
    return cJSON_GetArrayItem(show[list], i)->valuedouble;
}

// A scene on a group: {"group": g} plays it there, the status lists it.
TEST(scene_play_on_a_group_and_the_status_lists_it) {
    post("/api/groups", "{\"groups\":[{\"name\":\"A\",\"members\":[[0,0]]}]}");
    post("/api/channel/0", "{\"protocol\":\"WS2815\",\"fixtures\":[{\"first\":1,\"count\":5}]}");
    EXPECT_EQ(post("/api/scene/0/play", "{\"group\":0}").status, 200);
    Json st(get("/api/status").body);
    EXPECT_EQ(rows_of(st["show"]), 1);
    EXPECT_EQ(scene_at(st["show"], 0), 0);
    EXPECT_EQ(post("/api/scene/0/play", "{\"group\":5}").status, 400);  // no such group
    // A part of its own for the group, next to everything's, and one on another
    // layer: started, the scene plays them all.
    EXPECT_EQ(post("/api/scene/0/stop").status, 200);
    EXPECT_EQ(post("/api/scene/0", "{\"parts\":[{\"effect\":0},"
                                   "{\"group\":0,\"effect\":1,\"palette\":2,"
                                   "\"fixture_mode\":\"chain\",\"reverse\":true},"
                                   "{\"group\":0,\"layer\":2,\"effect\":-2,\"palette\":1}],"
                                   "\"layers\":[{},{},{\"blend\":\"add\",\"level\":40}]}")
                  .status,
              200);
    const config::Scene sc           = config::get_scene(0);
    const config::ScenePart on_group = sc.parts[1];
    EXPECT_EQ(config::part_group(on_group), 0);
    EXPECT_EQ(config::part_palette(on_group), 2);
    EXPECT_TRUE(config::scene_reverse_of(on_group.fixture_mode));
    EXPECT_EQ(config::scene_mode_of(on_group.fixture_mode), config::kFixtureModeChain);
    EXPECT_EQ(config::part_layer(sc.parts[2]), 2);
    EXPECT_EQ(sc.parts[2].effect, config::kSameEffect);
    EXPECT_EQ(sc.layers[2].blend, config::kBlendAdd);
    EXPECT_EQ(sc.layers[2].dim, 153);
    Json cfg(get("/api/config").body);
    const cJSON* js = cJSON_GetArrayItem(cfg["scenes"], 0);
    const cJSON* jp = cJSON_GetArrayItem(cJSON_GetObjectItem(js, "parts"), 1);
    EXPECT_EQ(cJSON_GetObjectItem(jp, "group")->valueint, 0);
    EXPECT_EQ(cJSON_GetObjectItem(jp, "layer")->valueint, 0);
    EXPECT_EQ(cJSON_GetObjectItem(jp, "palette")->valueint, 2);
    EXPECT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(jp, "reverse")));
    EXPECT_STREQ(cJSON_GetObjectItem(jp, "fixture_mode")->valuestring, "chain");
    jp = cJSON_GetArrayItem(cJSON_GetObjectItem(js, "parts"), 0);
    EXPECT_EQ(cJSON_GetObjectItem(jp, "group")->valueint, -1);
    EXPECT_EQ(cJSON_GetObjectItem(jp, "palette")->valueint, -1);
    jp = cJSON_GetArrayItem(cJSON_GetObjectItem(js, "parts"), 2);
    EXPECT_EQ(cJSON_GetObjectItem(jp, "layer")->valueint, 2);
    EXPECT_EQ(cJSON_GetObjectItem(jp, "effect")->valueint, -2);
    const cJSON* jl = cJSON_GetObjectItem(js, "layers");
    EXPECT_EQ(cJSON_GetArraySize(jl), 3);  // to the last one it plays on
    EXPECT_STREQ(cJSON_GetObjectItem(cJSON_GetArrayItem(jl, 2), "blend")->valuestring, "add");
    EXPECT_EQ(cJSON_GetObjectItem(cJSON_GetArrayItem(jl, 2), "level")->valueint, 40);
    EXPECT_EQ(post("/api/scene/0/play").status, 200);
    Json on(get("/api/status").body);
    EXPECT_EQ(rows_of(on["show"]), 3);
    EXPECT_EQ(scene_at(on["show"], -1), 0);
    EXPECT_EQ(scene_at(on["show"], 0), 0);
    EXPECT_EQ(scene_at(on["show"], 0, 2), 0);
    EXPECT_EQ(dmx::layer(2).blend, config::kBlendAdd);
    for (const char* bad :
         { "{\"layers\":3}", "{\"layers\":[{},{},{},{},{}]}", "{\"layers\":[{\"blend\":\"melt\"}]}",
           "{\"layers\":[{\"level\":101}]}" })
        EXPECT_EQ(post("/api/scene/0", bad).status, 400);
    EXPECT_EQ(config::get_scene(0).layers[2].dim, 153);
    EXPECT_EQ(post("/api/scene/0/stop").status, 200);
    post("/api/scene/0", "{\"parts\":[{\"effect\":0}],\"layers\":[]}");
    post("/api/groups", "{\"groups\":[]}");
}

// A button's look: the fields of a part and its own, each POST a partial update.
TEST(trigger_endpoints_manage_the_list) {
    const size_t n = config::num_triggers();
    EXPECT_TRUE(n > 0);  // the box comes with a few
    Json added(post("/api/triggers/add", "{\"name\":\"Hit\",\"effect\":2,\"palette\":1}").body);
    EXPECT_EQ(added["index"]->valueint, static_cast<int>(n));
    const std::string url = "/api/trigger/" + std::to_string(n);
    EXPECT_EQ(post(url, "{\"mode\":\"once\",\"groups\":5,\"blend\":\"max\",\"level\":50,"
                        "\"strobe_hz\":12.5,\"speed\":200,\"fade_in\":20,\"fade_out\":300,"
                        "\"length\":1500,\"fixture_mode\":\"step\",\"reverse\":true,"
                        "\"across\":\"radar\",\"turn\":90}")
                  .status,
              200);
    config::Trigger t;
    EXPECT_TRUE(config::copy_trigger(n, t));
    EXPECT_STREQ(t.name, "Hit");  // a field left out keeps its value
    EXPECT_EQ(t.effect, 2);
    EXPECT_EQ(t.palette, 2);
    EXPECT_EQ(t.mode, config::kTriggerOnce);
    EXPECT_EQ(t.groups, 5u);
    EXPECT_EQ(t.blend, config::kBlendMax);
    EXPECT_EQ(t.dim, 128);
    EXPECT_EQ(t.strobe_hz10, 125);
    EXPECT_EQ(t.speed, 200);
    EXPECT_EQ(t.fade_in, 20);
    EXPECT_EQ(t.fade_out, 300);
    EXPECT_EQ(t.length, 1500);
    EXPECT_EQ(config::scene_mode_of(t.fixture_mode), config::kFixtureModeStep);
    EXPECT_TRUE(config::scene_reverse_of(t.fixture_mode));
    EXPECT_EQ(config::across_turn(t.across), 90);
    EXPECT_EQ(t.scene, 0);
    Json cfg(get("/api/config").body);
    const cJSON* j  = cJSON_GetArrayItem(cfg["triggers"], static_cast<int>(n));
    const auto said = [&](const char* key) { return cJSON_GetObjectItem(j, key); };
    EXPECT_STREQ(said("mode")->valuestring, "once");
    EXPECT_EQ(said("groups")->valueint, 5);
    EXPECT_EQ(said("scene")->valueint, -1);
    EXPECT_EQ(said("effect")->valueint, 2);
    EXPECT_EQ(said("palette")->valueint, 1);
    EXPECT_EQ(said("level")->valueint, 50);
    EXPECT_TRUE(said("strobe_hz")->valuedouble == 12.5);
    EXPECT_STREQ(said("across")->valuestring, "radar");
    EXPECT_EQ(post(url, "{\"scene\":1,\"effect\":-3}").status, 200);
    EXPECT_TRUE(config::copy_trigger(n, t));
    EXPECT_EQ(t.scene, 2);
    EXPECT_EQ(t.effect, config::kBlackEffect);

    for (const char* bad :
         { "\"mode\":\"twice\"", "\"mode\":1", "\"blend\":\"melt\"", "\"level\":101",
           "\"strobe_hz\":26", "\"speed\":256", "\"fade_in\":30001", "\"fade_out\":-1",
           "\"length\":\"long\"", "\"groups\":65536", "\"scene\":30", "\"scene\":\"Red\"",
           "\"effect\":-4", "\"effect\":31", "\"palette\":63", "\"fixture_mode\":\"spiral\"" })
        EXPECT_EQ(post(url, std::string("{\"name\":\"x\",") + bad + "}").status, 400);
    EXPECT_TRUE(config::copy_trigger(n, t));
    EXPECT_STREQ(t.name, "Hit");  // all of it or nothing
    EXPECT_EQ(post("/api/triggers/add", "{\"mode\":7}").status, 400);
    EXPECT_EQ(post("/api/triggers/add", "{nope").status, 400);
    EXPECT_EQ(config::num_triggers(), n + 1);

    // What is on a button stays on it: the MIDI map follows the list.
    post("/api/midi", "{\"midi\":[\"note:0:1 trigger:" + std::to_string(n) + "\"]}");
    EXPECT_EQ(post("/api/triggers/move", "{\"from\":" + std::to_string(n) + ",\"to\":0}").status,
              200);
    EXPECT_STREQ(config::get_trigger(0).name, "Hit");
    EXPECT_EQ(config::get_midi().links[0].arg, 0);
    const std::string backup = get("/api/backup").body;
    config::reset_to_defaults();
    EXPECT_EQ(config::num_triggers(), n);
    EXPECT_EQ(post("/api/restore", backup).status, 200);
    Json want(backup), back(get("/api/backup").body);
    EXPECT_TRUE(cJSON_Compare(want["triggers"], back["triggers"], true));
    EXPECT_EQ(post("/api/trigger/0/delete").status, 200);
    EXPECT_EQ(config::num_triggers(), n);
    EXPECT_EQ(config::get_midi().count, 0);
    EXPECT_EQ(post("/api/trigger/0/delete").status, 200);
    EXPECT_EQ(post("/api/trigger/99", "{}").status, 404);
    while (config::num_triggers() < config::kMaxTriggers)
        EXPECT_EQ(post("/api/triggers/add").status, 200);
    EXPECT_EQ(post("/api/triggers/add").status, 409);
    EXPECT_EQ(post("/api/restore", backup).status, 200);
}

// Pressed, kept and let go by /api/show, each one by its place or its name.
TEST(triggers_are_pressed_by_the_live_command) {
    post("/api/trigger/0", "{\"name\":\"Flash\",\"mode\":\"held\",\"scene\":-1,\"groups\":0}");
    post("/api/trigger/1", "{\"name\":\"Stay\",\"mode\":\"toggle\",\"scene\":-1}");
    Json down(post("/api/show", "{\"triggers\":{\"flash\":\"press\",\"1\":\"press\"}}").body);
    EXPECT_EQ(down["triggers"]->valueint, 3);
    Json up(post("/api/show", "{\"triggers\":{\"0\":\"release\",\"stay\":\"release\"}}").body);
    EXPECT_EQ(up["triggers"]->valueint, 2);  // it stays until it is pressed again
    Json off(post("/api/show", "{\"triggers\":{\"1\":\"press\"}}").body);
    EXPECT_EQ(off["triggers"]->valueint, 0);
    // Said twice, as to another box: on is on.
    for (int i = 0; i < 2; ++i)
        post("/api/show", "{\"triggers\":{\"Flash\":\"on\",\"Stay\":\"on\"}}");
    EXPECT_EQ(dmx::triggers_on(), 3u);
    shim::advance_ms(dmx::kHoldMs - 1000);
    post("/api/show", "{\"triggers\":{\"0\":\"keep\"}}");
    shim::advance_ms(dmx::kHoldMs - 1000);
    dmx::update_show_control();
    EXPECT_EQ(dmx::triggers_on(), 3u);
    for (int i = 0; i < 2; ++i)
        post("/api/show", "{\"triggers\":{\"Flash\":\"off\",\"Stay\":\"off\"}}");
    EXPECT_EQ(dmx::triggers_on(), 0u);
}

// The layout of the Live screen: kept as the page wrote it, for every page.
TEST(the_live_layout_is_kept_for_every_page) {
    Json none(get("/api/config").body);
    EXPECT_TRUE(cJSON_IsNull(none["live_layout"]));
    const std::string layout = "{\"v\":1,\"blocks\":[[\"stage\",3],[\"colors\",2]]}";
    EXPECT_EQ(post("/api/live/layout", "{\"live_layout\":" + layout + "}").status, 200);
    EXPECT_TRUE(get("/api/config").body.find("\"live_layout\":" + layout) != std::string::npos);
    const std::string backup = get("/api/backup").body;
    for (const std::string& bad : { std::string("{}"), std::string("{\"live_layout\":3}"),
                                    "{\"live_layout\":[\"" + std::string(2000, 'x') + "\"]}" })
        EXPECT_EQ(post("/api/live/layout", bad).status, 400);
    EXPECT_STREQ(config::get_live_layout().text, layout.c_str());
    EXPECT_EQ(post("/api/live/layout", "{\"live_layout\":null}").status, 200);
    EXPECT_EQ(config::get_live_layout().bytes, 0);
    EXPECT_EQ(post("/api/restore", backup).status, 200);
    EXPECT_STREQ(config::get_live_layout().text, layout.c_str());
    post("/api/live/layout", "{\"live_layout\":null}");
}

// The dashboard button: every configured output, or the outputs asked for.
TEST(speaker_test_endpoint_and_status) {
    Json s(get("/api/status").body);
    EXPECT_TRUE(cJSON_IsTrue(s["audio"]));
    EXPECT_EQ(post("/api/audio/test").status, 200);
    EXPECT_EQ(fake::modules().audio_tests, 1);
    fake::modules().audio_ready = false;  // no codec answering
    EXPECT_EQ(post("/api/audio/test").status, 409);
    Json off(get("/api/status").body);
    EXPECT_TRUE(cJSON_IsFalse(off["audio"]));
}

TEST(identify_endpoint_runs_the_configured_outputs_in_turn) {
    Json all(post("/api/identify", "").body);
    EXPECT_EQ(cJSON_GetObjectItem(all.j, "outputs")->valueint, dmx::identify_configured_outputs());
    Json some(post("/api/identify", "{\"outputs\":5}").body);
    EXPECT_EQ(cJSON_GetObjectItem(some.j, "outputs")->valueint, 5);
    EXPECT_EQ(dmx::identify_channel(), 0);
    EXPECT_EQ(post("/api/identify", "{nope").status, 400);
    dmx::identify_stop();
    // Fixtures picked on the stage plan: together, and no output in turn.
    Json picked(post("/api/identify", "{\"fixtures\":[[0,1],[2,-1],[0,3]]}").body);
    EXPECT_EQ(cJSON_GetObjectItem(picked.j, "outputs")->valueint, 5);
    EXPECT_EQ(dmx::identify_channel(), -1);
    for (const char* bad : { "[[8,0]]", "[[0,32]]", "[[0,-2]]", "[[0]]", "[0]", "3" })
        EXPECT_EQ(post("/api/identify", std::string("{\"fixtures\":") + bad + "}").status, 400);
    dmx::identify_stop();
}

TEST(fragmented_request_bodies_are_reassembled) {
    shim::http_recv_chunk(7);
    EXPECT_EQ(post("/api/channel/2", "{\"universe_start\":321,\"protocol\":\"WS2812B\"}").status,
              200);
    EXPECT_EQ(config::get_channel(2).universe_start, 321);
}

TEST(out_of_range_numbers_are_ignored_not_wrapped) {
    // Found by fuzz_web_api: the value was cast to uint32_t before the range
    // check (UB; on the RISC-V target -5 saturated to 0 and was accepted).
    const auto before = config::get_channel(1);
    post("/api/channel/1", "{\"gamma_x10\":-5,\"dmx_start\":1e40,\"universe_start\":-1}");
    const auto after = config::get_channel(1);
    EXPECT_EQ(after.gamma_x10, before.gamma_x10);
    EXPECT_EQ(after.dmx_start, before.dmx_start);
    EXPECT_EQ(after.universe_start, before.universe_start);
    const auto g = config::get_global();
    post("/api/global", "{\"refresh_hz\":-60}");
    EXPECT_EQ(config::get_global().refresh_rate_hz, g.refresh_rate_hz);
}

TEST(effect_endpoints_manage_the_bank) {
    const size_t n = config::num_effects();
    Json listed(get("/api/config").body);
    EXPECT_EQ(cJSON_GetArraySize(listed["effects"]), static_cast<int>(n));
    const cJSON* chase = cJSON_GetArrayItem(listed["effects"], 1);
    EXPECT_STREQ(cJSON_GetObjectItem(chase, "name")->valuestring, "Chase");
    EXPECT_EQ(cJSON_GetObjectItem(chase, "generator")->valueint, config::kSceneFxChase);
    EXPECT_EQ(cJSON_GetArraySize(cJSON_GetObjectItem(chase, "colors")), 2);
    EXPECT_EQ(cJSON_GetObjectItem(chase, "speed")->valueint, 30);

    Json added(post("/api/effects/add", "{\"name\":\"Web\",\"generator\":3}").body);
    EXPECT_EQ(added["index"]->valueint, static_cast<int>(n));
    EXPECT_EQ(config::get_effect(n).generator, config::kSceneFxBlobs);
    EXPECT_EQ(config::get_effect(n).colors[0][0], 255);  // white unless told otherwise
    const std::string url = "/api/effect/" + std::to_string(n);
    EXPECT_EQ(post(url, "{\"colors\":[\"#ff0000\",\"#00ff00\"],\"speed\":90,\"param\":7}").status,
              200);
    EXPECT_EQ(config::effect_num_colors(config::get_effect(n)), 2);
    EXPECT_EQ(config::get_effect(n).colors[1][1], 255);
    EXPECT_EQ(config::get_effect(n).speed, 90);
    EXPECT_EQ(config::get_effect(n).param, 7);
    // Out of range or malformed: the field keeps its value.
    post(url, "{\"generator\":99,\"speed\":300,\"colors\":[\"#ff0000\",\"nope\"]}");
    EXPECT_EQ(config::get_effect(n).generator, config::kSceneFxBlobs);
    EXPECT_EQ(config::get_effect(n).speed, 90);
    EXPECT_EQ(config::effect_num_colors(config::get_effect(n)), 2);
    post(url, "{\"colors\":[]}");
    EXPECT_EQ(config::effect_num_colors(config::get_effect(n)), 2);
    EXPECT_EQ(post(url, "{nope").status, 400);
    EXPECT_EQ(post(url, "").status, 400);
    EXPECT_EQ(post("/api/effect/99", "{}").status, 404);

    // The dimmer phaser and the invert: partial like the rest.
    EXPECT_EQ(post(url,
                   "{\"phaser\":{\"wave\":\"triangle\",\"rate\":20,\"spread\":16,\"width\":128,"
                   "\"low\":30,\"reverse\":true},\"invert\":true}")
                  .status,
              200);
    const auto& ph = config::get_effect(n);
    EXPECT_EQ(ph.ph_wave, config::kPhaserTriangle);
    EXPECT_EQ(ph.ph_rate, 20);
    EXPECT_EQ(ph.ph_spread, 16);
    EXPECT_EQ(ph.ph_width, 128);
    EXPECT_EQ(ph.ph_low, 30);
    EXPECT_EQ(ph.flags, config::kEffectPhaserReverse | config::kEffectDimmerInvert);
    EXPECT_EQ(ph.ph_attack + ph.ph_decay, 0);  // left out: hard edges
    post(url, "{\"phaser\":{\"wave\":\"pwm\",\"attack\":64,\"decay\":128}}");
    EXPECT_EQ(ph.ph_attack, 64);
    EXPECT_EQ(ph.ph_decay, 128);
    {
        Json cfg(get("/api/config").body);
        const cJSON* jp = cJSON_GetObjectItem(
            cJSON_GetArrayItem(cfg["effects"], static_cast<int>(n)), "phaser");
        EXPECT_EQ(cJSON_GetObjectItem(jp, "attack")->valueint, 64);
        EXPECT_EQ(cJSON_GetObjectItem(jp, "decay")->valueint, 128);
    }
    post(url, "{\"phaser\":{\"wave\":\"triangle\",\"attack\":0,\"decay\":0}}");
    post(url, "{\"phaser\":{\"wave\":\"wobble\",\"rate\":300,\"reverse\":1},\"invert\":\"yes\"}");
    EXPECT_EQ(ph.ph_wave, config::kPhaserTriangle);  // unknown or mistyped: kept
    EXPECT_EQ(ph.ph_rate, 20);
    EXPECT_EQ(ph.flags, config::kEffectPhaserReverse | config::kEffectDimmerInvert);
    post(url, "{\"phaser\":{\"wave\":\"none\",\"reverse\":false},\"invert\":false}");
    EXPECT_EQ(ph.ph_wave, config::kPhaserNone);
    EXPECT_EQ(ph.ph_spread, 16);  // left out: kept
    EXPECT_EQ(ph.flags, 0);
    post(url, "{\"phaser\":7}");  // not an object: ignored

    // Block / Groups / Wings.
    EXPECT_EQ(post(url, "{\"matricks\":{\"block\":3,\"groups\":4,\"wings\":2}}").status, 200);
    EXPECT_EQ(ph.block, 3);
    EXPECT_EQ(ph.groups, 4);
    EXPECT_EQ(ph.wings, 2);
    post(url, "{\"matricks\":{\"block\":300,\"wings\":0}}");  // out of range: kept
    EXPECT_EQ(ph.block, 3);
    EXPECT_EQ(ph.groups, 4);
    EXPECT_EQ(ph.wings, 0);
    post(url, "{\"matricks\":[1,2,3]}");  // not an object: ignored
    EXPECT_EQ(ph.block, 3);
    Json withph(get("/api/config").body);
    const cJSON* jph = cJSON_GetObjectItem(
        cJSON_GetArrayItem(withph["effects"], static_cast<int>(n)), "phaser");
    EXPECT_STREQ(cJSON_GetObjectItem(jph, "wave")->valuestring, "none");
    EXPECT_EQ(cJSON_GetObjectItem(jph, "spread")->valueint, 16);
    EXPECT_TRUE(cJSON_IsFalse(cJSON_GetObjectItem(jph, "reverse")));
    const cJSON* jmx = cJSON_GetObjectItem(
        cJSON_GetArrayItem(withph["effects"], static_cast<int>(n)), "matricks");
    EXPECT_EQ(cJSON_GetObjectItem(jmx, "block")->valueint, 3);
    EXPECT_EQ(cJSON_GetObjectItem(jmx, "groups")->valueint, 4);
    EXPECT_EQ(cJSON_GetObjectItem(jmx, "wings")->valueint, 0);

    // Moved to the front: every scene keeps its look.
    EXPECT_EQ(post("/api/effects/move", "{\"from\":" + std::to_string(n) + ",\"to\":0}").status,
              200);
    EXPECT_STREQ(config::get_effect(0).name, "Web");
    EXPECT_EQ(config::get_scene(0).parts[0].effect, 1);
    EXPECT_EQ(post("/api/effects/move", "{\"from\":0,\"to\":99}").status, 400);
    EXPECT_EQ(post("/api/effects/move", "{nope").status, 400);
    EXPECT_EQ(post("/api/effects/move", "").status, 400);
    EXPECT_EQ(post("/api/effect/1/delete").status, 409);  // scene 0 plays it
    EXPECT_EQ(post("/api/effect/0/delete").status, 200);
    EXPECT_EQ(config::num_effects(), n);
    EXPECT_EQ(config::get_scene(0).parts[0].effect, 0);

    EXPECT_EQ(post("/api/effects/add", "{nope").status, 400);
    std::vector<config::Effect> saved;
    for (size_t i = 0; i < n; ++i)
        saved.push_back(config::get_effect(i));
    while (config::num_effects() < config::kMaxEffects)
        EXPECT_EQ(post("/api/effects/add").status, 200);
    EXPECT_EQ(post("/api/effects/add").status, 409);  // full
    config::replace_effects(saved.data(), saved.size());
}

TEST(palette_endpoints_manage_the_bank) {
    const size_t n = config::num_palettes();
    Json added(
        post("/api/palettes/add", "{\"name\":\"Web\",\"colors\":[\"#102030\",\"#ffffff\"]}").body);
    EXPECT_EQ(added["index"]->valueint, static_cast<int>(n));
    EXPECT_EQ(config::get_palette(n).num_colors, 2);
    const std::string url = "/api/palette/" + std::to_string(n);
    EXPECT_EQ(post(url, "{\"colors\":[\"#ff8800\"]}").status, 200);
    EXPECT_EQ(config::get_palette(n).num_colors, 1);
    EXPECT_EQ(config::get_palette(n).colors[0][1], 0x88);
    EXPECT_STREQ(config::get_palette(n).name, "Web");  // left out: kept
    EXPECT_EQ(post(url, "{\"colors\":[\"nope\"]}").status, 200);
    EXPECT_EQ(config::get_palette(n).colors[0][1], 0x88);  // a bad list is ignored
    Json cfg(get("/api/config").body);
    const cJSON* jp = cJSON_GetArrayItem(cfg["palettes"], static_cast<int>(n));
    EXPECT_STREQ(cJSON_GetObjectItem(jp, "name")->valuestring, "Web");
    EXPECT_STREQ(cJSON_GetArrayItem(cJSON_GetObjectItem(jp, "colors"), 0)->valuestring, "#ff8800");

    EXPECT_EQ(post("/api/palettes/move", "{\"from\":" + std::to_string(n) + ",\"to\":0}").status,
              200);
    EXPECT_STREQ(config::get_palette(0).name, "Web");
    const config::Scene kept = config::get_scene(0);
    post("/api/scene/0", "{\"parts\":[{\"effect\":0,\"palette\":0}]}");
    EXPECT_EQ(post("/api/palette/0/delete").status, 409);  // scene 0 is in it

    // A backup carries them, and the parts that point at them.
    const std::string backup = get("/api/backup").body;
    config::reset_to_defaults();
    EXPECT_EQ(config::num_palettes(), 16);
    EXPECT_EQ(post("/api/restore", backup).status, 200);
    EXPECT_EQ(config::num_palettes(), n + 1);
    EXPECT_STREQ(config::get_palette(0).name, "Web");
    EXPECT_EQ(config::part_palette(config::get_scene(0).parts[0]), 0);

    config::set_scene(0, kept);
    EXPECT_EQ(post("/api/palette/0/delete").status, 200);
    EXPECT_EQ(config::num_palettes(), n);
    EXPECT_EQ(post("/api/palette/99/delete").status, 404);
    EXPECT_EQ(post("/api/palette/99", "{}").status, 404);
    EXPECT_EQ(post("/api/palette/0", "{nope").status, 400);
    EXPECT_EQ(post("/api/palettes/add", "{nope").status, 400);
    EXPECT_EQ(post("/api/palettes/move", "{\"from\":0,\"to\":99}").status, 400);
    std::vector<config::Palette> saved;
    for (size_t i = 0; i < n; ++i)
        saved.push_back(config::get_palette(i));
    while (config::num_palettes() < config::kMaxPalettes)
        EXPECT_EQ(post("/api/palettes/add").status, 200);
    EXPECT_EQ(post("/api/palettes/add").status, 409);  // full
    config::replace_palettes(saved.data(), saved.size());
}

TEST(scene_endpoints_manage_the_list) {
    const size_t n = config::num_scenes();
    Json added(post("/api/scenes/add", "{\"name\":\"Web\"}").body);
    EXPECT_EQ(added["index"]->valueint, static_cast<int>(n));
    EXPECT_EQ(config::scene_rows(config::get_scene(n)), 1u);  // the first effect, everywhere
    EXPECT_EQ(config::get_scene(n).parts[0].effect, 0);
    const std::string url = "/api/scene/" + std::to_string(n);
    EXPECT_EQ(post(url, "{\"parts\":[{\"effect\":2,\"fixture_mode\":\"mirror\"},"
                        "{\"group\":4,\"effect\":5}]}")
                  .status,
              200);
    EXPECT_EQ(config::get_scene(n).num_parts, 2);
    EXPECT_EQ(config::get_scene(n).parts[0].fixture_mode, config::kFixtureModeMirror);
    EXPECT_EQ(config::get_scene(n).parts[1].row, config::row_of_group(4));
    EXPECT_EQ(config::get_scene(n).parts[1].effect, 5);
    EXPECT_EQ(config::get_scene(n).parts[1].fixture_mode, config::kFixtureModeEach);  // the default
    EXPECT_STREQ(config::get_scene(n).name, "Web");  // a field left out keeps its value
    Json listed(get("/api/config").body);
    const cJSON* js = cJSON_GetArrayItem(listed["scenes"], static_cast<int>(n));
    const cJSON* jp = cJSON_GetArrayItem(cJSON_GetObjectItem(js, "parts"), 0);
    EXPECT_EQ(cJSON_GetObjectItem(jp, "group")->valueint, -1);
    EXPECT_EQ(cJSON_GetObjectItem(jp, "effect")->valueint, 2);
    EXPECT_STREQ(cJSON_GetObjectItem(jp, "fixture_mode")->valuestring, "mirror");

    // A bad part refuses the whole update: the parts are taken whole.
    for (const char* bad :
         { "{\"parts\":7}", "{\"parts\":[{\"group\":0}]}", "{\"parts\":[{\"effect\":31}]}",
           "{\"parts\":[{\"effect\":0,\"fixture_mode\":\"spiral\"}]}",
           "{\"parts\":[{\"effect\":0,\"fixture_mode\":3}]}",
           "{\"parts\":[{\"group\":16,\"effect\":0}]}", "{\"parts\":[{\"layer\":4,\"effect\":0}]}",
           "{\"parts\":[{\"group\":\"Top\",\"effect\":0}]}",
           "{\"parts\":[{\"effect\":0,\"palette\":63}]}" })
        EXPECT_EQ(post(url, bad).status, 400);
    std::string many = "{\"name\":\"x\",\"parts\":[{\"effect\":0}";
    for (int g = 0; g < 12; ++g)
        many += ",{\"group\":" + std::to_string(g) + ",\"effect\":0}";
    EXPECT_EQ(post(url, many + "]}").status, 400);  // one more than it holds
    EXPECT_EQ(config::get_scene(n).num_parts, 2);
    EXPECT_STREQ(config::get_scene(n).name, "Web");
    EXPECT_EQ(post(url, "{nope").status, 400);
    EXPECT_EQ(post("/api/scenes/add", "{nope").status, 400);
    EXPECT_EQ(post("/api/scenes/add", "{\"parts\":7}").status, 400);
    EXPECT_EQ(config::num_scenes(), n + 1);
    EXPECT_EQ(post(url, "{\"parts\":[]}").status, 200);  // plays nowhere
    EXPECT_EQ(config::get_scene(n).num_parts, 0);
    post(url, "{\"parts\":[{\"effect\":1}]}");

    EXPECT_EQ(post("/api/scenes/move", "{\"from\":" + std::to_string(n) + ",\"to\":0}").status,
              200);
    EXPECT_STREQ(config::get_scene(0).name, "Web");
    EXPECT_EQ(post("/api/scene/0/play").status, 200);
    EXPECT_EQ(dmx::active_scene(), 0);
    EXPECT_EQ(post("/api/scene/0/delete").status, 200);
    EXPECT_EQ(dmx::active_scene(), -1);
    EXPECT_EQ(post("/api/scene/99/play").status, 404);
    EXPECT_EQ(post("/api/scenes/move", "{\"from\":0,\"to\":99}").status, 400);
    EXPECT_EQ(config::num_scenes(), n);
}

// A part whose effect crosses the stage says how, and only then: the setting
// goes in and out by the same names, backups included.
TEST(scenes_cross_the_stage_through_the_api) {
    const std::string initial = get("/api/backup").body;  // put back at the end
    const auto part           = [](const Json& cfg, int k) {
        return cJSON_GetArrayItem(
            cJSON_GetObjectItem(cJSON_GetArrayItem(cfg["scenes"], 0), "parts"), k);
    };
    EXPECT_EQ(post("/api/scene/0",
                   "{\"parts\":[{\"effect\":1,\"across\":\"sweep\",\"turn\":315},"
                   "{\"group\":1,\"effect\":2,\"fixture_mode\":\"mirror\",\"across\":\"radar\","
                   "\"turn\":90,\"x\":0,\"y\":255,\"phaser_only\":true},"
                   "{\"group\":3,\"effect\":0,\"across\":\"off\",\"turn\":45,\"x\":9}]}")
                  .status,
              200);
    const config::Across& first = config::get_scene(0).parts[0].across;
    EXPECT_EQ(config::across_shape(first), config::kAcrossSweep);
    EXPECT_EQ(config::across_turn(first), 315);
    EXPECT_EQ(config::across_x(first), 128);  // left out: the middle
    EXPECT_EQ(config::across_shape(config::get_scene(0).parts[2].across), config::kAcrossOff);
    Json cfg(get("/api/config").body);
    EXPECT_STREQ(cJSON_GetObjectItem(part(cfg, 0), "across")->valuestring, "sweep");
    EXPECT_TRUE(cJSON_IsFalse(cJSON_GetObjectItem(part(cfg, 0), "phaser_only")));
    const cJSON* radar = part(cfg, 1);
    EXPECT_STREQ(cJSON_GetObjectItem(radar, "across")->valuestring, "radar");
    EXPECT_EQ(cJSON_GetObjectItem(radar, "turn")->valueint, 90);
    EXPECT_EQ(cJSON_GetObjectItem(radar, "x")->valueint, 0);
    EXPECT_EQ(cJSON_GetObjectItem(radar, "y")->valueint, 255);
    EXPECT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(radar, "phaser_only")));
    EXPECT_STREQ(cJSON_GetObjectItem(radar, "fixture_mode")->valuestring, "mirror");
    for (const char* key : { "across", "turn", "x", "y", "phaser_only" })
        EXPECT_TRUE(cJSON_GetObjectItem(part(cfg, 2), key) == nullptr);

    for (const char* bad : { "\"across\":\"spiral\"", "\"across\":1", "\"turn\":360", "\"turn\":-1",
                             "\"turn\":\"up\"", "\"x\":256", "\"y\":-1", "\"y\":\"top\"" })
        EXPECT_EQ(
            post("/api/scene/0", std::string("{\"parts\":[{\"effect\":0,") + bad + "}]}").status,
            400);
    EXPECT_EQ(config::get_scene(0).num_parts, 3);

    // Every scene the box can hold, twelve parts each, all of it said: it fits a
    // request, the backup of the box too, and comes back the same.
    std::string parts;
    for (int k = 0; k < 12; ++k)
        parts += std::string(k ? "," : "") + "{\"group\":" + std::to_string(k - 1) +
                 ",\"layer\":1,\"effect\":7,\"palette\":15,\"fixture_mode\":\"mirror\","
                 "\"reverse\":false,\"across\":\"circles\",\"turn\":" +
                 std::to_string(300 + k) + ",\"x\":200,\"y\":" + std::to_string(100 + k) +
                 ",\"phaser_only\":false}";
    parts = "{\"name\":\"Everything everywhere\",\"parts\":[" + parts + "]}";
    for (size_t i = 0; i < config::num_scenes(); ++i)
        EXPECT_EQ(post("/api/scene/" + std::to_string(i), parts).status, 200);
    while (config::num_scenes() < config::kMaxScenes)
        EXPECT_EQ(post("/api/scenes/add", parts).status, 200);
    const std::string full = get("/api/backup").body;
    Json before(full);
    config::reset_to_defaults();
    EXPECT_EQ(post("/api/restore", full).status, 200);
    EXPECT_EQ(config::num_scenes(), config::kMaxScenes);
    Json after(get("/api/backup").body);
    EXPECT_TRUE(cJSON_Compare(before["scenes"], after["scenes"], true));
    EXPECT_EQ(post("/api/restore", initial).status, 200);
}

TEST(profile_endpoints_edit_the_bank_and_export_a_fixture) {
    const std::string initial = get("/api/backup").body;  // put back at the end
    Json cfg(get("/api/config").body);
    EXPECT_EQ(cJSON_GetArraySize(cfg["profiles"]), 4);
    const cJSON* fxp = cJSON_GetArrayItem(cfg["profiles"], 2);
    EXPECT_STREQ(cJSON_GetObjectItem(fxp, "name")->valuestring, "RGB FX");
    EXPECT_EQ(cJSON_GetObjectItem(fxp, "footprint")->valueint, 6);
    EXPECT_STREQ(cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(fxp, "slots"), 3), "fn")
                     ->valuestring,
                 "bank");

    // The whole list is replaced: a preset, and a profile spelt out.
    const auto r = post("/api/profiles",
                        "{\"profiles\":[{\"preset\":\"rgb_fx\",\"name\":\"Bars\"},"
                        "{\"name\":\"Spots\",\"slots\":[{\"fn\":\"dimmer\",\"fine\":true},"
                        "{\"fn\":\"red\",\"index\":1},{\"fn\":\"none\"},{\"fn\":\"shutter\"}]}]}");
    EXPECT_EQ(r.status, 200);
    const auto& bank = config::get_profiles();
    EXPECT_EQ(bank.count, 2);
    EXPECT_STREQ(bank.profiles[0].name, "Bars");
    EXPECT_EQ(config::profile_footprint(bank.profiles[0]), 6);
    EXPECT_STREQ(bank.profiles[1].name, "Spots");
    EXPECT_EQ(config::profile_footprint(bank.profiles[1]), 5);
    EXPECT_EQ(bank.profiles[1].slots[0].arg, config::kProfileArgFine);
    EXPECT_EQ(bank.profiles[1].slots[1].arg, 1);
    Json back(r.body);
    EXPECT_EQ(cJSON_GetArraySize(back["profiles"]), 2);

    // Refused whole: the bank is kept.
    for (const char* bad :
         { "{\"profiles\":[]}", "{\"profiles\":7}", "{\"profiles\":[{\"name\":\"x\"}]}",
           "{\"profiles\":[{\"preset\":\"nope\"}]}", "{\"profiles\":[{\"slots\":[]}]}",
           "{\"profiles\":[{\"slots\":[{\"fn\":\"wobble\"}]}]}",
           "{\"profiles\":[{\"slots\":[{\"fn\":\"red\",\"index\":4}]}]}",
           "{\"profiles\":[{\"preset\":\"rgb\"},{\"preset\":\"rgb\"},{\"preset\":\"rgb\"},"
           "{\"preset\":\"rgb\"},{\"preset\":\"rgb\"},{\"preset\":\"rgb\"},{\"preset\":\"rgb\"},"
           "{\"preset\":\"rgb\"},{\"preset\":\"rgb\"}]}",
           "{nope", "" })
        EXPECT_EQ(post("/api/profiles", bad).status, 400);
    EXPECT_EQ(config::get_profiles().count, 2);

    // The Open Fixture Library export of a profile.
    const auto f = get("/api/profile/1/fixture");
    EXPECT_EQ(f.status, 200);
    EXPECT_TRUE(f.headers.at("Content-Disposition").find("pixfrog-profile-2.json") !=
                std::string::npos);
    Json ofl(f.body);
    EXPECT_STREQ(ofl["name"]->valuestring, "pixfrog Spots");
    const cJSON* mode = cJSON_GetArrayItem(ofl["modes"], 0);
    EXPECT_STREQ(cJSON_GetObjectItem(mode, "name")->valuestring, "5-channel");
    const cJSON* chs = cJSON_GetObjectItem(mode, "channels");
    EXPECT_EQ(cJSON_GetArraySize(chs), 5);
    EXPECT_STREQ(cJSON_GetArrayItem(chs, 0)->valuestring, "Dimmer");
    EXPECT_STREQ(cJSON_GetArrayItem(chs, 1)->valuestring, "Dimmer fine");
    EXPECT_STREQ(cJSON_GetArrayItem(chs, 2)->valuestring, "Red 2");
    EXPECT_TRUE(cJSON_IsNull(cJSON_GetArrayItem(chs, 3)));  // the spare channel
    EXPECT_STREQ(cJSON_GetArrayItem(chs, 4)->valuestring, "Shutter");
    // Every function exports, and every list of ranges covers 0..255 without a gap.
    EXPECT_EQ(
        post("/api/profiles",
             "{\"profiles\":[{\"name\":\"All\",\"slots\":[{\"fn\":\"dimmer\"},{\"fn\":\"red\"},"
             "{\"fn\":\"green\"},{\"fn\":\"blue\"},{\"fn\":\"white\"},{\"fn\":\"shutter\"},"
             "{\"fn\":\"bank\"},{\"fn\":\"speed\"},{\"fn\":\"param\"},{\"fn\":\"ph_wave\"},"
             "{\"fn\":\"ph_rate\"},{\"fn\":\"ph_spread\"},{\"fn\":\"ph_width\"},"
             "{\"fn\":\"ph_attack\"},{\"fn\":\"ph_decay\"},"
             "{\"fn\":\"block\"},{\"fn\":\"groups\"},{\"fn\":\"wings\"},{\"fn\":\"red\"},"
             "{\"fn\":\"strobe\"}]}]}")
            .status,
        200);
    Json all(get("/api/profile/0/fixture").body);
    int channels = 0;
    for (const cJSON* ch = all["availableChannels"]->child; ch; ch = ch->next) {
        ++channels;
        const cJSON* caps = cJSON_GetObjectItemCaseSensitive(ch, "capabilities");
        if (!caps) continue;
        int next = 0;
        for (const cJSON* cap = caps->child; cap; cap = cap->next) {
            const cJSON* rg = cJSON_GetObjectItemCaseSensitive(cap, "dmxRange");
            EXPECT_EQ(static_cast<int>(cJSON_GetArrayItem(rg, 0)->valuedouble), next);
            next = static_cast<int>(cJSON_GetArrayItem(rg, 1)->valuedouble) + 1;
        }
        EXPECT_EQ(next, 256);
    }
    EXPECT_EQ(channels, 20);
    // The pro shutter: its ladder, open by default (a desk's home lets the
    // light out); the manual strobe: its dead band.
    const cJSON* shut = cJSON_GetObjectItemCaseSensitive(all["availableChannels"], "Shutter");
    EXPECT_EQ(cJSON_GetObjectItem(shut, "defaultValue")->valueint, 32);
    const cJSON* sc = cJSON_GetObjectItem(shut, "capabilities");
    EXPECT_EQ(cJSON_GetArraySize(sc), 8);
    EXPECT_STREQ(cJSON_GetObjectItem(cJSON_GetArrayItem(sc, 0), "shutterEffect")->valuestring,
                 "Closed");
    EXPECT_STREQ(cJSON_GetObjectItem(cJSON_GetArrayItem(sc, 4), "shutterEffect")->valuestring,
                 "Pulse");
    EXPECT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetArrayItem(sc, 6), "randomTiming")));
    const cJSON* strobe = cJSON_GetObjectItemCaseSensitive(all["availableChannels"], "Strobe");
    const cJSON* sr     = cJSON_GetObjectItem(
        cJSON_GetArrayItem(cJSON_GetObjectItem(strobe, "capabilities"), 1), "dmxRange");
    EXPECT_EQ(cJSON_GetArrayItem(sr, 0)->valueint, 10);
    EXPECT_TRUE(cJSON_GetObjectItemCaseSensitive(all["availableChannels"], "Phaser attack") !=
                nullptr);
    EXPECT_TRUE(cJSON_GetObjectItemCaseSensitive(all["availableChannels"], "Red 2") != nullptr);
    const cJSON* bankch = cJSON_GetObjectItemCaseSensitive(all["availableChannels"], "Effect");
    // 0 = its own light, 1-7 = the plain colour, the effects, the rest.
    const cJSON* bcaps = cJSON_GetObjectItemCaseSensitive(bankch, "capabilities");
    EXPECT_EQ(cJSON_GetArraySize(bcaps), static_cast<int>(config::num_effects()) + 3);
    EXPECT_EQ(cJSON_GetArrayItem(cJSON_GetObjectItem(cJSON_GetArrayItem(bcaps, 1), "dmxRange"), 0)
                  ->valueint,
              1);
    EXPECT_EQ(cJSON_GetArrayItem(cJSON_GetObjectItem(cJSON_GetArrayItem(bcaps, 1), "dmxRange"), 1)
                  ->valueint,
              7);
    EXPECT_EQ(get("/api/profile/5/fixture").status, 404);
    EXPECT_EQ(get("/api/profile/0/nope").status, 404);

    // A fixture has its profile.
    EXPECT_EQ(post("/api/channel/5",
                   "{\"protocol\":\"WS2815\","
                   "\"fixtures\":[{\"first\":1,\"count\":20},{\"first\":21,\"count\":20,"
                   "\"reversed\":true},{\"first\":41,\"count\":20}]}")
                  .status,
              200);
    EXPECT_EQ(post("/api/channel/5",
                   "{\"fixtures\":[{\"first\":1,\"count\":20,\"profile\":7},{\"first\":21,"
                   "\"count\":20,\"reversed\":true,\"profile\":3},{\"first\":41,\"count\":20}]}")
                  .status,
              200);
    EXPECT_EQ(config::get_channel(5).fixtures[0].profile, 7);
    EXPECT_EQ(config::get_channel(5).fixtures[1].profile, 3);
    EXPECT_TRUE(config::get_channel(5).fixtures[1].reversed);
    EXPECT_EQ(config::get_channel(5).fixtures[2].profile, 0);
    // Backup and restore carry the bank and the fixtures' profiles.
    const std::string backup = get("/api/backup").body;
    config::reset_to_defaults();
    EXPECT_EQ(config::get_profiles().count, 4);
    EXPECT_EQ(post("/api/restore", backup).status, 200);
    EXPECT_EQ(config::get_profiles().count, 1);
    EXPECT_STREQ(config::get_profiles().profiles[0].name, "All");
    EXPECT_EQ(config::get_channel(5).fixtures[0].profile, 7);
    post("/api/restore", "{\"profiles\":[{\"preset\":\"nope\"}]}");  // a bad bank is not applied
    EXPECT_EQ(config::get_profiles().count, 1);
    post("/api/restore", initial);
}

TEST(control_mode_output_and_its_patch_sheet) {
    const std::string initial = get("/api/backup").body;
    EXPECT_EQ(post("/api/channel/6",
                   "{\"protocol\":\"WS2815\","
                   "\"pixel_map\":false,\"fixture_ctl\":true,"
                   "\"fix_universe\":40,\"fix_dmx_start\":501,"
                   "\"fixtures\":[{\"first\":1,\"count\":20},{\"first\":21,\"count\":20,"
                   "\"profile\":2},{\"first\":41,\"count\":20,\"reversed\":true,\"profile\":1}]}")
                  .status,
              200);
    EXPECT_TRUE(!config::pixel_mapped(config::get_channel(6)));
    EXPECT_TRUE(config::fixture_controlled(config::get_channel(6)));
    Json cfg(get("/api/config").body);
    const cJSON* ch = cJSON_GetArrayItem(cfg["channels"], 6);
    EXPECT_STREQ(cJSON_GetObjectItem(ch, "packing")->valuestring, "continuous");
    EXPECT_TRUE(cJSON_IsFalse(cJSON_GetObjectItem(ch, "pixel_map")));
    EXPECT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(ch, "fixture_ctl")));
    EXPECT_EQ(cJSON_GetObjectItem(ch, "fix_universe")->valueint, 40);
    EXPECT_EQ(cJSON_GetObjectItem(ch, "fix_dmx_start")->valueint, 501);
    EXPECT_EQ(cJSON_GetObjectItem(ch, "universes")->valueint, 2);
    // [universe, address, channels, profile] per fixture, in their order.
    const cJSON* patch = cJSON_GetObjectItem(ch, "patch");
    EXPECT_EQ(cJSON_GetArraySize(patch), 3);
    auto cell = [&](int row, int col) {
        return cJSON_GetArrayItem(cJSON_GetArrayItem(patch, row), col)->valueint;
    };
    EXPECT_EQ(cell(0, 0), 40);
    EXPECT_EQ(cell(0, 1), 501);
    EXPECT_EQ(cell(0, 2), 3);
    EXPECT_EQ(cell(1, 0), 40);  // 504..509
    EXPECT_EQ(cell(1, 1), 504);
    EXPECT_EQ(cell(1, 2), 6);
    EXPECT_EQ(cell(1, 3), 2);
    EXPECT_EQ(cell(2, 0), 41);  // 4 channels would pass 512: the next universe
    EXPECT_EQ(cell(2, 1), 1);
    // A pixel output has no patch sheet.
    EXPECT_TRUE(cJSON_GetObjectItem(cJSON_GetArrayItem(cfg["channels"], 0), "patch") == nullptr);

    // Auto-patch chains it; "control" is not a layout to give every output.
    EXPECT_EQ(post("/api/autopatch", "{\"base\":0,\"packing\":\"control\"}").status, 400);
    EXPECT_EQ(post("/api/autopatch", "{\"base\":0,\"compact\":true,\"packing\":\"whole\"}").status,
              200);
    EXPECT_TRUE(!config::pixel_mapped(config::get_channel(6)));
    EXPECT_TRUE(config::fixture_controlled(config::get_channel(6)));
    EXPECT_EQ(post("/api/channel/6", "{\"packing\":\"sideways\"}").status, 400);

    // Both at once: the pixels on one range, the fixtures' channels on another.
    EXPECT_EQ(post("/api/channel/6",
                   "{\"pixel_map\":true,\"fixture_ctl\":true,\"packing\":\"whole\","
                   "\"universe_start\":1,\"dmx_start\":1,"
                   "\"fix_universe\":10,\"fix_dmx_start\":101}")
                  .status,
              200);
    {
        Json mixed(get("/api/config").body);
        const cJSON* m = cJSON_GetArrayItem(mixed["channels"], 6);
        EXPECT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(m, "pixel_map")));
        EXPECT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(m, "fixture_ctl")));
        EXPECT_STREQ(cJSON_GetObjectItem(m, "packing")->valuestring, "whole");
        EXPECT_EQ(cJSON_GetObjectItem(m, "universe_start")->valueint, 1);
        EXPECT_EQ(cJSON_GetObjectItem(m, "universes")->valueint, 2);  // one of each
        const cJSON* first = cJSON_GetArrayItem(cJSON_GetObjectItem(m, "patch"), 0);
        EXPECT_EQ(cJSON_GetArrayItem(first, 0)->valueint, 10);
        EXPECT_EQ(cJSON_GetArrayItem(first, 1)->valueint, 101);
    }
    // The auto-patch lays the blocks out: pixels, then fixtures — or the
    // fixtures from a base of their own.
    EXPECT_EQ(post("/api/autopatch", "{\"base\":0,\"fix_base\":200}").status, 200);
    EXPECT_EQ(config::fix_universe(config::get_channel(6)), 200);
    EXPECT_EQ(config::fix_dmx_start(config::get_channel(6)), 1);
    EXPECT_EQ(post("/api/autopatch", "{\"base\":0,\"fix_base\":-1}").status, 200);
    EXPECT_TRUE(config::fix_universe(config::get_channel(6)) < 200);
    EXPECT_EQ(post("/api/autopatch", "{\"base\":0,\"fix_base\":40000}").status, 400);
    EXPECT_EQ(post("/api/autopatch", "{\"base\":0,\"fix_base\":\"x\"}").status, 400);
    // Neither: no universe, and no patch sheet.
    EXPECT_EQ(post("/api/channel/6", "{\"pixel_map\":false,\"fixture_ctl\":false}").status, 200);
    {
        Json off(get("/api/config").body);
        const cJSON* m = cJSON_GetArrayItem(off["channels"], 6);
        EXPECT_EQ(cJSON_GetObjectItem(m, "universes")->valueint, 0);
        EXPECT_TRUE(cJSON_GetObjectItem(m, "patch") == nullptr);
    }
    // The layout is only the layout: what reads it is the two switches' business.
    EXPECT_EQ(post("/api/channel/6", "{\"pixel_map\":false,\"fixture_ctl\":true}").status, 200);
    EXPECT_EQ(post("/api/channel/6", "{\"packing\":\"fixture\"}").status, 200);
    EXPECT_TRUE(!config::pixel_mapped(config::get_channel(6)));
    EXPECT_TRUE(config::fixture_controlled(config::get_channel(6)));
    EXPECT_EQ(config::pixel_layout(config::get_channel(6)), config::kPackPerFixture);
    EXPECT_EQ(post("/api/channel/6", "{\"packing\":\"control\"}").status, 400);
    // Out of range: ignored.
    EXPECT_EQ(post("/api/channel/6", "{\"fix_dmx_start\":0}").status, 200);
    EXPECT_EQ(config::fix_dmx_start(config::get_channel(6)), 1);
    post("/api/restore", initial);
}

// Several boxes' backups must not collide: the file is named after the box
// and the browser's date (the box has no clock).
TEST(backup_file_is_named_after_the_box_and_the_date) {
    auto name = [](const std::string& uri) { return get(uri).headers.at("Content-Disposition"); };
    post("/api/global", "{\"short_name\":\"Rack 2 / Cour\"}");
    EXPECT_STREQ(name("/api/backup?date=2026-10-01").c_str(),
                 "attachment; filename=\"pixfrog-rack-2-cour-2026-10-01.json\"");
    EXPECT_STREQ(name("/api/backup").c_str(), "attachment; filename=\"pixfrog-rack-2-cour.json\"");
    EXPECT_STREQ(name("/api/backup?date=..%2Fetc").c_str(),
                 "attachment; filename=\"pixfrog-rack-2-cour.json\"");  // not a date: dropped
    post("/api/global", "{\"short_name\":\"***\"}");
    EXPECT_STREQ(name("/api/backup?date=2026-10-01").c_str(),
                 "attachment; filename=\"pixfrog-2026-10-01.json\"");
    post("/api/global", "{\"short_name\":\"pixfrog\"}");
    EXPECT_STREQ(name("/api/backup?date=2026-10-01").c_str(),
                 "attachment; filename=\"pixfrog-2026-10-01.json\"");  // not pixfrog-pixfrog
}

// POST and restore share one parser per object: the same bounds, the same
// bools (true/false or 0/1). A field POST refuses fails the whole request;
// restore skips it and keeps the rest.
TEST(post_and_restore_parse_the_same_fields) {
    const auto before = config::get_global();
    EXPECT_EQ(post("/api/global", "{\"refresh_hz\":30,\"ip\":\"nope\"}").status, 400);
    EXPECT_EQ(config::get_global().refresh_rate_hz, before.refresh_rate_hz);  // nothing saved
    EXPECT_EQ(post("/api/channel/2",
                   "{\"fixtures\":[{\"first\":1,\"count\":33}],\"color_order\":\"XYZ\"}")
                  .status,
              400);
    EXPECT_TRUE(config::get_channel(2).pixel_count != 33);

    Json backup(get("/api/backup").body);
    cJSON* g = cJSON_GetObjectItem(backup.j, "global");
    cJSON_ReplaceItemInObject(g, "refresh_hz", cJSON_CreateNumber(30));
    cJSON_ReplaceItemInObject(g, "ip", cJSON_CreateString("nope"));
    cJSON_ReplaceItemInObject(g, "reply_unicast", cJSON_CreateNumber(1));  // 0/1 as in POST
    cJSON* c2 = cJSON_GetArrayItem(cJSON_GetObjectItem(backup.j, "channels"), 2);
    cJSON* f0 = cJSON_GetArrayItem(cJSON_GetObjectItem(c2, "fixtures"), 0);
    cJSON_ReplaceItemInObject(f0, "count", cJSON_CreateNumber(33));
    cJSON_ReplaceItemInObject(f0, "reversed", cJSON_CreateNumber(1));
    cJSON_ReplaceItemInObject(c2, "color_order", cJSON_CreateString("XYZ"));
    char* body = cJSON_PrintUnformatted(backup.j);
    EXPECT_EQ(post("/api/restore", body).status, 200);
    cJSON_free(body);
    EXPECT_EQ(config::get_global().refresh_rate_hz, 30);
    EXPECT_EQ(config::get_global().static_ip, before.static_ip);  // the bad one skipped
    EXPECT_TRUE(config::get_global().artnet_poll_reply_unicast);
    EXPECT_EQ(config::get_channel(2).pixel_count, 33);
    EXPECT_TRUE(config::get_channel(2).fixtures[0].reversed);
    post("/api/global", "{\"refresh_hz\":60,\"reply_unicast\":false}");
}

TEST(backup_then_restore_round_trips) {
    post("/api/channel/3",
         "{\"protocol\":\"APA102\",\"fixtures\":[{\"first\":1,\"count\":77}],\"gaps\":[[5,1]]}");
    post("/api/global", "{\"short_name\":\"before\"}");
    post("/api/effect/2", "{\"phaser\":{\"wave\":\"bump\",\"rate\":9,\"spread\":4,\"width\":200,"
                          "\"low\":12,\"reverse\":true},\"invert\":true,"
                          "\"matricks\":{\"block\":2,\"groups\":5,\"wings\":3}}");
    const auto backup = get("/api/backup");
    EXPECT_EQ(backup.status, 200);
    EXPECT_TRUE(backup.headers.at("Content-Disposition").find("attachment") != std::string::npos);
    const std::string snapshot = get("/api/config").body;

    config::reset_to_defaults();
    EXPECT_TRUE(get("/api/config").body != snapshot);
    EXPECT_EQ(post("/api/restore", backup.body).status, 200);
    Json a(snapshot), b(get("/api/config").body);
    EXPECT_TRUE(cJSON_Compare(a["channels"], b["channels"], true));
    EXPECT_TRUE(cJSON_Compare(a["effects"], b["effects"], true));
    EXPECT_TRUE(cJSON_Compare(a["scenes"], b["scenes"], true));
    EXPECT_EQ(config::get_effect(2).ph_wave, config::kPhaserBump);  // the phaser came back
    EXPECT_EQ(config::get_effect(2).ph_width, 200);
    EXPECT_EQ(config::get_effect(2).block, 2);
    EXPECT_EQ(config::get_effect(2).groups, 5);
    EXPECT_EQ(config::get_effect(2).wings, 3);
    EXPECT_EQ(config::get_effect(2).flags,
              config::kEffectPhaserReverse | config::kEffectDimmerInvert);
    EXPECT_STREQ(config::get_global().short_name, "before");
    EXPECT_EQ(post("/api/restore", "garbage").status, 400);

    // Every exported global field comes back, and the receivers follow.
    Json exported(backup.body);
    EXPECT_TRUE(cJSON_GetObjectItemCaseSensitive(exported["global"], "fpp_remote") != nullptr);
    std::string flipped = backup.body;
    auto swap           = [&](const char* from, const char* to) {
        const size_t at = flipped.find(from);
        EXPECT_TRUE(at != std::string::npos);
        if (at != std::string::npos) flipped.replace(at, std::strlen(from), to);
    };
    swap("\"fpp_remote\":false", "\"fpp_remote\":true");
    swap("\"lang\":0", "\"lang\":1");
    swap("\"follow_live\":false", "\"follow_live\":true");
    const int fpp_starts = ::fake::modules().fpp_starts;
    EXPECT_EQ(post("/api/restore", flipped).status, 200);
    EXPECT_TRUE(config::get_global().fpp_remote);
    EXPECT_EQ(config::get_global().language, 1);
    EXPECT_TRUE(config::get_global().follow_live);
    EXPECT_EQ(::fake::modules().fpp_starts, fpp_starts + 1);  // started now, not at reboot
    EXPECT_EQ(post("/api/restore", backup.body).status, 200);
    EXPECT_FALSE(config::get_global().fpp_remote);
    EXPECT_FALSE(::fake::modules().fpp_running);

    // A backup of a box with a V2 shield: its DMX512 port comes back disabled.
    std::string old = backup.body;
    const size_t at = old.find("\"protocol\":\"APA102\"");
    EXPECT_TRUE(at != std::string::npos);
    old.replace(at, std::strlen("\"protocol\":\"APA102\""), "\"protocol\":\"DMX512\"");
    EXPECT_EQ(post("/api/restore", old).status, 200);
    EXPECT_TRUE(config::get_channel(3).protocol == led::Protocol::Off);
    EXPECT_EQ(post("/api/channel/3", "{\"protocol\":\"DMX512\"}").status, 400);
}

// RibBit and what goes with it: nothing of it without the V2 shield.
TEST(ribbit_is_there_with_the_v2_shield_only) {
    const std::string line = "{\"protocol\":\"RibBit\",\"fixtures\":[{\"first\":1,\"count\":120}]}";
    const std::string was  = get("/api/backup").body;
    EXPECT_EQ(Json(get("/api/config").body)["shield"]->valueint, 1);
    EXPECT_EQ(get("/api/ribbit").status, 404);
    EXPECT_EQ(post("/api/ribbit/detect", "{\"output\":5}").status, 404);
    EXPECT_EQ(post("/api/ribbit/card", "{\"output\":5,\"white\":\"add\"}").status, 404);
    const auto refused = post("/api/channel/5", line);
    EXPECT_EQ(refused.status, 400);
    EXPECT_TRUE(refused.body.find("this protocol needs the V2 shield") != std::string::npos);

    config::set_shield(config::Shield::V2);
    config::init();
    EXPECT_EQ(Json(get("/api/config").body)["shield"]->valueint, 2);
    EXPECT_EQ(post("/api/channel/5", line).status, 200);
    EXPECT_TRUE(config::get_channel(5).protocol == led::Protocol::RibBit);
    EXPECT_EQ(
        post("/api/channel/6", "{\"protocol\":\"DMX512\",\"universe_start\":7,\"dmx_start\":101}")
            .status,
        200);
    EXPECT_EQ(Json(get("/api/config").body)["channels"]->type, cJSON_Array);
    EXPECT_TRUE(config::get_channel(6).protocol == led::Protocol::DMX512);
    EXPECT_EQ(config::get_channel(6).dmx_start, 101);
    EXPECT_EQ(post("/api/channel/6", "{\"protocol\":\"Off\"}").status, 200);
    EXPECT_EQ(post("/api/ribbit/detect", "{}").status, 400);
    EXPECT_EQ(post("/api/ribbit/detect", "{\"output\":8}").status, 400);
    ::fake::modules().detect_why = "a search is running";
    const auto busy              = post("/api/ribbit/detect", "{\"output\":5}");
    EXPECT_EQ(busy.status, 409);
    EXPECT_TRUE(busy.body.find("a search is running") != std::string::npos);
    ::fake::modules().detect_why = nullptr;
    EXPECT_EQ(post("/api/ribbit/detect", "{\"output\":5}").status, 200);
    EXPECT_EQ(::fake::modules().detect_output, 5);
    EXPECT_TRUE(get("/api/ribbit").body.find("\"step\":\"running\"") != std::string::npos);

    ribbit::Line l{};
    l.count    = 3;
    l.cards[0] = { ribbit::kSupply, 0, 0, 6700, 0, { 0xA0, 0, 0, 0, 1 }, { 1, 2 } };
    l.cards[1] = { ribbit::kBar, 0x14, 120, 480, config::kWhiteAdd << 6, {}, {} };
    l.cards[2] = { 9, 0, 0, 0, 0, {}, {} };
    config::set_line(5, l);
    auto& s          = ::fake::modules().search;
    s                = { shield::Step::Done, 5, 3, false, ribbit::Found::Unread, {}, nullptr };
    s.setup.supplies = 1;
    s.setup.bars     = 1;
    s.setup.leds     = 120;
    const auto r     = get("/api/ribbit");
    EXPECT_EQ(r.status, 200);
    for (const char* part :
         { "\"found\":\"unread\"", "\"supplies\":1", "\"leds\":120", "\"output\":5",
           "{\"model\":\"supply\",\"serial\":\"a000000001\",\"version\":\"1.2\",\"amps\":6.7}",
           "\"pixels\":120,\"white\":\"add\",\"watts\":48", "\"simulated\":false",
           "\"model\":\"other\"" })
        EXPECT_TRUE(r.body.find(part) != std::string::npos);
    s = { shield::Step::Failed, 5, 0, false, ribbit::Found::Nobody, {}, "no serial port" };
    EXPECT_TRUE(get("/api/ribbit").body.find("\"why\":\"no serial port\"") != std::string::npos);

    // Its fixtures are its bars: their settings, and that is all.
    EXPECT_EQ(
        post("/api/channel/5", "{\"fixtures\":[{\"first\":1,\"count\":120,\"reversed\":true}]}")
            .status,
        200);
    EXPECT_TRUE(config::get_channel(5).fixtures[0].reversed);
    const auto resized = post(
        "/api/channel/5",
        "{\"fixtures\":[{\"first\":1,\"count\":60},{\"first\":61,\"count\":60}]}");
    EXPECT_EQ(resized.status, 400);
    EXPECT_TRUE(resized.body.find("they are its bars") != std::string::npos);
    EXPECT_EQ(config::get_channel(5).pixel_count, 120);

    // Its white LED is written in it, when it does something else.
    ::fake::modules().line_job = {};
    EXPECT_EQ(::fake::modules().line_job.white, 0u);
    const auto with_white = [](const char* mode) {
        return post("/api/channel/5", std::string("{\"fixtures\":[{\"first\":1,\"count\":120,"
                                                  "\"brightness\":50,\"white\":\"") +
                                          mode + "\"}]}");
    };
    EXPECT_EQ(with_white("off").status, 200);
    EXPECT_TRUE(::fake::modules().line_job.kind == shield::Job::White);
    EXPECT_EQ(::fake::modules().line_job.output, 5);
    EXPECT_EQ(::fake::modules().line_job.mode_of(0), config::kWhiteOff);
    EXPECT_TRUE(get("/api/ribbit").body.find("\"setting\":true") != std::string::npos);
    ::fake::modules().search = {};
    EXPECT_EQ(with_white("add").status, 200);  // what it does already
    EXPECT_TRUE(::fake::modules().search.step == shield::Step::Idle);
    ::fake::modules().detect_why = "a line is being asked already";
    const auto unwritten         = with_white("off");
    EXPECT_EQ(unwritten.status, 409);
    EXPECT_TRUE(
        unwritten.body.find("saved, except the white LED of the bars: a line is being asked") !=
        std::string::npos);
    ::fake::modules().detect_why = nullptr;
    EXPECT_EQ(config::get_channel(5).fixtures[0].brightness, 50);
    EXPECT_EQ(config::get_channel(5).fixtures[0].white, config::kWhiteAdd);  // the bar's word
    EXPECT_EQ(post("/api/ribbit/card", "{}").status, 404);

    // Its backup on a box without the shield: that output comes back disabled.
    const std::string from_v2 = get("/api/backup").body;
    config::set_shield(config::Shield::V1);
    config::init();
    EXPECT_EQ(post("/api/restore", from_v2).status, 200);
    EXPECT_TRUE(config::get_channel(5).protocol == led::Protocol::Off);
    EXPECT_EQ(config::get_channel(5).pixel_count, 120);
    EXPECT_EQ(post("/api/restore", was).status, 200);
}

TEST(ota_error_paths_report_and_release_the_lock) {
    // Runs before the successful upload below, which leaves the lock taken.
    std::string img(4096, '\x5A');
    img[0] = static_cast<char>(0xE9);
    shim::fail_next(shim::Fault::OtaNoTarget);
    EXPECT_TRUE(post("/api/ota", img).body.find("no OTA partition") != std::string::npos);
    shim::fail_next(shim::Fault::OtaBegin);
    EXPECT_TRUE(post("/api/ota", img).body.find("esp_ota_begin failed") != std::string::npos);
    shim::fail_next(shim::Fault::OtaWrite);
    EXPECT_TRUE(post("/api/ota", img).body.find("flash write failed") != std::string::npos);
    shim::fail_next(shim::Fault::OtaSetBoot);
    EXPECT_TRUE(post("/api/ota", img).body.find("set boot partition failed") != std::string::npos);
    EXPECT_TRUE(post("/api/ota", std::string(8u << 20, '\xE9')).body.find("image too large") !=
                std::string::npos);  // larger than the 7 MB slot
    shim::faults_clear();
    EXPECT_FALSE(shim::ota_boot_switched());
}

TEST(ota_rejects_a_bad_image_and_boots_a_good_one) {
    const int restarts0 = shim::restarts();
    EXPECT_EQ(post("/api/ota", "").status, 400);
    auto bad = post("/api/ota", std::string(4096, '\x00'));  // no 0xE9 magic
    EXPECT_EQ(bad.status, 400);
    EXPECT_FALSE(shim::ota_boot_switched());
    // An earlier rollback, acknowledged, of the very build about to be sent.
    config::RollbackRecord rb{};
    std::strcpy(rb.rejected_version, "v1.2.3");
    std::memset(rb.rejected_sha, 0xAB, sizeof(rb.rejected_sha));
    rb.acknowledged = 1;
    config::set_rollback(rb);
    std::string img(10000, '\x5A');
    img[0] = static_cast<char>(0xE9);
    shim::http_recv_chunk(1000);  // arrives in pieces, like TCP
    auto good = post("/api/ota", img);
    EXPECT_EQ(good.status, 200);
    // The upload overwrote the rejected slot: the record no longer names that
    // image, so a rollback of this upload (same SHA) counts as a new one.
    config::RollbackRecord after{};
    EXPECT_TRUE(config::get_rollback(after));
    EXPECT_EQ(after.rejected_sha[0], 0);
    EXPECT_STREQ(after.rejected_version, "v1.2.3");
    EXPECT_TRUE(shim::ota_boot_switched());
    EXPECT_EQ(shim::ota_image().size(), img.size());
    EXPECT_EQ(shim::restarts(), restarts0 + 1);
    // Last: a successful upload restarts the device, so the handler never
    // clears its in-progress flag (esp_restart does not return on hardware).
}

TEST(fseq_endpoints_drive_the_player) {
    Json files(get("/api/fseq/files").body);
    EXPECT_EQ(cJSON_GetArraySize(files["files"]), 2);
    EXPECT_EQ(post("/api/fseq/play", "{\"filename\":\"show.fseq\"}").status, 200);
    EXPECT_STREQ(fake::modules().fseq_started.c_str(), "show.fseq");
    EXPECT_EQ(post("/api/fseq/stop").status, 200);
    EXPECT_TRUE(fake::modules().fseq_stopped);
}

TEST(logs_capture_and_level) {
    dmx::mark_global_dirty();
    dmx::handle_pending_remaps();  // logs "remap applied"
    const auto logs = get("/api/logs");
    EXPECT_EQ(logs.status, 200);
    EXPECT_TRUE(logs.body.find("remap applied") != std::string::npos);
    EXPECT_EQ(post("/api/loglevel", "{\"level\":\"warn\"}").status, 200);
    EXPECT_EQ(shim::log_level(), 2);
    EXPECT_EQ(post("/api/loglevel", "{\"level\":\"loud\"}").status, 400);
    post("/api/loglevel", "{\"level\":\"info\"}");
}

TEST(coredump_download_and_erase) {
    EXPECT_EQ(get("/api/coredump").status, 404);
    shim::coredump_set(std::vector<uint8_t>(300, 0xCD));
    const auto r = get("/api/coredump");
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.body.size(), 300);
    EXPECT_EQ(shim::http_request("DELETE", "/api/coredump").status, 200);
    EXPECT_EQ(get("/api/coredump").status, 404);
}

namespace {
// The hub task for `seconds` of fake time (one loop per second); each run
// starts the task from the top, so it browses at once.
void run_hub(int seconds) {
    shim::run_task_for("web_hub", seconds + 1, nullptr, true);
}
}  // namespace

TEST(peers_lists_self_and_pixfrog_siblings_only) {
    shim::mdns_reset();
    shim::mdns_add_peer("rig-b", 0xC0A80233, "pixfrog", "rig-b", "v1");
    shim::mdns_add_peer("printer", 0xC0A80240, "other", nullptr, nullptr);
    shim::mdns_add_peer("rig-b-again", 0xC0A80233, "pixfrog", "dup", "v1");
    shim::mdns_add_peer("me", 0xC0A80232, "pixfrog", "me", "v1");  // our address, no MAC
    run_hub(1);
    Json peers(get("/api/peers").body);
    EXPECT_EQ(cJSON_GetArraySize(peers.j), 2);  // self + rig-b
    const cJSON* self = cJSON_GetArrayItem(peers.j, 0);
    EXPECT_TRUE(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(self, "self")));
    const cJSON* sib = cJSON_GetArrayItem(peers.j, 1);
    EXPECT_STREQ(cJSON_GetObjectItemCaseSensitive(sib, "ip")->valuestring, "192.168.2.51");
}

TEST(reboot_factory_reset_autopatch) {
    const int r0 = shim::restarts();
    EXPECT_EQ(post("/api/reboot").status, 200);
    EXPECT_EQ(shim::restarts(), r0 + 1);
    EXPECT_EQ(post("/api/autopatch", "{\"base\":0}").status, 200);
    Json ap(post("/api/autopatch", "{\"base\":0,\"compact\":true,\"packing\":\"whole\"}").body);
    EXPECT_EQ(cJSON_GetObjectItem(ap.j, "pool")->valueint, 72);
    EXPECT_TRUE(cJSON_GetObjectItem(ap.j, "universes")->valueint >= 1);
    EXPECT_EQ(config::get_channel(0).packing, config::kPackWholePixels);
    EXPECT_EQ(post("/api/autopatch", "{\"base\":0,\"packing\":\"spiral\"}").status, 400);
    EXPECT_EQ(post("/api/channel/0", "{\"protocol\":\"WS2815\",\"packing\":\"fixture\"}").status,
              200);
    Json cfg(get("/api/config").body);
    const cJSON* c0 = cJSON_GetArrayItem(cfg["channels"], 0);
    EXPECT_STREQ(cJSON_GetObjectItem(c0, "packing")->valuestring, "fixture");
    EXPECT_TRUE(cJSON_GetObjectItem(c0, "universes")->valueint >= 1);
    EXPECT_EQ(post("/api/channel/0", "{\"packing\":\"zigzag\"}").status, 400);
    post("/api/autopatch", "{\"base\":0,\"packing\":\"continuous\"}");
    post("/api/channel/0", "{\"fixtures\":[{\"first\":1,\"count\":999}]}");
    const int r1  = shim::restarts();
    const auto fr = post("/api/factory-reset");
    EXPECT_EQ(fr.status, 200);
    EXPECT_TRUE(fr.body.find("\"rebooting\":true") != std::string::npos);
    EXPECT_EQ(shim::restarts(), r1 + 1);  // as the SPA announces: services follow the defaults
    EXPECT_TRUE(config::get_channel(0).pixel_count != 999);
}

// The server cannot stop itself inside a handler: it answers, then a
// short-lived task stops it. It used to keep serving until a reboot.
TEST(turning_the_web_ui_off_from_it_stops_the_server) {
    EXPECT_TRUE(shim::http_running());
    const auto on = post("/api/global", "{\"web_enabled\":true}");
    EXPECT_TRUE(on.body.find("web_stopping") == std::string::npos);
    EXPECT_FALSE(shim::task_created("web_stop"));
    const auto off = post("/api/global", "{\"web_enabled\":false}");
    EXPECT_EQ(off.status, 200);
    EXPECT_TRUE(off.body.find("\"web_stopping\":true") != std::string::npos);
    EXPECT_TRUE(shim::http_running());  // the answer went out first
    EXPECT_TRUE(shim::run_task("web_stop"));
    EXPECT_FALSE(shim::http_running());
    EXPECT_FALSE(config::get_global().web_enabled);
    web::start();  // the next cases need it
    EXPECT_TRUE(shim::http_running());
}

// Runs the push task for `ticks` of its 40 ms ticks (kept for the next cases).
void push_ticks(int ticks) {
    shim::run_task_for("web_push", ticks + 1, [] {}, true);
}

size_t frames_of(int fd, char kind) {
    size_t n = 0;
    for (const auto& f : shim::ws_frames(fd))
        n += f[0] == kind;
    return n;
}

// The SPA's live status: once a WebSocket client is on /api/ws, the push task
// sends the /api/status JSON (typed "status") to it every second, and the
// outputs' small preview five times a second.
TEST(status_is_pushed_to_websocket_clients) {
    EXPECT_EQ(shim::ws_open("/api/nope"), -1);
    const int fd = shim::ws_open("/api/ws");
    EXPECT_TRUE(fd >= 0);
    EXPECT_TRUE(shim::ws_frames(fd).empty());
    push_ticks(50);  // two seconds
    EXPECT_EQ(frames_of(fd, '{'), 2u);
    EXPECT_EQ(frames_of(fd, 'P'), 10u);
    EXPECT_EQ(shim::ws_frames(fd).size(), 12u);
    std::string status, preview;
    for (const auto& f : shim::ws_frames(fd))
        (f[0] == '{' ? status : preview) = f;
    Json j(status);
    EXPECT_STREQ(j["type"]->valuestring, "status");
    EXPECT_TRUE(cJSON_IsNumber(j["fps"]));
    EXPECT_TRUE(cJSON_IsArray(j["channels"]));
    EXPECT_TRUE(cJSON_IsObject(j["fseq"]));
    // 'P', the output count, then per output n + n RGB triplets.
    EXPECT_EQ(static_cast<size_t>(preview[1]), config::kNumChannels);
    size_t len = 2;
    for (size_t ch = 0; ch < config::kNumChannels && len < preview.size(); ++ch)
        len += 1 + static_cast<uint8_t>(preview[len]) * 3;
    EXPECT_EQ(len, preview.size());
    shim::ws_close(fd);
}

// A browser closes the WebSocket on a text that is not UTF-8: the name of the
// file that plays is as the card has it, here in code page 850.
TEST(a_live_status_is_utf8_whatever_file_plays) {
    const int fd                   = shim::ws_open("/api/ws");
    ::fake::modules().fseq_started = "\x90t\x82.fseq";
    push_ticks(26);
    std::string status;
    for (const auto& f : shim::ws_frames(fd))
        if (f[0] == '{') status = f;
    Json j(status);
    EXPECT_STREQ(cJSON_GetObjectItem(j["fseq"], "active")->valuestring, "?t?.fseq");
    ::fake::modules().fseq_started.clear();
    shim::ws_close(fd);
}

// A name longer than its field loses whole characters, wherever it is kept.
TEST(a_name_is_never_cut_within_an_accent) {
    const std::string initial = get("/api/backup").body;
    const auto named          = [](const char* path, const char* body) {
        EXPECT_EQ(post(path, body).status, 200);
    };
    // 15 characters, 17 bytes: the 15th byte is the first half of the last accent.
    named("/api/scene/0", "{\"name\":\"Forêt enchantée\"}");
    named("/api/effect/0", "{\"name\":\"Forêt enchantée\"}");
    named("/api/palette/0", "{\"name\":\"Forêt enchantée\"}");
    named("/api/groups", "{\"groups\":[{\"name\":\"Forêt enchantée\",\"members\":[[0,0]]}]}");
    named("/api/global", "{\"short_name\":\"Grand théâtre été\"}");
    Json cfg(get("/api/config").body);
    const auto first = [&](const char* list) {
        return cJSON_GetObjectItem(cJSON_GetArrayItem(cfg[list], 0), "name")->valuestring;
    };
    for (const char* list : { "scenes", "effects", "palettes", "groups" })
        EXPECT_STREQ(first(list), "Forêt enchant");
    EXPECT_STREQ(cJSON_GetObjectItem(cfg["global"], "short_name")->valuestring, "Grand théâtre ");
    post("/api/restore", initial);
}

// The stage view asks for every LED on its connection and gets them 25 times a
// second instead of the small preview; the other pages see no difference.
TEST(a_page_gets_every_led_when_it_asks) {
    const auto saved = config::get_channel(0);
    auto c           = saved;
    c.protocol       = led::Protocol::WS2815;
    config::set_one_fixture(c, 600);
    config::set_channel(0, c);
    const auto g         = config::get_global();
    auto slow            = g;
    slow.refresh_rate_hz = 30;  // 600 LEDs take 18 ms on the wire
    config::set_global(slow);
    const int stage = shim::ws_open("/api/ws"), other = shim::ws_open("/api/ws");
    EXPECT_TRUE(shim::ws_send(stage, "leds 1"));
    push_ticks(25);
    EXPECT_EQ(frames_of(stage, 'L'), 25u);
    EXPECT_EQ(frames_of(stage, 'P'), 0u);
    EXPECT_EQ(frames_of(stage, '{'), 1u);
    EXPECT_EQ(frames_of(other, 'L'), 0u);
    EXPECT_EQ(frames_of(other, 'P'), 5u);
    const std::string f = shim::ws_frames(stage).back();
    const auto u16      = [&](size_t at) {
        return static_cast<uint8_t>(f[at]) | static_cast<uint8_t>(f[at + 1]) << 8;
    };
    EXPECT_EQ(static_cast<size_t>(f[1]), config::kNumChannels);
    EXPECT_EQ(u16(2), 600);  // the strip's LEDs
    EXPECT_EQ(u16(4), 512);  // the samples: a long strip is shrunk
    size_t len = 2;
    for (size_t ch = 0; ch < config::kNumChannels && len + 4 <= f.size(); ++ch)
        len += 4 + static_cast<size_t>(u16(len + 2)) * 3;
    EXPECT_EQ(len, f.size());

    // Done with them; anything else a page says is ignored.
    EXPECT_TRUE(shim::ws_send(stage, "leds 0"));
    EXPECT_TRUE(shim::ws_send(stage, "hello"));
    EXPECT_TRUE(shim::ws_send(stage, ""));
    EXPECT_TRUE(shim::ws_send(stage, "leds 1", false));  // not a text frame
    push_ticks(5);
    EXPECT_EQ(frames_of(stage, 'L'), 25u);
    EXPECT_EQ(frames_of(stage, 'P'), 1u);
    // A page that leaves without a word stops the stream too.
    EXPECT_TRUE(shim::ws_send(stage, "leds 1"));
    shim::ws_close(stage);
    push_ticks(5);
    EXPECT_EQ(frames_of(other, 'L'), 0u);
    EXPECT_EQ(frames_of(other, 'P'), 7u);
    // One that sends more than a command is cut off.
    EXPECT_TRUE(shim::ws_send(other, std::string(500, 'x')));
    EXPECT_FALSE(shim::ws_is_open(other));
    config::set_channel(0, saved);
    config::set_global(g);
}

// A tab in the background stops reading for seconds: it misses frames, the
// others do not, and it goes on from a whole frame when it reads again.
TEST(a_websocket_client_that_pauses_holds_nobody) {
    const int good = shim::ws_open("/api/ws"), slow = shim::ws_open("/api/ws");
    EXPECT_TRUE(shim::ws_send(slow, "leds 1"));
    shim::ws_room(slow, 20);  // within the first frame
    push_ticks(25);
    shim::advance_ms(4000);
    push_ticks(25);
    EXPECT_TRUE(shim::ws_is_open(slow));
    EXPECT_TRUE(shim::ws_frames(slow).empty());
    EXPECT_EQ(shim::ws_frames(good).size(), 12u);  // 10 previews + 2 statuses
    shim::ws_room(slow, SIZE_MAX);
    push_ticks(5);
    const auto f = shim::ws_frames(slow);
    EXPECT_TRUE(f.size() >= 5);
    for (const auto& x : f)
        EXPECT_TRUE(x[0] == 'L' || x[0] == '{');
    EXPECT_EQ(f[0].size(), f[1].size());  // the frame it left in the middle is whole
    shim::ws_close(good);
    shim::ws_close(slow);
}

// One that is not coming back is closed, and so is one whose connection is over.
TEST(a_websocket_client_that_reads_no_more_is_closed) {
    const int good = shim::ws_open("/api/ws"), dead = shim::ws_open("/api/ws");
    shim::ws_room(dead, 0);
    push_ticks(5);
    EXPECT_TRUE(shim::ws_is_open(dead));
    shim::advance_ms(10'000);
    push_ticks(5);
    EXPECT_FALSE(shim::ws_is_open(dead));
    EXPECT_TRUE(shim::ws_is_open(good));
    push_ticks(25);
    EXPECT_EQ(shim::ws_frames(good).size(), 8u);  // 7 previews + a status
    shim::ws_close(good);
}

TEST(the_outbox_of_a_client_keeps_the_order_and_its_bounds) {
    static web::Outbox box;
    std::string got;
    int room        = 0;  // what the socket takes, -1 when the connection is over
    const auto sock = [&](const char* p, size_t n) {
        const int took = room < 0 ? -1 : std::min(room, static_cast<int>(n));
        if (took > 0) got.append(p, static_cast<size_t>(took)), room -= took;
        return took;
    };
    room = 3;
    EXPECT_TRUE(box.put("abcdef", 6, 0, sock));
    EXPECT_TRUE(box.pending());
    EXPECT_TRUE(box.put("ghi", 3, 100, sock));  // a pong: after the frame
    EXPECT_STREQ(got.c_str(), "abc");
    room = 1;
    EXPECT_TRUE(box.flush(9000, sock));
    EXPECT_FALSE(box.stuck(18'999));  // it took something at 9 s
    EXPECT_TRUE(box.stuck(19'000));
    room = 100;
    EXPECT_TRUE(box.put("jk", 2, 19'000, sock));
    EXPECT_STREQ(got.c_str(), "abcdefghijk");
    EXPECT_FALSE(box.pending());
    EXPECT_FALSE(box.stuck(99'000));
    room = 0;
    const std::string full(web::Outbox::kBytes, 'x');
    EXPECT_TRUE(box.put(full.data(), full.size(), 0, sock));
    EXPECT_FALSE(box.put("y", 1, 0, sock));  // no room left
    room = -1;
    EXPECT_FALSE(box.flush(0, sock));
    EXPECT_FALSE(box.put("z", 1, 0, sock));
}

// ... and while the httpd task is busy, at most two frames wait for it: the
// rest are not built at all, and the push picks up when the task is back.
TEST(the_websocket_backlog_is_bounded) {
    const int fd = shim::ws_open("/api/ws");
    shim::http_hold_work(true);
    push_ticks(250);  // ten seconds
    EXPECT_EQ(shim::http_pending_work(), 2u);
    EXPECT_TRUE(shim::ws_frames(fd).empty());
    shim::http_hold_work(false);  // the task is back: the two held frames go out
    EXPECT_EQ(shim::ws_frames(fd).size(), 2u);
    push_ticks(25);
    EXPECT_EQ(shim::ws_frames(fd).size(), 8u);  // and the push runs again: 5 previews, a status
    shim::ws_close(fd);
}

TEST(unknown_route_is_404) {
    EXPECT_FALSE(get("/api/nope").handled);
    EXPECT_EQ(get("/api/nope").status, 404);
}

int main(int argc, char** argv) {
    return harness::run_all(argc, argv, setup);
}

// ── Show control, DMX control universe, zones ───────────────────────────────

TEST(show_endpoint_sets_master_blackout_strobe) {
    Json r(post("/api/show", "{\"master\":50}").body);
    EXPECT_EQ(dmx::grand_master(), 32768);
    EXPECT_TRUE(r["grand"]->valuedouble == 50.0 && r["grand_local"]->valuedouble == 50.0);
    EXPECT_STREQ(r["control"]->valuestring, "off");
    EXPECT_EQ(post("/api/show", "{\"blackout\":true}").status, 200);
    EXPECT_TRUE(dmx::blackout_local());
    Json lit(post("/api/show", "{\"blackout\":\"toggle\"}").body);
    EXPECT_FALSE(dmx::blackout_local());
    EXPECT_TRUE(cJSON_IsFalse(lit["blackout"]) && cJSON_IsFalse(lit["blackout_local"]));
    Json on(post("/api/show", "{\"blackout\":false,\"strobe_hz\":12,\"master\":100}").body);
    EXPECT_EQ(dmx::strobe_local(), 120);
    EXPECT_TRUE(on["strobe_hz"]->valuedouble == 12 && on["strobe_hz_local"]->valuedouble == 12);
    EXPECT_EQ(post("/api/show", "{\"master\":101}").status, 400);
    EXPECT_EQ(post("/api/show", "{\"groups\":0,\"master\":10}").status, 400);
    EXPECT_EQ(post("/api/show", "{\"blackout\":\"maybe\"}").status, 400);
    EXPECT_EQ(post("/api/show", "{\"strobe_hz\":-1}").status, 400);
    EXPECT_EQ(dmx::grand_master(), dmx::kMasterFull);  // the refused ones changed nothing
    Json st(get("/api/status").body);
    EXPECT_TRUE(cJSON_IsObject(st["show"]));
    EXPECT_EQ(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(st["show"], "layers")), 4);
    post("/api/show", "{\"strobe_hz\":0}");
}

TEST(live_controls_ride_the_looks) {
    post("/api/groups", "{\"groups\":[{\"name\":\"Top\",\"members\":[[0,0]]},"
                        "{\"name\":\"Low\",\"members\":[[1,0]]}]}");
    Json r(post("/api/show", "{\"groups\":1,\"set\":{\"palette\":2,\"speed\":200,"
                             "\"effect\":1,\"wave\":\"sin\",\"reverse\":true,\"mode\":\"step\"}}")
               .body);
    EXPECT_EQ(rows_of(r.j), 1);
    EXPECT_TRUE(ridden(r.j, 0, "palette")->valuedouble == 2);
    EXPECT_TRUE(ridden(r.j, 0, "effect")->valuedouble == 1);
    EXPECT_STREQ(ridden(r.j, 0, "wave")->valuestring, "sin");
    EXPECT_STREQ(ridden(r.j, 0, "mode")->valuestring, "step");
    EXPECT_TRUE(cJSON_IsTrue(ridden(r.j, 0, "reverse")));
    EXPECT_TRUE(ridden(r.j, 0, "param") == nullptr);
    // They show it: a look of the live controls', not a scene.
    EXPECT_EQ(scene_at(r.j, 0), dmx::kLiveLook);
    EXPECT_EQ(scene_at(r.j, 1), -1);

    // One group apart, in two colours picked by hand; the palette goes.
    Json two(post("/api/show", "{\"groups\":1,\"now\":true,"
                               "\"set\":{\"colors\":[\"#ff0000\",\"#0000ff\"],\"speed\":0}}")
                 .body);
    EXPECT_TRUE(ridden(two.j, 0, "palette") == nullptr);
    EXPECT_TRUE(ridden(two.j, 0, "speed") == nullptr);  // 0 = as stored
    EXPECT_EQ(cJSON_GetArraySize(ridden(two.j, 0, "colors")), 2);
    EXPECT_STREQ(cJSON_GetArrayItem(ridden(two.j, 0, "colors"), 1)->valuestring, "#0000ff");

    // One of the look's own colours alone, as OSC changes them.
    Json one(post("/api/show", "{\"groups\":2,\"set\":{\"slots\":[null,\"#00ff80\"]}}").body);
    const cJSON* slots = ridden(one.j, 1, "slots");
    EXPECT_EQ(cJSON_GetArraySize(slots), 4);
    EXPECT_TRUE(cJSON_IsNull(cJSON_GetArrayItem(slots, 0)));
    EXPECT_STREQ(cJSON_GetArrayItem(slots, 1)->valuestring, "#00ff80");
    EXPECT_TRUE(ridden(one.j, 1, "colors") == nullptr);
    EXPECT_TRUE(cJSON_IsNumber(one["covered"]) && one["covered"]->valueint == 0);

    // Given back, one field or all of them.
    Json back(post("/api/show", "{\"groups\":1,\"set\":{\"effect\":-1,\"wave\":null}}").body);
    EXPECT_TRUE(ridden(back.j, 0, "effect")->valuedouble == -1);  // the colours alone
    EXPECT_TRUE(ridden(back.j, 0, "wave") == nullptr);
    Json black(post("/api/show", "{\"groups\":1,\"set\":{\"effect\":-3}}").body);
    EXPECT_TRUE(ridden(black.j, 0, "effect")->valuedouble == -3);

    // Everything's own row, the groups left theirs; or everywhere.
    Json own(post("/api/show", "{\"all\":true,\"set\":{\"effect\":2}}").body);
    EXPECT_TRUE(ridden(own.j, -1, "effect")->valuedouble == 2);
    EXPECT_TRUE(ridden(own.j, 0, "effect")->valuedouble == -3);
    Json both(post("/api/show", "{\"all\":true,\"groups\":[\"Low\"],\"set\":{\"speed\":9}}").body);
    EXPECT_TRUE(ridden(both.j, -1, "speed")->valuedouble == 9);
    EXPECT_TRUE(ridden(both.j, 1, "speed")->valuedouble == 9);
    EXPECT_TRUE(ridden(both.j, 0, "speed") == nullptr);
    Json over(post("/api/show", "{\"set\":{\"effect\":3}}").body);
    EXPECT_TRUE(ridden(over.j, -1, "effect")->valuedouble == 3);
    EXPECT_EQ(scene_at(over.j, 0), -1);
    Json none(post("/api/show", "{\"clear\":true}").body);
    EXPECT_EQ(rows_of(none.j), 0);
    post("/api/groups", "{\"groups\":[]}");
}

TEST(live_controls_of_a_layer) {
    post("/api/show", "{\"set\":{\"effect\":1}}");
    Json r(post("/api/show", "{\"layer\":1,\"set\":{\"effect\":2},\"level\":40,\"blend\":\"max\"}")
               .body);
    EXPECT_TRUE(ridden(r.j, -1, "effect", 1)->valuedouble == 2);
    EXPECT_TRUE(ridden(r.j, -1, "effect")->valuedouble == 1);
    const cJSON* over = cJSON_GetArrayItem(r["layers"], 1);
    EXPECT_STREQ(cJSON_GetObjectItem(over, "blend")->valuestring, "max");
    EXPECT_EQ(cJSON_GetObjectItem(over, "level")->valueint, 40);
    for (int level = 0; level <= 100; ++level) {  // as it was said
        Json l(post("/api/show", "{\"layer\":1,\"level\":" + std::to_string(level) + "}").body);
        EXPECT_EQ(cJSON_GetObjectItem(cJSON_GetArrayItem(l["layers"], 1), "level")->valueint,
                  level);
    }
    // A whole scene goes on it, over what plays.
    Json sc(post("/api/show", "{\"layer\":1,\"scene\":0}").body);
    EXPECT_EQ(scene_at(sc.j, -1, 1), 0);
    EXPECT_EQ(scene_at(sc.j, -1), dmx::kLiveLook);
    Json clear(post("/api/show", "{\"layer\":1,\"scene\":null,\"clear\":true}").body);
    EXPECT_EQ(rows_of(clear.j), 1);
    post("/api/show", "{\"clear\":true}");
    EXPECT_EQ(dmx::active_scene(), -1);
}

// Over the stage as well, one field at a time; and the look stored as a scene
// crosses it the same.
TEST(live_controls_cross_the_stage) {
    const auto play = [](const char* set) {
        return Json(post("/api/show", std::string("{\"set\":{") + set + "}}").body);
    };
    Json r(play("\"effect\":1,\"across\":\"sweep\",\"turn\":359"));
    EXPECT_STREQ(ridden(r.j, -1, "across")->valuestring, "sweep");
    EXPECT_TRUE(ridden(r.j, -1, "turn")->valuedouble == 359);
    EXPECT_TRUE(ridden(r.j, -1, "x") == nullptr);
    Json moved(play("\"across\":\"circles\",\"x\":0,\"y\":255,\"phaser_only\":false"));
    EXPECT_STREQ(ridden(moved.j, -1, "across")->valuestring, "circles");
    EXPECT_TRUE(ridden(moved.j, -1, "y")->valuedouble == 255);
    EXPECT_TRUE(cJSON_IsFalse(ridden(moved.j, -1, "phaser_only")));
    for (const char* bad :
         { "\"across\":\"round\"", "\"across\":2", "\"turn\":360", "\"x\":-1", "\"y\":256" })
        EXPECT_EQ(post("/api/show", std::string("{\"set\":{") + bad + "}}").status, 400);

    Json kept(post("/api/scenes/add", "{\"name\":\"Over it\",\"from\":\"live\"}").body);
    const auto n               = static_cast<size_t>(kept["index"]->valueint);
    const config::ScenePart& p = config::get_scene(n).parts[0];
    EXPECT_EQ(config::across_shape(p.across), config::kAcrossCircles);
    EXPECT_EQ(config::across_turn(p.across), 359);
    EXPECT_EQ(config::across_x(p.across), 0);
    EXPECT_EQ(config::across_y(p.across), 255);

    // A mode asked for alone brings it back on its fixtures.
    Json back(play("\"mode\":\"chain\""));
    EXPECT_TRUE(ridden(back.j, -1, "across") == nullptr);
    EXPECT_STREQ(ridden(back.j, -1, "mode")->valuestring, "chain");
    // Unless the phaser alone crosses: the pattern has its mode besides.
    Json both(play("\"across\":\"radar\",\"phaser_only\":true"));
    Json still(play("\"mode\":\"chain\""));
    EXPECT_STREQ(ridden(still.j, -1, "across")->valuestring, "radar");
    EXPECT_STREQ(ridden(still.j, -1, "mode")->valuestring, "chain");
    post("/api/scene/" + std::to_string(n) + "/delete");
    post("/api/show", "{\"clear\":true}");
}

TEST(live_controls_play_scenes) {
    post("/api/groups", "{\"groups\":[{\"name\":\"Top\",\"members\":[[0,0]]},"
                        "{\"name\":\"Low\",\"members\":[[1,0]]}]}");
    Json r(post("/api/show", "{\"scene\":0,\"groups\":3}").body);
    EXPECT_EQ(scene_at(r.j, -1), -1);
    EXPECT_EQ(scene_at(r.j, 0), 0);
    EXPECT_EQ(scene_at(r.j, 1), 0);
    Json stop(post("/api/show", "{\"scene\":null,\"groups\":2}").body);
    EXPECT_EQ(scene_at(stop.j, 0), 0);  // the other plays on
    EXPECT_EQ(rows_of(stop.j), 1);
    post("/api/show", "{\"scene\":null}");
    EXPECT_EQ(dmx::active_scene(), -1);
    post("/api/groups", "{\"groups\":[]}");
}

TEST(live_controls_of_groups_and_of_the_box) {
    post("/api/groups", "{\"groups\":[{\"name\":\"A\",\"members\":[[0,0]]},"
                        "{\"name\":\"B\",\"members\":[[1,0]]}]}");
    Json r(post("/api/show", "{\"groups\":2,\"master\":40,\"strobe_hz\":5,\"blackout\":\"toggle\"}")
               .body);
    EXPECT_EQ(cJSON_GetArraySize(r["group_master"]), 2);
    EXPECT_TRUE(at(r, "group_master", 0) == 100.0 && at(r, "group_master", 1) == 40.0);
    EXPECT_TRUE(at(r, "group_strobe_hz", 1) == 5.0);
    EXPECT_TRUE(r["group_blackout"]->valuedouble == 2);
    EXPECT_TRUE(cJSON_IsFalse(r["blackout"]) && r["grand"]->valuedouble == 100.0);
    // Half of them dark: a toggle darkens the rest first.
    post("/api/show", "{\"groups\":3,\"blackout\":\"toggle\"}");
    EXPECT_EQ(dmx::group_blackout_local(), 3u);
    post("/api/show", "{\"all\":true,\"groups\":3,\"blackout\":\"toggle\"}");
    EXPECT_EQ(dmx::group_blackout_local(), 3u);
    EXPECT_TRUE(dmx::blackout_local());
    post("/api/show", "{\"all\":true,\"groups\":3,\"blackout\":\"toggle\"}");
    EXPECT_EQ(dmx::group_blackout_local(), 0u);
    EXPECT_FALSE(dmx::blackout_local());

    Json t(post("/api/show", "{\"bpm\":128.5,\"beat\":true,\"freeze\":\"toggle\",\"fade_ms\":250}")
               .body);
    EXPECT_TRUE(t["bpm"]->valuedouble == 128.5);
    EXPECT_TRUE(cJSON_IsTrue(t["freeze"]));
    EXPECT_TRUE(t["fade_ms"]->valuedouble == 250);
    Json back(post("/api/show", "{\"bpm\":120,\"freeze\":false,\"fade_ms\":null}").body);
    EXPECT_TRUE(cJSON_IsFalse(back["freeze"]));
    EXPECT_TRUE(back["fade_ms"]->valuedouble == config::get_global().scene_fade_ms);
    post("/api/show", "{\"groups\":3,\"master\":100,\"strobe_hz\":0}");
    post("/api/groups", "{\"groups\":[]}");
}

TEST(a_refused_live_command_changes_nothing) {
    const uint32_t before = dmx::show_revision();
    for (const char* body : { "[]",
                              "3",
                              "{\"set\":3}",
                              "{\"set\":{\"laser\":1}}",
                              "{\"set\":{\"palette\":99}}",
                              "{\"set\":{\"effect\":-2}}",
                              "{\"set\":{\"wave\":\"flat\"}}",
                              "{\"set\":{\"wave\":2}}",
                              "{\"set\":{\"param\":256}}",
                              "{\"set\":{\"reverse\":2}}",
                              "{\"set\":{\"colors\":[]}}",
                              "{\"set\":{\"colors\":[\"red\"]}}",
                              "{\"set\":{\"slots\":[]}}",
                              "{\"set\":{\"slots\":[\"red\"]}}",
                              "{\"set\":{\"slots\":[null,null,null,null,null]}}",
                              "{\"set\":{\"slots\":\"#ff0000\"}}",
                              "{\"groups\":0,\"set\":{}}",
                              "{\"layer\":4,\"set\":{}}",
                              "{\"level\":50}",
                              "{\"blend\":\"add\"}",
                              "{\"layer\":0,\"level\":101}",
                              "{\"layer\":0,\"blend\":\"melt\"}",
                              "{\"layer\":0,\"blend\":1}",
                              "{\"triggers\":[0]}",
                              "{\"triggers\":{\"32\":\"press\"}}",
                              "{\"triggers\":{\"No such\":\"press\"}}",
                              "{\"triggers\":{\"0\":\"squeeze\"}}",
                              "{\"triggers\":{\"0\":1}}",
                              "{\"groups\":65536}",
                              "{\"scene\":99}",
                              "{\"scene\":\"No such\"}",
                              "{\"scene\":\"\"}",
                              "{\"stop\":null}",
                              "{\"set\":{\"effect\":\"No such\"}}",
                              "{\"groups\":[\"No such\"]}",
                              "{\"groups\":[],\"scene\":0}",
                              "{\"within\":[]}",
                              "{\"within\":[1,2,3]}",
                              "{\"within\":[1,\"2\"]}",
                              "{\"within\":[8192,0]}",
                              "{\"within\":{\"x\":1}}",
                              "{\"clock\":[1]}",
                              "{\"clock\":[-1,0]}",
                              "{\"boxes\":{}}",
                              "{\"boxes\":[{\"show\":{}}],\"scene\":0}",
                              "{\"boxes\":[{\"ip\":\"rack-b\"}],\"scene\":0}",
                              "{\"boxes\":[{\"ip\":\"239.0.0.1\"}],\"scene\":0}",
                              "{\"boxes\":[{\"ip\":\"10.0.0.5\",\"show\":3}],\"scene\":0}",
                              "{\"bpm\":481}",
                              "{\"freeze\":1}",
                              "{\"fade_ms\":99999}",
                              "{\"master\":10,\"strobe_hz\":\"fast\"}" })
        EXPECT_EQ(post("/api/show", body).status, 400);
    EXPECT_EQ(dmx::show_revision(), before);
    EXPECT_EQ(post("/api/show", "{\"groups\":32768,\"set\":{\"palette\":0}}").status,
              200);  // no such group
    EXPECT_EQ(dmx::covered_outputs(), 0);
    post("/api/show", "{\"clear\":true}");
}

// The stage a box's looks cross when its rig is a part of a larger one.
TEST(a_live_command_says_how_far_the_stage_goes) {
    Json r(post("/api/show", "{\"within\":[-12.25,0,40,0.5,8191.75,-8192]}").body);
    EXPECT_EQ(cJSON_GetArraySize(r["within"]), 6);
    EXPECT_TRUE(cJSON_GetArrayItem(r["within"], 0)->valuedouble == -12.25);
    EXPECT_TRUE(cJSON_GetArrayItem(r["within"], 3)->valuedouble == 0.5);
    const dmx::Outline o = dmx::outline();
    EXPECT_EQ(o.count, 3);
    EXPECT_EQ(o.corner[0][0], -49);
    EXPECT_EQ(o.corner[2][0], 32767);
    EXPECT_EQ(o.corner[2][1], -32768);
    post("/api/show", "{\"set\":{\"palette\":1}}");
    EXPECT_EQ(dmx::outline().count, 3);
    // A scene has it said each time.
    post("/api/show", "{\"scene\":0,\"within\":[0,0,9,9]}");
    EXPECT_EQ(dmx::outline().count, 2);
    Json own(post("/api/show", "{\"scene\":0}").body);
    EXPECT_EQ(dmx::outline().count, 0);
    EXPECT_TRUE(own["within"] == nullptr);
    std::string full = "{\"within\":[0";
    for (int k = 1; k < 32; ++k)
        full += "," + std::to_string(k);
    EXPECT_EQ(post("/api/show", full + "]}").status, 200);
    EXPECT_EQ(dmx::outline().count, 16);
    EXPECT_EQ(post("/api/show", full + ",32,33]}").status, 400);
    EXPECT_EQ(dmx::outline().count, 16);
    // From another box, even when nothing is asked of the places this one has.
    const auto told = [](const std::string& json) {
        web::follow_show(json.data(), json.size(), 0x0A000005);
    };
    told("{\"groups\":[\"Right\"],\"scene\":0,\"within\":[1,1,2,2,3,3]}");
    EXPECT_EQ(dmx::outline().count, 3);
    told("{\"within\":[1,1,2],\"set\":{}}");
    EXPECT_EQ(dmx::outline().count, 3);
    told("{\"within\":null}");
    EXPECT_EQ(dmx::outline().count, 0);
    post("/api/show", "{\"scene\":null,\"clear\":true}");
}

// Lists differ from one box to the next: a name says it for all of them.
TEST(a_live_command_goes_by_names_too) {
    post("/api/groups", "{\"groups\":[{\"name\":\"Left\",\"members\":[[0,0]]},"
                        "{\"name\":\"Right\",\"members\":[[1,0]]}]}");
    const std::string scene = config::get_scene(1).name, effect = config::get_effect(3).name;
    std::string shouted = scene;
    for (char& c : shouted)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    Json r(post("/api/show", "{\"groups\":[\"right\",0],\"scene\":\"" + shouted + "\"}").body);
    EXPECT_EQ(scene_at(r.j, 0), 1);
    EXPECT_EQ(scene_at(r.j, 1), 1);
    Json one(post("/api/show", "{\"groups\":[\"Left\"],\"stop\":\"" + scene + "\"}").body);
    EXPECT_EQ(scene_at(one.j, 0), -1);
    EXPECT_EQ(scene_at(one.j, 1), 1);
    Json other(post("/api/show", "{\"stop\":0}").body);
    EXPECT_EQ(scene_at(other.j, 1), 1);  // another scene: this one plays on
    Json fx(post("/api/show", "{\"all\":true,\"set\":{\"effect\":\"" + effect + "\"}}").body);
    EXPECT_TRUE(ridden(fx.j, -1, "effect")->valuedouble == 3);
    post("/api/show", "{\"scene\":null,\"clear\":true}");
    post("/api/groups", "{\"groups\":[]}");
}

// ── Several boxes ───────────────────────────────────────────────────────────

// What a POST /api/show makes this box say to others, by Art-Net.
std::vector<shim::Datagram> told_by(const std::string& body, int status = 200) {
    static std::string b;
    static int got;
    b = body;
    shim::net_reset();
    shim::net_on_idle(artnet::kArtnetPort, [] {
        got = post("/api/show", b).status;
        artnet::stop();
    });
    artnet::start();
    shim::run_task("artnet_rx");
    EXPECT_EQ(got, status);
    return shim::net_sent();
}
// "Show={…}&" of an ArtCommand → {…}
std::string shown(const shim::Datagram& d) {
    const std::string text(d.bytes.begin() + 16, d.bytes.end());
    EXPECT_STREQ(text.substr(0, 5).c_str(), "Show=");
    EXPECT_TRUE(text.size() > 7 && text[text.size() - 2] == '&' && text.back() == '\0');
    return text.substr(5, text.size() - 7);
}

TEST(the_boxes_that_go_along_are_told_what_to_do) {
    dmx::clocks_keep({ 7'000, 9'000 });
    const auto sent = told_by(
        "{\"master\":30,\"boxes\":["
        "{\"ip\":\"10.0.0.5\",\"show\":{\"scene\":\"Rock & Roll\",\"clock\":[1,2]}},"
        "{\"ip\":\"10.0.0.6\"}]}");
    EXPECT_EQ(dmx::grand_master(), 19661);  // what this one does
    EXPECT_EQ(sent.size(), 4);              // each twice: a datagram may not arrive
    for (size_t i = 0; i < sent.size(); ++i) {
        EXPECT_EQ(sent[i].ip, i % 2 ? 0x0A000006u : 0x0A000005u);
        EXPECT_EQ(sent[i].port, artnet::kArtnetPort);
        const std::string text = shown(sent[i]);
        EXPECT_TRUE(text.find('&') == std::string::npos);  // it would end the command
        Json j(text);
        EXPECT_TRUE(cJSON_GetArrayItem(j["clock"], 0)->valuedouble == 7'000);
        EXPECT_TRUE(cJSON_GetArrayItem(j["clock"], 1)->valuedouble == 9'000);
        EXPECT_EQ(cJSON_GetArraySize(j.j), i % 2 ? 1 : 2);
        if (i % 2 == 0) EXPECT_STREQ(j["scene"]->valuestring, "Rock & Roll");
    }
    // One of them asked for more than fits an ArtCommand: nothing of it is done.
    const auto grand = dmx::grand_master();
    for (const std::string& name : { std::string(500, 'x'), std::string(90, '&') })
        EXPECT_EQ(told_by("{\"master\":100,\"boxes\":[{\"ip\":\"10.0.0.6\"},{\"ip\":\"10.0.0.5\","
                          "\"show\":{\"scene\":\"" +
                              name + "\"}}]}",
                          400)
                      .size(),
                  0);
    EXPECT_EQ(dmx::grand_master(), grand);
    post("/api/show", "{\"master\":100}");
}

TEST(a_box_does_what_another_tells_it_as_far_as_it_can) {
    const auto told = [](const std::string& json) {
        web::follow_show(json.data(), json.size(), 0x0A000005);
    };
    post("/api/groups", "{\"groups\":[{\"name\":\"Left\",\"members\":[[0,0]]}]}");
    const std::string scene = config::get_scene(1).name;
    told("{\"scene\":\"" + scene +
         "\",\"set\":{\"effect\":\"No such\",\"laser\":4,"
         "\"palette\":99,\"speed\":200},\"bpm\":90,\"clock\":[50000,60000],\"from\":\"v9\"}");
    EXPECT_EQ(dmx::active_scene(), 1);
    EXPECT_EQ(dmx::tempo(), 900);
    EXPECT_EQ(dmx::clocks().show, 50'000u);
    EXPECT_EQ(dmx::clocks().flash, 60'000u);
    EXPECT_EQ(dmx::place_view(0, 0).ride.speed, 200);
    EXPECT_EQ(dmx::place_view(0, 0).ride.bank, -1);
    // A group it does not have is not everywhere; a scene it does not have is
    // no stop; and there is no telling which way a toggle would go.
    told("{\"groups\":[\"Right\"],\"scene\":null,\"clear\":true,\"master\":0,"
         "\"triggers\":{\"No such\":\"on\"},\"fade_ms\":700}");
    told("{\"scene\":\"No such\",\"stop\":\"No "
         "such\",\"blackout\":\"toggle\",\"freeze\":\"toggle\"}");
    EXPECT_EQ(dmx::active_scene(), 1);
    EXPECT_EQ(dmx::grand_master(), dmx::kMasterFull);
    EXPECT_FALSE(dmx::blackout_local());
    EXPECT_EQ(dmx::triggers_on(), 0u);
    EXPECT_FALSE(dmx::frozen());
    EXPECT_EQ(dmx::scene_fade_ms(), 700u);
    EXPECT_EQ(dmx::place_view(0, 0).ride.speed, 200);
    told("{\"groups\":[\"Right\",\"left\"],\"master\":40}");
    EXPECT_EQ(dmx::group_master_local(0), 26214);
    // Not JSON, or nested as no command is — with brackets in strings, that a
    // hasty count would take for the end of it.
    const auto stop = [&](int deep) {
        std::string from;
        for (int i = 0; i < deep; ++i)
            from += "[\"\\\"]\",";
        told("{\"scene\":null,\"from\":" + from + "0" + std::string(deep, ']') + "}");
    };
    const uint32_t rev = dmx::show_revision();
    told("scene 3");
    told("[1,2]");
    told(std::string(400, '['));
    stop(12);
    EXPECT_EQ(dmx::show_revision(), rev);
    EXPECT_EQ(dmx::active_scene(), 1);
    stop(3);
    EXPECT_EQ(dmx::active_scene(), -1);
    post("/api/show", "{\"scene\":null,\"clear\":true,\"bpm\":120,\"fade_ms\":null}");
    post("/api/groups", "{\"groups\":[]}");
    dmx::group_master_set(1, dmx::kMasterFull);
}

TEST(what_plays_live_becomes_a_scene) {
    const size_t scenes = config::num_scenes();
    EXPECT_EQ(post("/api/scenes/add", "{\"name\":\"Dark\",\"from\":\"live\"}").status, 409);
    post("/api/groups", "{\"groups\":[{\"name\":\"Top\",\"members\":[[0,0]]}]}");
    post("/api/show", "{\"groups\":1,\"set\":{\"palette\":1}}");
    Json r(post("/api/scenes/add", "{\"name\":\"Mine\",\"from\":\"live\"}").body);
    EXPECT_EQ(static_cast<size_t>(r["index"]->valuedouble), scenes);
    Json cfg(get("/api/config").body);
    const cJSON* sc   = cJSON_GetArrayItem(cfg["scenes"], static_cast<int>(scenes));
    const cJSON* part = cJSON_GetArrayItem(cJSON_GetObjectItem(sc, "parts"), 0);
    EXPECT_STREQ(cJSON_GetObjectItem(sc, "name")->valuestring, "Mine");
    EXPECT_TRUE(cJSON_GetObjectItem(part, "group")->valuedouble == 0);
    EXPECT_TRUE(cJSON_GetObjectItem(part, "effect")->valuedouble == -1);  // the colours alone
    EXPECT_TRUE(cJSON_GetObjectItem(part, "palette")->valuedouble == 1);
    // And such a part goes back in as it came out.
    const std::string at = "/api/scene/" + std::to_string(scenes);
    EXPECT_EQ(post(at, "{\"parts\":[{\"effect\":-1,\"palette\":0}]}").status, 200);
    EXPECT_EQ(config::get_scene(scenes).parts[0].effect, config::kSteadyEffect);
    EXPECT_EQ(post(at, "{\"parts\":[{\"palette\":0}]}").status, 400);
    post(at + "/delete");
    post("/api/show", "{\"clear\":true}");
    post("/api/groups", "{\"groups\":[]}");
}

// Every page sees a fader move, five times a second at most.
TEST(a_change_of_the_show_is_pushed_at_once) {
    static int fd, tick;
    static std::vector<int> pushed;  // the ticks a status came at
    fd   = shim::ws_open("/api/ws");
    tick = 0;
    pushed.clear();
    shim::run_task_for(
        "web_push", 60,
        [] {
            if (frames_of(fd, '{') > pushed.size()) pushed.push_back(tick);
            ++tick;
            if (tick >= 8 && tick < 20) dmx::grand_set(static_cast<uint16_t>(40000 + tick));
        },
        true);
    // The first change, two in the course of the move, where it ended; then the
    // second that passes without any.
    EXPECT_TRUE((pushed == std::vector<int>{ 8, 13, 18, 23, 48 }));
    dmx::grand_set(dmx::kMasterFull);
    shim::ws_close(fd);
}

// A control slot can aim at a fixture group; the fixture profile names it.
TEST(control_slots_target_groups) {
    post("/api/groups", "{\"groups\":[{\"name\":\"Top\",\"members\":[[0,0]]}]}");
    EXPECT_EQ(post("/api/control", "{\"slots\":[{\"fn\":\"scene\",\"group\":0},"
                                   "{\"fn\":\"direction\",\"group\":0,\"layer\":2},"
                                   "{\"fn\":\"master\"},{\"fn\":\"bank\",\"layer\":1},"
                                   "{\"fn\":\"layer\",\"layer\":3},"
                                   "{\"fn\":\"trigger\",\"index\":31},"
                                   "{\"fn\":\"trigger\",\"index\":0}]}")
                  .status,
              200);
    const auto& slots = config::get_control().slots;
    EXPECT_EQ(slots[0].row, config::row_of_group(0));
    EXPECT_EQ(slots[2].row, config::kRowEverything);
    EXPECT_EQ(config::control_slot_layer(slots[1]), 2);
    EXPECT_EQ(config::control_slot_layer(slots[4]), 3);
    EXPECT_EQ(slots[5].index, 31);
    Json cj(get("/api/config").body);
    const cJSON* s0 = cJSON_GetArrayItem(cJSON_GetObjectItem(cj["control"], "slots"), 0);
    EXPECT_EQ(cJSON_GetObjectItem(s0, "group")->valueint, 0);
    const cJSON* s1 = cJSON_GetArrayItem(cJSON_GetObjectItem(cj["control"], "slots"), 1);
    EXPECT_EQ(cJSON_GetObjectItem(s1, "layer")->valueint, 2);
    EXPECT_EQ(post("/api/control", "{\"slots\":[{\"fn\":\"scene\",\"group\":20}]}").status, 400);
    EXPECT_EQ(post("/api/control", "{\"slots\":[{\"fn\":\"bank\",\"layer\":4}]}").status, 400);
    EXPECT_EQ(post("/api/control", "{\"slots\":[{\"fn\":\"trigger\",\"index\":32}]}").status, 400);
    const std::string prof = get("/api/control/fixture").body;
    EXPECT_TRUE(prof.find("Scene (Top)") != std::string::npos);
    EXPECT_TRUE(prof.find("From the far end") != std::string::npos);
    for (const char* name : { "Direction (Top, layer 3)", "Effect (layer 2)", "Layer 4",
                              "Trigger 32", config::get_trigger(0).name })
        EXPECT_TRUE(prof.find(name) != std::string::npos);
    post("/api/control", "{\"slots\":[{\"fn\":\"fixmode\"}]}");  // on everything
    const std::string prof2 = get("/api/control/fixture").body;
    EXPECT_TRUE(prof2.find("Fixture mode") != std::string::npos);
    EXPECT_TRUE(prof2.find("Mirrored") != std::string::npos);
    EXPECT_TRUE(prof2.find("From fixture to fixture") != std::string::npos);
    post("/api/control", "{\"preset\":\"simple\"}");
    post("/api/groups", "{\"groups\":[]}");
}

TEST(control_endpoint_validates_and_applies) {
    Json full(post("/api/control", "{\"preset\":\"full\",\"enabled\":true,\"universe\":77}").body);
    EXPECT_EQ(static_cast<int>(full["footprint"]->valuedouble), 16);
    EXPECT_EQ(static_cast<int>(full["pool"]->valuedouble), 72);  // the universe pool
    EXPECT_TRUE(cJSON_IsBool(full["mapped"]));                   // got a slot of it?
    EXPECT_EQ(dmx::control_universe(), 77);
    const std::string zones =
        "{\"address\":10,\"slots\":[{\"fn\":\"scene\"},{\"fn\":\"scene\",\"group\":4},"
        "{\"fn\":\"master\",\"fine\":true},{\"fn\":\"green\",\"index\":3},{\"fn\":\"none\"}]}";
    EXPECT_EQ(post("/api/control", zones).status, 200);
    const auto& c = config::get_control();
    EXPECT_EQ(c.count, 5);
    EXPECT_EQ(c.address, 10);
    EXPECT_EQ(c.slots[1].row, config::row_of_group(4));
    EXPECT_EQ(c.slots[2].flags, config::kCtlFlagFine);
    EXPECT_EQ(c.slots[3].index, 3);
    EXPECT_EQ(post("/api/control", "{\"slots\":[{\"fn\":\"laser\"}]}").status, 400);
    EXPECT_EQ(post("/api/control", "{\"slots\":[{\"fn\":\"master\",\"group\":\"Top\"}]}").status,
              400);
    EXPECT_EQ(post("/api/control", "{\"address\":512,\"preset\":\"full\"}").status, 400);
    EXPECT_EQ(post("/api/control", "{\"universe\":40000}").status, 400);
    EXPECT_EQ(post("/api/control", "{\"preset\":\"huge\"}").status, 400);
    EXPECT_EQ(config::get_control().count, 5);  // refused bodies changed nothing
    Json cfg(get("/api/config").body);
    EXPECT_EQ(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(cfg["control"], "slots")), 5);
    post("/api/control", "{\"preset\":\"simple\",\"enabled\":false,\"address\":1}");
}

// The profile a desk imports: one mode, the slots in order, every channel's
// capabilities covering 0-255 without a gap (what OFL/QLC+ require).
TEST(fixture_profile_matches_the_control_mode) {
    post("/api/groups", "{\"groups\":[{\"name\":\"Top\",\"members\":[[0,0]]}]}");
    post("/api/control", "{\"preset\":\"full\"}");
    post("/api/control",
         "{\"slots\":[{\"fn\":\"master\",\"fine\":true},{\"fn\":\"scene\"},"
         "{\"fn\":\"scene\",\"group\":0},{\"fn\":\"none\"},{\"fn\":\"effect\"},{\"fn\":\"red\"},"
         "{\"fn\":\"blackout\"},{\"fn\":\"strobe\"},{\"fn\":\"fseq\"}]}");
    const auto res = get("/api/control/fixture");
    EXPECT_EQ(res.status, 200);
    EXPECT_TRUE(res.headers.at("Content-Disposition").find("pixfrog-control.json") !=
                std::string::npos);
    Json f(res.body);
    EXPECT_TRUE(f.j != nullptr);
    const cJSON* mode  = cJSON_GetArrayItem(f["modes"], 0);
    const cJSON* chans = cJSON_GetObjectItemCaseSensitive(mode, "channels");
    EXPECT_EQ(cJSON_GetArraySize(chans), 10);  // 9 slots, the master is 16-bit
    EXPECT_STREQ(cJSON_GetArrayItem(chans, 0)->valuestring, "Master");
    EXPECT_STREQ(cJSON_GetArrayItem(chans, 1)->valuestring, "Master fine");
    EXPECT_STREQ(cJSON_GetArrayItem(chans, 2)->valuestring, "Scene");
    EXPECT_STREQ(cJSON_GetArrayItem(chans, 3)->valuestring, "Scene (Top)");
    EXPECT_TRUE(cJSON_IsNull(cJSON_GetArrayItem(chans, 4)));  // the spare channel
    const cJSON* avail = f["availableChannels"];
    int checked        = 0;
    for (const cJSON* ch = avail->child; ch; ch = ch->next) {
        const cJSON* caps = cJSON_GetObjectItemCaseSensitive(ch, "capabilities");
        if (!caps) {
            EXPECT_TRUE(cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(ch, "capability")));
            continue;
        }
        int next = 0;
        for (const cJSON* cap = caps->child; cap; cap = cap->next) {
            const cJSON* r = cJSON_GetObjectItemCaseSensitive(cap, "dmxRange");
            EXPECT_EQ(static_cast<int>(cJSON_GetArrayItem(r, 0)->valuedouble), next);
            next = static_cast<int>(cJSON_GetArrayItem(r, 1)->valuedouble) + 1;
        }
        EXPECT_EQ(next, 256);
        ++checked;
    }
    EXPECT_EQ(checked, 6);  // two scenes, effect, blackout, strobe, fseq
    const cJSON* scene = cJSON_GetObjectItemCaseSensitive(avail, "Scene (Top)");
    EXPECT_EQ(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(scene, "capabilities")),
              static_cast<int>(config::num_scenes()) + 2);
    post("/api/control", "{\"preset\":\"simple\"}");
    post("/api/groups", "{\"groups\":[]}");
}

// The remaining functions: overrides (speed/param/colour), fade, a coarse
// master — ranged channels still gapless, the others a single capability.
TEST(fixture_profile_covers_every_control_function) {
    post("/api/control", "{\"preset\":\"full\"}");
    EXPECT_EQ(post("/api/control",
                   "{\"slots\":[{\"fn\":\"master\"},{\"fn\":\"speed\"},{\"fn\":\"param\"},"
                   "{\"fn\":\"red\",\"index\":1},{\"fn\":\"green\"},{\"fn\":\"blue\"},"
                   "{\"fn\":\"fade\"},{\"fn\":\"scene\"}]}")
                  .status,
              200);
    EXPECT_EQ(post("/api/control", "{\"address\":0}").status, 400);
    EXPECT_EQ(post("/api/control", "{\"slots\":[{\"fn\":\"red\",\"index\":9}]}").status, 400);
    Json f(get("/api/control/fixture").body);
    const cJSON* avail = f["availableChannels"];
    int gapless = 0, single = 0;
    for (const cJSON* ch = avail->child; ch; ch = ch->next) {
        const cJSON* caps = cJSON_GetObjectItemCaseSensitive(ch, "capabilities");
        if (!caps) {
            ++single;
            continue;
        }
        int next = 0;
        for (const cJSON* cap = caps->child; cap; cap = cap->next) {
            const cJSON* r = cJSON_GetObjectItemCaseSensitive(cap, "dmxRange");
            EXPECT_EQ(static_cast<int>(cJSON_GetArrayItem(r, 0)->valuedouble), next);
            next = static_cast<int>(cJSON_GetArrayItem(r, 1)->valuedouble) + 1;
        }
        EXPECT_EQ(next, 256);
        ++gapless;
    }
    EXPECT_EQ(single, 5);   // master, red, green, blue (intensities), fade (a time)
    EXPECT_EQ(gapless, 3);  // speed, param, scene
    const cJSON* fade = cJSON_GetObjectItemCaseSensitive(avail, "Fade time");
    EXPECT_TRUE(fade != nullptr);

    // The channels on the effect a scene plays: bank, phaser, Block / Groups /
    // Wings — every one a gapless 0..255 list.
    EXPECT_EQ(post("/api/control",
                   "{\"slots\":[{\"fn\":\"bank\"},{\"fn\":\"ph_wave\"},"
                   "{\"fn\":\"ph_rate\"},{\"fn\":\"ph_spread\"},{\"fn\":\"ph_width\"},"
                   "{\"fn\":\"ph_attack\"},{\"fn\":\"ph_decay\"},"
                   "{\"fn\":\"block\"},{\"fn\":\"groups\"},{\"fn\":\"wings\"},{\"fn\":\"effect\"},"
                   "{\"fn\":\"palette\"},{\"fn\":\"across\"},{\"fn\":\"turn\"},"
                   "{\"fn\":\"centre_x\"},{\"fn\":\"centre_y\"}]}")
                  .status,
              200);
    Json fx(get("/api/control/fixture").body);
    int listed = 0;
    for (const cJSON* ch = fx["availableChannels"]->child; ch; ch = ch->next) {
        int next = 0;
        for (const cJSON* cap = cJSON_GetObjectItemCaseSensitive(ch, "capabilities")->child; cap;
             cap              = cap->next) {
            const cJSON* r = cJSON_GetObjectItemCaseSensitive(cap, "dmxRange");
            EXPECT_EQ(static_cast<int>(cJSON_GetArrayItem(r, 0)->valuedouble), next);
            next = static_cast<int>(cJSON_GetArrayItem(r, 1)->valuedouble) + 1;
        }
        EXPECT_EQ(next, 256);
        ++listed;
    }
    EXPECT_EQ(listed, 16);
    const cJSON* across = cJSON_GetObjectItemCaseSensitive(
        cJSON_GetObjectItemCaseSensitive(fx["availableChannels"], "Across the stage"),
        "capabilities");
    EXPECT_EQ(cJSON_GetArraySize(across), 8);
    EXPECT_STREQ(cJSON_GetObjectItem(cJSON_GetArrayItem(across, 7), "comment")->valuestring,
                 "Phaser across the stage: radar");
    EXPECT_TRUE(cJSON_GetObjectItemCaseSensitive(fx["availableChannels"], "Phaser decay") !=
                nullptr);
    // The palette channel gives the desk the names and the colours.
    const cJSON* pal = cJSON_GetObjectItemCaseSensitive(
        cJSON_GetObjectItemCaseSensitive(fx["availableChannels"], "Palette"), "capabilities");
    EXPECT_EQ(cJSON_GetArraySize(pal), static_cast<int>(config::num_palettes()) + 2);
    const cJSON* red = cJSON_GetArrayItem(pal, 1);
    EXPECT_STREQ(cJSON_GetObjectItem(red, "type")->valuestring, "ColorPreset");
    EXPECT_STREQ(cJSON_GetObjectItem(red, "comment")->valuestring, config::get_palette(0).name);
    EXPECT_STREQ(cJSON_GetArrayItem(cJSON_GetObjectItem(red, "colors"), 0)->valuestring, "#ff0000");
    // The bank channel names the effects, band by band; the generator channel
    // is no longer called "Effect".
    const cJSON* bank = cJSON_GetObjectItemCaseSensitive(fx["availableChannels"], "Effect");
    EXPECT_TRUE(bank != nullptr);
    const cJSON* caps = cJSON_GetObjectItemCaseSensitive(bank, "capabilities");
    EXPECT_EQ(cJSON_GetArraySize(caps), static_cast<int>(config::num_effects()) + 2);
    EXPECT_STREQ(cJSON_GetObjectItem(cJSON_GetArrayItem(caps, 2), "effectName")->valuestring,
                 config::get_effect(1).name);
    EXPECT_TRUE(cJSON_GetObjectItemCaseSensitive(fx["availableChannels"], "Generator") != nullptr);
    const cJSON* wave = cJSON_GetObjectItemCaseSensitive(fx["availableChannels"], "Phaser wave");
    EXPECT_STREQ(cJSON_GetObjectItem(
                     cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(wave, "capabilities"), 2),
                     "effectName")
                     ->valuestring,
                 "Phaser sine");
    Json ctl(get("/api/config").body);
    EXPECT_STREQ(cJSON_GetObjectItem(
                     cJSON_GetArrayItem(cJSON_GetObjectItem(ctl["control"], "slots"), 0), "fn")
                     ->valuestring,
                 "bank");
    post("/api/control", "{\"preset\":\"simple\"}");
}

TEST(backup_restore_carries_the_control_mode_and_fade) {
    post("/api/control", "{\"preset\":\"full\",\"enabled\":true,\"universe\":55,\"address\":7}");
    EXPECT_EQ(config::get_global().speaker_volume, 0);  // the default: speaker off
    post("/api/global", "{\"scene_fade_ms\":2500,\"hub_preferred\":true,\"fseq_universe\":9,"
                        "\"speaker_volume\":60}");
    EXPECT_EQ(post("/api/global", "{\"fseq_universe\":0,\"speaker_volume\":101}").status,
              200);  // out of range: kept
    EXPECT_EQ(config::get_global().fseq_universe, 9);
    EXPECT_EQ(config::get_global().speaker_volume, 60);
    EXPECT_EQ(config::get_global().fseq_universe, 9);
    const std::string backup = get("/api/backup").body;
    config::reset_to_defaults();
    EXPECT_EQ(config::get_control().universe, config::kDefaultControlUniverse);
    EXPECT_EQ(post("/api/restore", backup).status, 200);
    EXPECT_EQ(config::get_control().universe, 55);
    EXPECT_EQ(config::get_control().address, 7);
    EXPECT_EQ(config::get_control().count, 15);
    EXPECT_EQ(config::get_global().scene_fade_ms, 2500);
    EXPECT_EQ(config::get_global().hub_preferred, 1);
    EXPECT_EQ(config::get_global().fseq_universe, 9);
    EXPECT_EQ(config::get_global().speaker_volume, 60);
    // A malformed control object is skipped, the rest still restores.
    std::string bad       = backup;
    const std::string key = "\"fn\":\"master\"";
    bad.replace(bad.find(key), key.size(), "\"fn\":\"laser\"");
    config::reset_to_defaults();
    EXPECT_EQ(post("/api/restore", bad).status, 200);
    EXPECT_EQ(config::get_control().universe, config::kDefaultControlUniverse);
    EXPECT_EQ(config::get_global().scene_fade_ms, 2500);
    post("/api/global", "{\"scene_fade_ms\":0,\"hub_preferred\":false,\"fseq_universe\":1,"
                        "\"speaker_volume\":0}");
    post("/api/control", "{\"enabled\":false}");
}

TEST(scene_stop_is_per_scene) {
    EXPECT_EQ(post("/api/scene/2/play", "").status, 200);  // no body: where its parts go
    EXPECT_TRUE(dmx::scene_plays(2));
    EXPECT_EQ(post("/api/scene/1/play", "{\"group\":-1}").status, 400);
    EXPECT_EQ(post("/api/scene/1/stop", "").status, 200);
    EXPECT_TRUE(dmx::scene_plays(2));
    EXPECT_EQ(post("/api/scene/2/stop", "").status, 200);
    EXPECT_FALSE(dmx::scene_plays(2));
    post("/api/scenes/stop");
    EXPECT_EQ(dmx::active_scene(), -1);
}

// ── Coverage: logs, diag, every global/channel field, OTA and upload errors ──

TEST(log_ring_demotes_sd_spam_strips_colours_and_wraps) {
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_LOGE("sdmmc_cmd", "sdmmc_card_init failed");  // below debug: dropped
    ESP_LOGW("x", "\x1b[0;33mcoloured\x1b[0m line");
    auto logs = get("/api/logs").body;
    EXPECT_TRUE(logs.find("sdmmc_card_init") == std::string::npos);
    EXPECT_TRUE(logs.find("coloured line") != std::string::npos);
    EXPECT_TRUE(logs.find('\x1b') == std::string::npos);
    esp_log_level_set("*", ESP_LOG_DEBUG);
    ESP_LOGE("sdmmc_cmd", "sdmmc retry");  // at debug: kept, relabelled
    logs = get("/api/logs").body;
    EXPECT_TRUE(logs.find("sdmmc retry") != std::string::npos);
    for (int i = 0; i < 400; ++i)  // more than the ring holds
        ESP_LOGI("fill", "line %03d of a long burst of log output to wrap the ring", i);
    logs = get("/api/logs").body;
    EXPECT_TRUE(logs.find("line 399") != std::string::npos);
    EXPECT_TRUE(logs.find("line 000") == std::string::npos);  // overwritten
    esp_log_level_set("*", ESP_LOG_INFO);
}

TEST(loglevel_accepts_every_level) {
    for (const char* l : { "none", "error", "warn", "info", "debug", "verbose" }) {
        EXPECT_EQ(post("/api/loglevel", std::string("{\"level\":\"") + l + "\"}").status, 200);
    }
    EXPECT_EQ(shim::log_level(), ESP_LOG_VERBOSE);
    post("/api/loglevel", "{\"level\":\"info\"}");
}

// A frozen UI task (screen + knob) shows over HTTP, no UART needed.
TEST(diag_reports_the_ui_task_health) {
    fake::modules().ui_loop_age_ms = 42;
    fake::modules().display_stalls = 3;
    Json d(get("/api/diag").body);
    const cJSON* u = d["ui"];
    EXPECT_EQ(cJSON_GetObjectItem(u, "loop_age_ms")->valueint, 42);
    EXPECT_EQ(cJSON_GetObjectItem(u, "display_stalls")->valueint, 3);
}

TEST(diag_names_every_reset_reason) {
    const int reasons[]    = { ESP_RST_EXT,      ESP_RST_SW,     ESP_RST_PANIC,     ESP_RST_INT_WDT,
                               ESP_RST_TASK_WDT, ESP_RST_WDT,    ESP_RST_DEEPSLEEP, ESP_RST_BROWNOUT,
                               ESP_RST_SDIO,     ESP_RST_UNKNOWN };
    const char* expected[] = { "external", "software",   "panic",    "int-wdt", "task-wdt",
                               "wdt",      "deep-sleep", "brownout", "sdio" };
    for (size_t i = 0; i < sizeof(reasons) / sizeof(reasons[0]); ++i) {
        shim::set_reset_reason(reasons[i]);
        const std::string body = get("/api/diag").body;
        if (i < sizeof(expected) / sizeof(expected[0]))
            EXPECT_TRUE(body.find(std::string("\"") + expected[i] + "\"") != std::string::npos);
    }
    shim::set_reset_reason(ESP_RST_POWERON);
}

TEST(global_post_sets_network_display_failsafe_and_services) {
    const auto before = config::get_global();
    ::fake::reset_net();
    Json r(post("/api/global",
                "{\"dhcp\":0,\"ip\":\"10.1.2.3\",\"mask\":\"255.255.0.0\",\"gw\":\"10.1.0.1\","
                "\"long_name\":\"A long name\",\"tft_brightness\":55,\"tft_dim_delay_s\":80,"
                "\"failsafe_scene\":1,\"failsafe_color\":\"#102030\",\"sacn_enabled\":1,"
                "\"fpp_remote\":true,\"follow_live\":true}")
               .body);
    // Applied live: the answer says where the box now is.
    EXPECT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(r["network"], "applied")));
    EXPECT_TRUE(cJSON_IsFalse(cJSON_GetObjectItem(r["network"], "dhcp")));
    EXPECT_STREQ(cJSON_GetObjectItem(r["network"], "ip")->valuestring, "10.1.2.3");
    EXPECT_EQ(::fake::net().applies, 1);
    EXPECT_EQ(::fake::net().last_ip, 0x0A010203u);
    const auto& g = config::get_global();
    EXPECT_FALSE(g.use_dhcp);
    EXPECT_EQ(g.static_ip, 0x0A010203u);
    EXPECT_EQ(g.static_mask, 0xFFFF0000u);
    EXPECT_EQ(g.static_gateway, 0x0A010001u);
    EXPECT_STREQ(g.long_name, "A long name");
    EXPECT_EQ(g.tft_brightness, 55);
    EXPECT_EQ(g.tft_dim_delay_s, 80);
    EXPECT_EQ(g.failsafe_scene, 1);
    EXPECT_EQ(g.failsafe_g, 0x20);
    EXPECT_TRUE(sacn::is_running());
    EXPECT_TRUE(::fake::modules().fpp_running);
    EXPECT_TRUE(g.follow_live);
    // Said in the status too: the page that leads needs no more than that.
    EXPECT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(Json(get("/api/status").body)["show"], "follow")));
    Json r2(
        post("/api/global", "{\"sacn_enabled\":false,\"fpp_remote\":false,\"follow_live\":false}")
            .body);
    EXPECT_FALSE(g.follow_live);
    EXPECT_TRUE(r2["network"] == nullptr);  // nothing of the network changed
    EXPECT_EQ(::fake::net().applies, 1);
    shim::run_task("sacn_rx");  // the stopped task runs to its end
    EXPECT_FALSE(sacn::is_running());
    EXPECT_FALSE(::fake::modules().fpp_running);
    // Back on DHCP: applied too, nowhere known to reconnect to.
    Json r3(post("/api/global", "{\"dhcp\":1}").body);
    EXPECT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(r3["network"], "dhcp")));
    EXPECT_TRUE(cJSON_IsNull(cJSON_GetObjectItem(r3["network"], "ip")));
    EXPECT_EQ(::fake::net().applies, 2);
    EXPECT_TRUE(::fake::net().last_dhcp);
    EXPECT_EQ(post("/api/global", "{\"ip\":\"1.2.3\"}").status, 400);
    EXPECT_EQ(::fake::net().applies, 2);  // refused: not applied
    // A restore that brings another address applies it as well; one that
    // leaves the network alone does not.
    Json r4(post("/api/restore", "{\"global\":{\"dhcp\":false,\"ip\":\"10.9.8.7\"}}").body);
    EXPECT_STREQ(cJSON_GetObjectItem(r4["network"], "ip")->valuestring, "10.9.8.7");
    EXPECT_EQ(::fake::net().applies, 3);
    Json r5(post("/api/restore", "{\"global\":{\"long_name\":\"same box\"}}").body);
    EXPECT_TRUE(r5["network"] == nullptr);
    EXPECT_EQ(::fake::net().applies, 3);
    EXPECT_EQ(post("/api/global", "{\"mask\":\"x\"}").status, 400);
    EXPECT_EQ(post("/api/global", "{\"gw\":\"300.1.1.1\"}").status, 400);
    config::set_global(before);
}

TEST(channel_post_colour_order_and_numeric_bools) {
    EXPECT_EQ(post("/api/channel/4", "{\"color_order\":\"BGR\",\"fixtures\":[{\"first\":1,"
                                     "\"count\":8,\"reversed\":1}]}")
                  .status,
              200);
    EXPECT_TRUE(config::get_channel(4).color_order == led::ColorOrder::BGR);
    EXPECT_TRUE(config::get_channel(4).fixtures[0].reversed);
    EXPECT_EQ(post("/api/channel/4", "{\"color_order\":\"XYZ\"}").status, 400);
    // A W order wants a 4-channel protocol, in the same POST or before it.
    const auto proto = config::get_channel(4).protocol;
    EXPECT_EQ(post("/api/channel/4", "{\"protocol\":\"WS2815\",\"color_order\":\"WRGB\"}").status,
              400);
    EXPECT_EQ(post("/api/channel/4", "{\"protocol\":\"WS2814\",\"color_order\":\"WRGB\"}").status,
              200);
    EXPECT_TRUE(config::get_channel(4).color_order == led::ColorOrder::WRGB);
    EXPECT_EQ(post("/api/channel/4", "{\"protocol\":\"WS2815\"}").status, 200);
    EXPECT_TRUE(config::get_channel(4).color_order == led::ColorOrder::RGB);
    post("/api/channel/4", "{\"invert\":false}");
    config::ChannelConfig c = config::get_channel(4);
    c.protocol              = proto;
    config::set_channel(4, c);
}

// A backup of before the split (backup_version < 3, or none) meant the manual
// strobe by "shutter"; today's means the pro shutter.
TEST(restore_reads_an_older_shutter_as_the_strobe) {
    const auto saved = config::get_profiles();
    const char* body = "{\"backup_version\":%d,\"profiles\":[{\"name\":\"Bar\",\"slots\":[{\"fn\":"
                       "\"dimmer\"},{\"fn\":\"shutter\"}]}]}";
    char buf[192];
    std::snprintf(buf, sizeof(buf), body, 2);
    EXPECT_EQ(post("/api/restore", buf).status, 200);
    EXPECT_EQ(config::get_profiles().profiles[0].slots[1].fn,
              static_cast<uint8_t>(config::FixFn::Strobe));
    std::snprintf(buf, sizeof(buf), body, 3);
    EXPECT_EQ(post("/api/restore", buf).status, 200);
    EXPECT_EQ(config::get_profiles().profiles[0].slots[1].fn,
              static_cast<uint8_t>(config::FixFn::Shutter));
    // The editor (POST /api/profiles) speaks today's names.
    EXPECT_EQ(post("/api/profiles", "{\"profiles\":[{\"name\":\"Bar\",\"slots\":[{\"fn\":"
                                    "\"strobe\"},{\"fn\":\"shutter\"}]}]}")
                  .status,
              200);
    EXPECT_EQ(config::get_profiles().profiles[0].slots[0].fn,
              static_cast<uint8_t>(config::FixFn::Strobe));
    EXPECT_EQ(config::get_profiles().profiles[0].slots[1].fn,
              static_cast<uint8_t>(config::FixFn::Shutter));
    config::set_profiles(saved);
}

TEST(a_restore_replaces_the_lists_it_has) {
    const std::string backup = get("/api/backup").body;
    Json want(backup);
    EXPECT_EQ(want["backup_version"]->valueint, 4);
    EXPECT_EQ(post("/api/restore", "{\"effects\":[{\"name\":\"Only\"}]}").status, 200);
    EXPECT_EQ(config::num_effects(), 1);
    EXPECT_EQ(config::get_effect(0).num_colors, 1);
    // A bad part leaves its scene bare, a bad field its trigger: their place is kept.
    EXPECT_EQ(post("/api/restore", "{\"effects\":[],\"scenes\":[{\"name\":\"Bare\","
                                   "\"parts\":[{\"group\":1}]},{\"name\":\"Good\",\"parts\":["
                                   "{\"effect\":-1}]}],\"triggers\":[{\"mode\":\"twice\"},"
                                   "{\"name\":\"Good\"}]}")
                  .status,
              200);
    EXPECT_EQ(config::num_scenes(), 2);
    EXPECT_EQ(config::get_scene(0).num_parts, 0);
    EXPECT_EQ(config::get_scene(1).num_parts, 1);
    EXPECT_EQ(config::num_triggers(), 2);
    EXPECT_STREQ(config::get_trigger(1).name, "Good");
    // A part as it was when scenes played on outputs: everywhere.
    EXPECT_EQ(post("/api/restore", "{\"scenes\":[{\"name\":\"Old\",\"mask\":15,\"parts\":["
                                   "{\"mask\":15,\"group\":-1,\"effect\":-1}]}]}")
                  .status,
              200);
    EXPECT_EQ(config::get_scene(0).parts[0].row, config::kRowEverything);
    EXPECT_EQ(post("/api/restore", backup).status, 200);
    Json back(get("/api/backup").body);
    for (const char* list : { "effects", "palettes", "scenes", "triggers" })
        EXPECT_TRUE(cJSON_Compare(back[list], want[list], true));
}

TEST(fseq_upload_rejects_before_touching_the_card) {
    fseq::fake::set(fseq::Status::Idle, 0);
    ::fake::modules().sd_mounted = false;
    EXPECT_EQ(post("/api/fseq/upload?name=show.fseq", "data").status, 500);  // no SD card
    ::fake::modules().sd_mounted = true;
    EXPECT_EQ(post("/api/fseq/upload", "data").status, 400);                   // no name
    EXPECT_EQ(post("/api/fseq/upload?name=..%2Fx.fseq", "data").status, 400);  // traversal
    EXPECT_EQ(post("/api/fseq/upload?name=show.txt", "data").status, 400);
    EXPECT_EQ(post("/api/fseq/upload?name=show+2.fseq", "").status, 400);  // empty body
    EXPECT_EQ(post("/api/fseq/play", "{}").status, 400);                   // missing filename
}

// play takes the same names upload writes: nothing that leaves the mount root,
// nothing truncated into another file's name; a fragmented body still parses.
TEST(osc_and_the_priorities_are_set_shown_and_restored) {
    Json before(get("/api/config").body);
    EXPECT_TRUE(cJSON_IsFalse(cJSON_GetObjectItem(before["global"], "osc_enabled")));
    EXPECT_EQ(cJSON_GetObjectItem(before["global"], "osc_port")->valueint, 8000);
    EXPECT_STREQ(cJSON_GetObjectItem(before["global"], "priority")->valuestring, "dmx,osc,pixels");
    EXPECT_EQ(post("/api/global", "{\"osc_enabled\":true,\"osc_port\":7001,"
                                  "\"priority\":\"osc,dmx,pixels\"}")
                  .status,
              200);
    EXPECT_TRUE(osc::is_running());
    EXPECT_TRUE(shim::task_created("osc_rx"));
    Json st(get("/api/status").body);
    EXPECT_TRUE(cJSON_IsTrue(st["osc_running"]));
    EXPECT_EQ(st["osc_rx"]->valueint, 0);
    EXPECT_EQ(st["osc_refused"]->valueint, 0);
    EXPECT_EQ(cJSON_GetObjectItem(Json(get("/api/diag").body)["rx"], "osc_rx")->valueint, 0);
    Json after(get("/api/config").body);
    EXPECT_EQ(cJSON_GetObjectItem(after["global"], "osc_port")->valueint, 7001);
    EXPECT_STREQ(cJSON_GetObjectItem(after["global"], "priority")->valuestring, "osc,dmx,pixels");
    EXPECT_EQ(post("/api/global", "{\"priority\":\"desk\"}").status, 400);
    EXPECT_EQ(config::get_global().priority, 1);
    // A backup brings them back, the receiver with them.
    EXPECT_EQ(post("/api/restore", "{\"global\":{\"osc_enabled\":false,\"osc_port\":8000,"
                                   "\"priority\":\"dmx,osc,pixels\"}}")
                  .status,
              200);
    EXPECT_FALSE(osc::is_running());
    EXPECT_EQ(config::get_global().priority, 0);
    EXPECT_EQ(post("/api/restore", "{\"global\":{\"osc_enabled\":true}}").status, 200);
    EXPECT_TRUE(osc::is_running());
    post("/api/global", "{\"osc_enabled\":false}");
    shim::run_task("osc_rx");
}

TEST(ip_fallback_is_set_shown_and_restored) {
    EXPECT_EQ(post("/api/global", "{\"ip_fallback\":\"artnet\"}").status, 200);
    EXPECT_EQ(config::get_global().ip_fallback, config::kIpFallbackArtnet);
    Json c(get("/api/config").body);
    EXPECT_STREQ(cJSON_GetObjectItemCaseSensitive(c["global"], "ip_fallback")->valuestring,
                 "artnet");
    EXPECT_EQ(post("/api/global", "{\"ip_fallback\":\"10.x\"}").status, 400);
    const std::string backup = get("/api/backup").body;
    EXPECT_EQ(post("/api/global", "{\"ip_fallback\":\"linklocal\"}").status, 200);
    EXPECT_EQ(post("/api/restore", backup).status, 200);
    EXPECT_EQ(config::get_global().ip_fallback, config::kIpFallbackArtnet);
    post("/api/global", "{\"ip_fallback\":\"linklocal\"}");
}

TEST(fseq_playlist_round_trips_and_validates) {
    EXPECT_EQ(post("/api/fseq/playlist",
                   "{\"loop\":true,\"autostart\":true,\"items\":[{\"name\":\"intro.fseq\","
                   "\"repeat\":2},{\"name\":\"show.fseq\"}]}")
                  .status,
              200);
    const auto& p = config::get_playlist();
    EXPECT_EQ(p.count, 2);
    EXPECT_EQ(p.loop, 1);
    EXPECT_EQ(p.autostart, 1);
    EXPECT_STREQ(p.items[0].name, "intro.fseq");
    EXPECT_EQ(p.items[0].repeat, 2);
    EXPECT_EQ(p.items[1].repeat, 1);  // default
    Json g(get("/api/fseq/playlist").body);
    EXPECT_EQ(cJSON_GetArraySize(g["items"]), 2);
    EXPECT_TRUE(cJSON_IsTrue(g["loop"]));
    // Partial update: the list stays.
    EXPECT_EQ(post("/api/fseq/playlist", "{\"autostart\":false}").status, 200);
    EXPECT_EQ(config::get_playlist().count, 2);
    EXPECT_EQ(config::get_playlist().autostart, 0);
    // Refused bodies change nothing.
    for (const char* bad : { "{\"loop\":1}", "{\"autostart\":\"yes\"}", "{\"items\":{}}",
                             "{\"items\":[{\"name\":\"../x.fseq\"}]}", "{\"items\":[{\"name\":7}]}",
                             "{\"items\":[{\"name\":\"a.fseq\",\"repeat\":0}]}", "[1]", "nope" })
        EXPECT_EQ(post("/api/fseq/playlist", bad).status, 400);
    std::string many = "{\"items\":[";
    for (int i = 0; i < 17; ++i)
        many += std::string(i ? "," : "") + "{\"name\":\"f" + std::to_string(i) + ".fseq\"}";
    EXPECT_EQ(post("/api/fseq/playlist", many + "]}").status, 400);
    EXPECT_EQ(config::get_playlist().count, 2);
    // Play it, or a file in a loop.
    const int starts = ::fake::modules().playlist_starts;
    EXPECT_EQ(post("/api/fseq/play", "{\"playlist\":true}").status, 200);
    EXPECT_EQ(::fake::modules().playlist_starts, starts + 1);
    EXPECT_EQ(post("/api/fseq/play", "{\"filename\":\"show.fseq\",\"loop\":true}").status, 200);
    EXPECT_TRUE(::fake::modules().fseq_loop);
    EXPECT_EQ(post("/api/fseq/play", "{\"filename\":\"show.fseq\",\"loop\":\"y\"}").status, 400);
    Json st(get("/api/status").body);
    EXPECT_TRUE(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(st["fseq"], "loop")));
    // In the backup, and restored all or nothing.
    const std::string backup = get("/api/backup").body;
    EXPECT_TRUE(backup.find("\"playlist\"") != std::string::npos);
    config::set_playlist(config::FseqPlaylist{});
    EXPECT_EQ(post("/api/restore", backup).status, 200);
    EXPECT_EQ(config::get_playlist().count, 2);
    std::string bad = backup;
    bad.replace(bad.find("intro.fseq"), 10, "../x.fseq!");
    config::set_playlist(config::FseqPlaylist{});
    EXPECT_EQ(post("/api/restore", bad).status, 200);
    EXPECT_EQ(config::get_playlist().count, 0);
    EXPECT_EQ(post("/api/fseq/play", "{\"playlist\":true}").status, 409);  // empty
    ::fake::modules().fseq_loop = false;
}

TEST(fseq_play_refuses_names_outside_the_card_root) {
    for (const char* bad :
         { "../etc/x.fseq", "dir/x.fseq", "..\\\\x.fseq", ".hidden.fseq", "show.txt", "" }) {
        const std::string body = std::string("{\"filename\":\"") + bad + "\"}";
        EXPECT_EQ(post("/api/fseq/play", body).status, 400);
    }
    const std::string longname(fseq::kMaxNameLen + 4, 'a');
    EXPECT_EQ(post("/api/fseq/play", "{\"filename\":\"" + longname + ".fseq\"}").status, 400);
    EXPECT_EQ(post("/api/fseq/play", "{\"filename\":42}").status, 400);
    EXPECT_EQ(post("/api/fseq/play", "not json").status, 400);
    shim::http_recv_chunk(5);  // the body arrives in 5-byte pieces
    EXPECT_EQ(post("/api/fseq/play", "{\"filename\":\"show.fseq\"}").status, 200);
    shim::http_recv_chunk(0);
    EXPECT_TRUE(::fake::modules().fseq_started == "show.fseq");
}

TEST(peers_fall_back_to_the_instance_name) {
    shim::mdns_reset();
    shim::mdns_add_peer("anon-box", 0xC0A80244, "pixfrog", nullptr, nullptr);
    shim::mdns_add_peer("", 0xC0A80245, "pixfrog", nullptr, nullptr);
    run_hub(1);
    const std::string body = get("/api/peers").body;
    EXPECT_TRUE(body.find("\"anon-box\"") != std::string::npos);
    EXPECT_TRUE(body.find("\"name\":\"pixfrog\"") != std::string::npos);
    shim::mdns_reset();
}

// A search holds its task for 750 ms, and the server answers one request at a
// time: it reads what the background search found last, and searches nothing.
TEST(peers_are_answered_without_a_search) {
    shim::mdns_reset();
    shim::mdns_add_peer("rig-b", 0xC0A80233, "pixfrog", "rig-b", "v1");
    run_hub(1);
    const uint32_t before = shim::mdns_queries();
    for (int i = 0; i < 4; ++i) {
        shim::advance_ms(10'000);
        Json peers(get("/api/peers").body);
        EXPECT_EQ(cJSON_GetArraySize(peers.j), 2);
    }
    EXPECT_EQ(shim::mdns_queries(), before);
    shim::mdns_reset();  // the box is off: gone at the next search
    run_hub(16);
    EXPECT_TRUE(shim::mdns_queries() > before);
    Json alone(get("/api/peers").body);
    EXPECT_EQ(cJSON_GetArraySize(alone.j), 1);
}

// The list an open page asks for every 2 s is searched as often; with no page,
// the network is left alone.
namespace {
int g_hub_s, g_box_on, g_box_seen;
void open_page_tick() {
    ++g_hub_s;
    if (g_hub_s == g_box_on) shim::mdns_add_peer("rig-b", 0xC0A80233, "pixfrog", "rig-b", "v1");
    if (g_hub_s % 2) return;
    Json peers(get("/api/peers").body);
    if (!g_box_seen && cJSON_GetArraySize(peers.j) == 2) g_box_seen = g_hub_s;
}
}  // namespace

TEST(a_box_switched_on_shows_within_seconds_on_an_open_page) {
    for (const int on : { 20, 21, 22, 23 }) {
        shim::mdns_reset();
        g_hub_s = g_box_seen = 0;
        g_box_on             = on;
        shim::run_task_for("web_hub", 40, open_page_tick, true);
        EXPECT_TRUE(g_box_seen >= on);
        EXPECT_TRUE(g_box_seen - on <= 4);  // and a search lasts 750 ms
    }
    shim::advance_ms(10'000);  // the page is closed
    const uint32_t before = shim::mdns_queries();
    run_hub(60);
    EXPECT_TRUE(shim::mdns_queries() - before <= 5);
    shim::mdns_reset();
}

TEST(server_restart_and_start_failures) {
    web::stop();
    EXPECT_FALSE(web::is_running());
    web::stop();  // twice is harmless
    shim::fail_next(shim::Fault::HttpdStart);
    web::start();
    EXPECT_FALSE(web::is_running());
    shim::fail_next(shim::Fault::MdnsInit);
    web::start();  // up without mDNS
    EXPECT_TRUE(web::is_running());
    web::stop();
    web::start();
    EXPECT_TRUE(web::is_running());
}

TEST(fseq_upload_writes_the_file_and_handles_card_errors) {
    char tmpl[]           = "/tmp/pixfrog-web-sd-XXXXXX";
    const std::string dir = mkdtemp(tmpl);
    shim::sd_root(dir);
    ::fake::modules().sd_mounted = true;
    const std::string body(3000, 'Q');  // several receive chunks
    EXPECT_EQ(post("/api/fseq/upload?name=show%201.fseq", body).status, 200);
    FILE* f = fopen((dir + "/show 1.fseq").c_str(), "rb");
    EXPECT_TRUE(f != nullptr);
    if (f) {
        std::fseek(f, 0, SEEK_END);
        EXPECT_EQ(std::ftell(f), 3000);
        std::fclose(f);
    }
    // Re-uploading the file being played stops it first, then replaces it.
    ::fake::modules().fseq_started = "show 1.fseq";
    EXPECT_EQ(post("/api/fseq/upload?name=show+1.fseq", "new").status, 200);
    EXPECT_TRUE(::fake::modules().fseq_stopped);
    // 36 characters, 68 once in the address: the limit is on the name itself.
    EXPECT_EQ(post("/api/fseq/upload?name=For%C3%AAt%20enchant%C3%A9e%20%C3%A0%20No%C3%ABl%20-%20"
                   "acte%202.fseq",
                   "abc")
                  .status,
              200);
    EXPECT_EQ(access((dir + "/Forêt enchantée à Noël - acte 2.fseq").c_str(), F_OK), 0);
    EXPECT_EQ(
        post(("/api/fseq/upload?name=" + std::string(59, 'n') + ".fseq").c_str(), "abc").status,
        400);  // 64 bytes: one too many
    // A directory where the file should go: the rename fails, nothing is left.
    mkdir((dir + "/dir.fseq").c_str(), 0700);
    mkdir((dir + "/dir.fseq/x").c_str(), 0700);
    EXPECT_EQ(post("/api/fseq/upload?name=dir.fseq", "abc").status, 500);
    // The card's directory gone: the temporary file cannot be created.
    shim::sd_root(dir + "/missing");
    EXPECT_EQ(post("/api/fseq/upload?name=x.fseq", "abc").status, 500);
    shim::sd_root("");
}

// ── pixfrog.local with several boxes (hub_election.h + web_hub task) ───────

namespace {
// A clean roster: every sibling a previous case left behind has expired.
void hub_fresh() {
    shim::mdns_reset();
    shim::advance_ms(60'000);
    run_hub(1);
}
constexpr uint32_t kSelfIp = 0xC0A80232;
}  // namespace

TEST(hub_election_prefers_the_marked_box_then_the_lowest_mac) {
    using web::hub::Candidate;
    const Candidate low{ { 0, 0, 0, 0, 0, 1 }, false }, high{ { 0, 0, 0, 0, 0, 9 }, false },
        high_pref{ { 0, 0, 0, 0, 0, 9 }, true };
    EXPECT_TRUE(web::hub::outranks(low, high));
    EXPECT_FALSE(web::hub::outranks(high, low));
    EXPECT_TRUE(web::hub::outranks(high_pref, low));
    EXPECT_FALSE(web::hub::outranks(low, low));  // a tie is no win: one holder

    uint8_t mac[6];
    EXPECT_TRUE(web::hub::parse_mac("30EDa0123456", mac));
    EXPECT_EQ(mac[0], 0x30);
    EXPECT_EQ(mac[5], 0x56);
    EXPECT_FALSE(web::hub::parse_mac("30eda012345", mac));
    EXPECT_FALSE(web::hub::parse_mac("30eda012345g", mac));
    EXPECT_FALSE(web::hub::parse_mac(nullptr, mac));
    char host[web::hub::kHostnameMax];
    web::hub::hostname_for(mac, host, sizeof(host));
    EXPECT_STREQ(host, "pixfrog-3456");
}

TEST(roster_keeps_a_sibling_through_a_missed_browse_then_forgets_it) {
    web::hub::Roster r;
    const web::hub::Candidate self{ { 0, 0, 0, 0, 0, 5 }, false },
        sib{ { 0, 0, 0, 0, 0, 1 }, false };
    EXPECT_TRUE(r.holds_alias(self, 0));
    r.saw(sib, 1000);
    EXPECT_FALSE(r.holds_alias(self, 1000));
    EXPECT_FALSE(r.holds_alias(self, 1000 + web::hub::kPeerTtlMs));  // still within the TTL
    EXPECT_EQ(r.live(1000 + web::hub::kPeerTtlMs), 1u);
    EXPECT_TRUE(r.holds_alias(self, 1001 + web::hub::kPeerTtlMs));  // gone silent
    EXPECT_EQ(r.live(1001 + web::hub::kPeerTtlMs), 0u);
    r.saw(self, 2000);  // our own answer never outranks us
    EXPECT_TRUE(r.holds_alias(self, 2000));
    // A full roster replaces its stalest entry.
    for (uint8_t i = 0; i < web::hub::kMaxPeers + 2; ++i)
        r.saw({ { 1, 0, 0, 0, 0, i }, false }, 3000 + i);
    EXPECT_EQ(r.live(3000 + web::hub::kMaxPeers + 2), web::hub::kMaxPeers);
}

TEST(a_lone_box_has_its_own_name_and_answers_pixfrog_local) {
    hub_fresh();
    EXPECT_TRUE(shim::task_created("web_hub"));
    EXPECT_TRUE(shim::mdns_hostname() == "pixfrog-3456");
    EXPECT_TRUE(shim::mdns_txt("mac") == "30eda0123456");
    EXPECT_TRUE(shim::mdns_txt("hub") == "0");
    EXPECT_TRUE(shim::mdns_txt("product") == "pixfrog");
    EXPECT_EQ(shim::mdns_delegate_ip("pixfrog"), kSelfIp);
    Json s(get("/api/status").body);
    EXPECT_STREQ(s["host"]->valuestring, "pixfrog-3456");
    EXPECT_TRUE(cJSON_IsTrue(s["alias"]));
    EXPECT_EQ(s["siblings"]->valueint, 0);
}

TEST(a_lower_mac_sibling_takes_pixfrog_local_until_it_goes_silent) {
    hub_fresh();
    shim::mdns_add_peer("rig-a", 0xC0A80233, "pixfrog", "rig-a", "v1", "30eda0000001", "0");
    shim::mdns_add_peer("old-box", 0xC0A80234, "pixfrog", "old", "v0");  // no MAC: no vote
    run_hub(16);                                                         // the next browse
    EXPECT_EQ(shim::mdns_delegate_ip("pixfrog"), 0u);
    Json s(get("/api/status").body);
    EXPECT_FALSE(cJSON_IsTrue(s["alias"]));
    EXPECT_EQ(s["siblings"]->valueint, 1);

    Json peers(get("/api/peers").body);
    EXPECT_EQ(cJSON_GetArraySize(peers.j), 3);
    const cJSON* me  = cJSON_GetArrayItem(peers.j, 0);
    const cJSON* sib = cJSON_GetArrayItem(peers.j, 1);
    const cJSON* old = cJSON_GetArrayItem(peers.j, 2);
    EXPECT_STREQ(cJSON_GetObjectItem(me, "host")->valuestring, "pixfrog-3456");
    EXPECT_STREQ(cJSON_GetObjectItem(sib, "host")->valuestring, "pixfrog-0001");
    EXPECT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(sib, "alias")));
    EXPECT_TRUE(cJSON_GetObjectItem(me, "alias") == nullptr);
    EXPECT_TRUE(cJSON_GetObjectItem(old, "host") == nullptr);

    shim::mdns_reset();  // the holder dies (last seen at most 22 s ago)
    run_hub(10);
    EXPECT_EQ(shim::mdns_delegate_ip("pixfrog"), 0u);  // a missed browse is not enough
    run_hub(50);
    EXPECT_EQ(shim::mdns_delegate_ip("pixfrog"), kSelfIp);
}

TEST(the_preferred_box_holds_pixfrog_local_whatever_its_mac) {
    hub_fresh();
    shim::mdns_add_peer("rig-a", 0xC0A80233, "pixfrog", "rig-a", "v1", "30eda0000001", "0");
    run_hub(16);
    EXPECT_EQ(shim::mdns_delegate_ip("pixfrog"), 0u);
    EXPECT_TRUE(post("/api/global", "{\"hub_preferred\":true}").status == 200);
    Json c(get("/api/config").body);
    EXPECT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(c["global"], "hub_preferred")));
    run_hub(2);
    EXPECT_TRUE(shim::mdns_txt("hub") == "1");
    EXPECT_EQ(shim::mdns_delegate_ip("pixfrog"), kSelfIp);
    // Two preferred boxes: back to the lowest MAC among them.
    shim::mdns_reset();
    shim::mdns_add_peer("rig-a", 0xC0A80233, "pixfrog", "rig-a", "v1", "30eda0000001", "1");
    run_hub(16);
    EXPECT_EQ(shim::mdns_delegate_ip("pixfrog"), 0u);
    post("/api/global", "{\"hub_preferred\":false}");
    run_hub(1);
    EXPECT_TRUE(shim::mdns_txt("hub") == "0");
}

TEST(a_renamed_box_republishes_its_txt_name) {
    hub_fresh();
    post("/api/global", "{\"short_name\":\"Rack 2\"}");
    run_hub(1);
    EXPECT_TRUE(shim::mdns_txt("node") == "Rack 2");
}

// Kept last: it re-initialises the config store on a dead NVS.
TEST(status_tells_when_settings_no_longer_persist) {
    Json ok(get("/api/status").body);
    EXPECT_TRUE(cJSON_IsTrue(ok["persist_ok"]));
    shim::nvs_wipe();
    shim::nvs_fail_init(5);
    shim::nvs_fail_erase(5);
    config::init();
    Json bad(get("/api/status").body);
    EXPECT_TRUE(cJSON_IsFalse(bad["persist_ok"]));
    shim::nvs_fail_init(0);
    shim::nvs_fail_erase(0);
    shim::nvs_wipe();
    config::init();
}
