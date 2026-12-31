// Host-side unit tests for osc::parser (header-only pure code).

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "osc_parser.h"

using namespace pixfrog::osc::parser;
using Bytes = std::vector<uint8_t>;

static int g_pass = 0, g_fail = 0;

#define EXPECT_EQ(a, b)                                                                            \
    do {                                                                                           \
        long long va = static_cast<long long>(a);                                                  \
        long long vb = static_cast<long long>(b);                                                  \
        if (va == vb) {                                                                            \
            g_pass++;                                                                              \
        } else {                                                                                   \
            g_fail++;                                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s != %s (%lld vs %lld)\n", __FILE__, __LINE__, #a,  \
                         #b, va, vb);                                                              \
        }                                                                                          \
    } while (0)

#define EXPECT_TRUE(a)                                                                             \
    do {                                                                                           \
        if (a) {                                                                                   \
            g_pass++;                                                                              \
        } else {                                                                                   \
            g_fail++;                                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #a);                      \
        }                                                                                          \
    } while (0)

// ── Packet builders ─────────────────────────────────────────────────────────

static void put(Bytes& p, const std::string& s) {  // with its padding
    p.insert(p.end(), s.begin(), s.end());
    do
        p.push_back(0);
    while (p.size() % 4);
}
static void put32(Bytes& p, uint32_t v) {
    for (int shift = 24; shift >= 0; shift -= 8)
        p.push_back(static_cast<uint8_t>(v >> shift));
}
static uint32_t bits(float f) {
    uint32_t v;
    std::memcpy(&v, &f, sizeof(v));
    return v;
}
static Bytes message(const std::string& address, const std::string& types,
                     const std::vector<uint32_t>& words = {}) {
    Bytes p;
    put(p, address);
    put(p, "," + types);
    for (const uint32_t w : words)
        put32(p, w);
    return p;
}
static Bytes bundle(const std::vector<Bytes>& parts) {
    Bytes p;
    put(p, "#bundle");
    put32(p, 0);
    put32(p, 1);  // immediately
    for (const auto& part : parts) {
        put32(p, static_cast<uint32_t>(part.size()));
        p.insert(p.end(), part.begin(), part.end());
    }
    return p;
}
static bool parse(const Bytes& p, Message& m) {
    return parse_message(p.data(), p.size(), m);
}

// ── Messages ────────────────────────────────────────────────────────────────

static void test_every_type_of_argument() {
    Bytes p;
    put(p, "/a/b");
    put(p, ",ifTFNIrhd[s]");
    put32(p, static_cast<uint32_t>(-7));
    put32(p, bits(0.25f));
    put32(p, 0x11223344);
    put32(p, 0);  // h: 5
    put32(p, 5);
    put32(p, 0x3FE00000);  // d: 0.5
    put32(p, 0);
    put(p, "left out, being the ninth and more");
    Message m;
    EXPECT_TRUE(parse(p, m));
    EXPECT_TRUE(std::strcmp(m.address, "/a/b") == 0);
    EXPECT_EQ(m.num_args, kMaxArgs);
    EXPECT_TRUE(m.args[0].kind == Arg::Int && m.args[0].number == -7);
    EXPECT_TRUE(m.args[1].kind == Arg::Float && m.args[1].number == 0.25f);
    EXPECT_TRUE(m.args[2].kind == Arg::Bool && m.args[2].number == 1);
    EXPECT_TRUE(m.args[3].kind == Arg::Bool && m.args[3].number == 0);
    EXPECT_TRUE(m.args[4].kind == Arg::Nil && !m.args[4].is_number());
    EXPECT_TRUE(m.args[5].kind == Arg::Bool && m.args[5].number == 1);
    EXPECT_TRUE(m.args[6].kind == Arg::Colour);
    EXPECT_TRUE(m.args[6].rgb[0] == 0x11 && m.args[6].rgb[1] == 0x22 && m.args[6].rgb[2] == 0x33);
    EXPECT_TRUE(m.args[7].kind == Arg::Int && m.args[7].number == 5);
}

static void test_text_double_and_what_is_stepped_over() {
    Bytes p;
    put(p, "/x");
    put(p, ",dsbcmtS");
    put32(p, 0x3FE00000);
    put32(p, 0);
    put(p, "abcd");  // a whole word: its padding is one more
    put32(p, 5);     // a blob of five bytes, padded to eight
    put32(p, 0x01020304);
    put32(p, 0x05000000);
    put32(p, 'c');
    put32(p, 0x00903C40);
    put32(p, 0);
    put32(p, 1);
    put(p, "end");
    Message m;
    EXPECT_TRUE(parse(p, m));
    EXPECT_EQ(m.num_args, 7);
    EXPECT_TRUE(m.args[0].kind == Arg::Float && m.args[0].number == 0.5f);
    EXPECT_TRUE(m.args[1].kind == Arg::Text && std::strcmp(m.args[1].text, "abcd") == 0);
    EXPECT_TRUE(m.args[6].kind == Arg::Text && std::strcmp(m.args[6].text, "end") == 0);
}

static void test_messages_without_types_or_padding() {
    Bytes p;
    put(p, "/go");
    Message m;
    EXPECT_TRUE(parse(p, m));
    EXPECT_EQ(m.num_args, 0);
    const Bytes bare = { '/', 'g', 0 };  // its padding left out
    EXPECT_TRUE(parse(bare, m));
    EXPECT_TRUE(std::strcmp(m.address, "/g") == 0);
}

static void test_what_is_no_message() {
    Message m;
    EXPECT_TRUE(!parse({}, m));
    EXPECT_TRUE(!parse({ 'a', 0, 0, 0 }, m));
    EXPECT_TRUE(!parse({ '/', 'a', 'b', 'c' }, m));            // never ends
    EXPECT_TRUE(!parse({ '/', '\n', 0, 0 }, m));               // no letter
    EXPECT_TRUE(!parse({ '/', 'a', 0, 0, 'i', 0, 0, 0 }, m));  // no ","
    EXPECT_TRUE(!parse({ '/', 'a', 0, 0, ',', 'i', 'i', 'i' }, m));
    EXPECT_TRUE(!parse(message("/a", "Q", { 1 }), m));           // of nobody knows what length
    EXPECT_TRUE(!parse(message("/a", "f", { 0x7FC00000 }), m));  // no number
    EXPECT_TRUE(!parse(message("/a", "f", { 0x7F800000 }), m));  // infinite
    EXPECT_TRUE(!parse(message("/a", "d", { 0x7FF80000, 0 }), m));
    EXPECT_TRUE(!parse(message("/a", "d", { 0x7FE00000, 0 }), m));  // past a float
    EXPECT_TRUE(!parse(message("/a", "b", { 0xFFFFFFFF, 0 }), m));
    EXPECT_TRUE(!parse(message("/a", "b", { 5, 0 }), m));
    for (const char* type : { "i", "f", "r", "h", "d", "c", "m", "t", "b", "s" })
        EXPECT_TRUE(!parse(message("/a", type), m));  // cut short
}

// ── Bundles ─────────────────────────────────────────────────────────────────

static std::string walk(const Bytes& p, uint32_t* refused = nullptr) {
    std::string seen;
    const uint32_t n = each_message(p.data(), p.size(), [&](const Message& m) {
        seen += m.address;
        return std::strcmp(m.address, "/no") != 0;
    });
    if (refused) *refused = n;
    return seen;
}

static void test_bundles_in_order() {
    uint32_t refused = 0;
    const Bytes a = message("/a", "i", { 1 }), b = message("/b", ""), no = message("/no", "");
    EXPECT_TRUE(walk(a, &refused) == "/a" && refused == 0);
    EXPECT_TRUE(walk(bundle({}), &refused).empty() && refused == 0);
    EXPECT_TRUE(walk(bundle({ a, bundle({ b, no }), a }), &refused) == "/a/b/no/a");
    EXPECT_EQ(refused, 1);
    // A part that is no OSC leaves the others be; a size past the end ends it.
    EXPECT_TRUE(walk(bundle({ { 'x', 0, 0, 0 }, a }), &refused) == "/a" && refused == 1);
    Bytes cut = bundle({ a, b });
    cut.pop_back();
    EXPECT_TRUE(walk(cut, &refused) == "/a" && refused == 1);
    Bytes stub = bundle({ a });
    stub.push_back(0);
    EXPECT_TRUE(walk(stub, &refused) == "/a" && refused == 1);
    Bytes deep = a;
    for (int i = 0; i < kMaxDepth; ++i)
        deep = bundle({ deep });
    EXPECT_TRUE(walk(deep, &refused) == "/a" && refused == 0);
    EXPECT_TRUE(walk(bundle({ deep }), &refused).empty() && refused == 1);
}

// ── Addresses ───────────────────────────────────────────────────────────────

static void test_split() {
    const Path p = split("/pixfrog/scene/3");
    EXPECT_EQ(p.count, 3);
    EXPECT_TRUE(p.part[0] == "pixfrog" && p.part[2] == "3");
    EXPECT_EQ(split("/").count, 1);
    EXPECT_TRUE(split("/a//b").part[1].empty());
    EXPECT_EQ(split("/1/2/3/4/5/6/7/8").count, Path::kMost);
    EXPECT_EQ(split("/1/2/3/4/5/6/7/8/9/10").count, Path::kMost + 1);
}

static void test_names() {
    EXPECT_TRUE(same_name("front_WASH", "Front Wash"));
    EXPECT_TRUE(!same_name("front", "Front Wash"));
    EXPECT_TRUE(same_name("", ""));
}

static void test_patterns() {
    EXPECT_TRUE(fits("3", "3") && !fits("3", "4") && !fits("", "3") && !fits("3", "31"));
    EXPECT_TRUE(fits("*", "Top") && fits("t*", "Top") && fits("*p", "Top") && fits("*", ""));
    EXPECT_TRUE(!fits("*x", "Top") && fits("*o*", "Top") && fits("**", "Top"));
    EXPECT_TRUE(fits("*ab", "aab") && fits("a*b*c", "abxbyc") && !fits("a*b*c", "abxby"));
    EXPECT_TRUE(fits("?", "3") && !fits("?", "") && !fits("?", "31"));
    EXPECT_TRUE(fits("[1-3]", "2") && !fits("[1-3]", "4") && fits("[14]", "4"));
    EXPECT_TRUE(fits("[!1-3]", "4") && !fits("[!1-3]", "2"));
    EXPECT_TRUE(fits("[1-]", "-") && fits("[A-C]ar", "bar"));
    EXPECT_TRUE(!fits("[1", "1") && fits("[1", "[1"));  // unclosed: a letter like another
    EXPECT_TRUE(fits("{1,3}", "3") && !fits("{1,3}", "2") && fits("{top,bar}_2", "Bar 2"));
    EXPECT_TRUE(fits("1{0,}", "1") && fits("{1", "{1") && !fits("{}", "1"));
    EXPECT_TRUE(!fits("{" + std::string(80, 'a') + "}", "a"));
}

int main() {
    test_every_type_of_argument();
    test_text_double_and_what_is_stepped_over();
    test_messages_without_types_or_padding();
    test_what_is_no_message();
    test_bundles_in_order();
    test_split();
    test_names();
    test_patterns();

    std::printf("PASS=%d FAIL=%d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
