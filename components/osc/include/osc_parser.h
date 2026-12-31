// osc_parser — pure (header-only) decoding of OSC 1.0 packets: messages,
// bundles, address patterns. No IDF / lwIP / config_store deps; safe to include
// from host-side unit tests.
//
// On the wire everything is big endian and padded to 4 bytes:
//   message: address string, "," + one type letter per argument, the arguments
//   bundle : "#bundle\0", 8-byte time tag, then [int32 size, packet] …

#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace pixfrog::osc::parser {

constexpr size_t kMaxArgs = 8;  // those after are checked, and left out
constexpr int kMaxDepth   = 4;  // of bundles in bundles

struct Arg {
    enum Kind : uint8_t { Nil, Bool, Int, Float, Text, Colour };
    Kind kind        = Nil;
    float number     = 0;   // of a Bool, an Int or a Float
    const char* text = "";  // of a Text, in the packet
    uint8_t rgb[3]   = {};  // of a Colour, its alpha left out

    bool is_number() const { return kind == Bool || kind == Int || kind == Float; }
};

struct Message {
    const char* address = "";  // in the packet
    Arg args[kMaxArgs];
    uint8_t num_args = 0;
};

inline uint32_t be32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 |
           static_cast<uint32_t>(p[2]) << 8 | p[3];
}

// The string at `at`, which moves past its padding; nullptr when it does not end
// in the packet. The last one may lack its padding.
inline const char* read_string(const uint8_t* p, size_t len, size_t& at) {
    const void* end = at < len ? std::memchr(p + at, 0, len - at) : nullptr;
    if (!end) return nullptr;
    const auto* s = reinterpret_cast<const char*>(p + at);
    at            = (static_cast<size_t>(static_cast<const uint8_t*>(end) - p) / 4 + 1) * 4;
    if (at > len) at = len;
    return s;
}

// One argument of type `type` at `at`; false when it is cut short, no number,
// or of a type whose length nobody knows.
inline bool read_arg(char type, const uint8_t* p, size_t len, size_t& at, Arg& a) {
    const auto take = [&](size_t n) -> const uint8_t* {
        if (len - at < n) return nullptr;
        at += n;
        return p + at - n;
    };
    const uint8_t* v = nullptr;
    switch (type) {
    case 'T':
    case 'I':  // "infinitum": a button without a value
    case 'F':
        a.kind   = Arg::Bool;
        a.number = type == 'F' ? 0.f : 1.f;
        return true;
    case 'N': a.kind = Arg::Nil; return true;
    case 'i':
        if (!(v = take(4))) return false;
        a.kind   = Arg::Int;
        a.number = static_cast<float>(static_cast<int32_t>(be32(v)));
        return true;
    case 'h': {
        if (!(v = take(8))) return false;
        const uint64_t bits = static_cast<uint64_t>(be32(v)) << 32 | be32(v + 4);
        a.kind              = Arg::Int;
        a.number            = static_cast<float>(static_cast<int64_t>(bits));
        return true;
    }
    case 'f': {
        if (!(v = take(4))) return false;
        const uint32_t bits = be32(v);
        std::memcpy(&a.number, &bits, sizeof(bits));
        a.kind = Arg::Float;
        return std::isfinite(a.number);
    }
    case 'd': {
        if (!(v = take(8))) return false;
        const uint64_t bits = static_cast<uint64_t>(be32(v)) << 32 | be32(v + 4);
        double d            = 0;
        std::memcpy(&d, &bits, sizeof(bits));
        if (!(std::fabs(d) < 1e30)) return false;
        a.kind   = Arg::Float;
        a.number = static_cast<float>(d);
        return true;
    }
    case 's':
    case 'S':
        a.kind = Arg::Text;
        a.text = read_string(p, len, at);
        return a.text != nullptr;
    case 'r':
        if (!(v = take(4))) return false;
        a.kind = Arg::Colour;
        std::memcpy(a.rgb, v, sizeof(a.rgb));
        return true;
    // Nothing here asks for one of these: stepped over.
    case 'c':
    case 'm': return take(4) != nullptr;
    case 't': return take(8) != nullptr;
    case 'b': {
        if (!(v = take(4))) return false;
        const uint32_t n = be32(v);
        return n <= len - at && (n + 3) / 4 * 4 <= len - at && take((n + 3) / 4 * 4);
    }
    default: return false;
    }
}

inline bool parse_message(const uint8_t* p, size_t len, Message& m) {
    size_t at = 0;
    m         = Message{};
    if (len == 0 || p[0] != '/' || !(m.address = read_string(p, len, at))) return false;
    for (const char* c = m.address; *c; ++c)
        if (static_cast<uint8_t>(*c) < ' ') return false;
    if (at == len) return true;  // some old senders leave the types out with the arguments
    const char* types = p[at] == ',' ? read_string(p, len, at) : nullptr;
    if (!types) return false;
    while (*++types) {
        if (*types == '[' || *types == ']') continue;  // an array: its items, one by one
        Arg a;
        if (!read_arg(*types, p, len, at, a)) return false;
        if (m.num_args < kMaxArgs) m.args[m.num_args++] = a;
    }
    return true;
}

// fn(message) of a packet, in order, those of a bundle one after another; it
// returns whether it did it. How many were not, a part that is no OSC being one.
template <typename Fn>
inline uint32_t each_message(const uint8_t* p, size_t len, Fn&& fn, int depth = 0) {
    constexpr size_t kBundleHeader = 16;
    if (len < kBundleHeader || std::memcmp(p, "#bundle", 8) != 0) {
        Message m;
        return parse_message(p, len, m) && fn(m) ? 0 : 1;
    }
    if (depth == kMaxDepth) return 1;
    uint32_t refused = 0;
    for (size_t at = kBundleHeader; at < len;) {
        if (len - at < 4) return refused + 1;
        const uint32_t size  = be32(p + at);
        at                  += 4;
        if (size > len - at) return refused + 1;
        refused += each_message(p + at, size, fn, depth + 1);
        at      += size;
    }
    return refused;
}

// ── Addresses ────────────────────────────────────────────────────────────────

// Between its slashes: "/pixfrog/scene" is "pixfrog", "scene".
struct Path {
    static constexpr size_t kMost = 8;
    std::string_view part[kMost];
    size_t count = 0;  // kMost + 1 when there are more
};
inline Path split(std::string_view address) {
    Path path;
    while (!address.empty()) {
        address.remove_prefix(1);  // its slash
        const std::string_view part = address.substr(0, address.find('/'));
        if (path.count == Path::kMost) {
            ++path.count;
            break;
        }
        path.part[path.count++] = part;
        address.remove_prefix(part.size());
    }
    return path;
}

// In any case; an address holds no space, "_" stands for it.
inline char plain(char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c == '_' ? ' ' : c;
}
inline bool same_name(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (plain(a[i]) != plain(b[i])) return false;
    return true;
}

// `c` against what the pattern has at `at` — a letter, "?", "[a-c]" or "[!a]"
// —, which moves past it when it fits.
inline bool letter_fits(std::string_view pattern, size_t& at, char c) {
    if (at >= pattern.size()) return false;
    const size_t close = pattern[at] == '[' ? pattern.find(']', at) : pattern.npos;
    if (close == pattern.npos) {
        if (pattern[at] != '?' && plain(pattern[at]) != plain(c)) return false;
        ++at;
        return true;
    }
    size_t k         = at + 1;
    const bool other = k < close && pattern[k] == '!';
    bool in          = false;
    for (k += other; k < close; ++k) {
        const bool range = k + 2 < close && pattern[k + 1] == '-';
        const char last  = pattern[range ? k + 2 : k];
        in               = in || (plain(c) >= plain(pattern[k]) && plain(c) <= plain(last));
        if (range) k += 2;
    }
    if (in == other) return false;
    at = close + 1;
    return true;
}

inline bool glob(std::string_view pattern, std::string_view name) {
    size_t p = 0, n = 0;
    size_t star = pattern.npos, from = 0;  // the last "*", and where what it took ends
    while (n < name.size()) {
        if (p < pattern.size() && pattern[p] == '*') {
            star = ++p;
            from = n;
        } else if (letter_fits(pattern, p, name[n])) {
            ++n;
        } else if (star != pattern.npos) {
            p = star;
            n = ++from;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*')
        ++p;
    return p == pattern.size();
}

// A part of an address against a name: "*", "?", "[1-3]" and one "{Top,Bar}".
inline bool fits(std::string_view pattern, std::string_view name) {
    const size_t open  = pattern.find('{');
    const size_t close = open == pattern.npos ? open : pattern.find('}', open);
    if (close == pattern.npos) return glob(pattern, name);
    const std::string_view before = pattern.substr(0, open), after = pattern.substr(close + 1);
    std::string_view choices = pattern.substr(open + 1, close - open - 1);
    for (;;) {
        const size_t comma            = choices.find(',');
        const std::string_view choice = choices.substr(0, comma);
        char one[64];
        if (before.size() + choice.size() + after.size() <= sizeof(one)) {
            size_t n = 0;
            for (const std::string_view s : { before, choice, after }) {
                std::memcpy(one + n, s.data(), s.size());
                n += s.size();
            }
            if (glob({ one, n }, name)) return true;
        }
        if (comma == choices.npos) return false;
        choices.remove_prefix(comma + 1);
    }
}

}  // namespace pixfrog::osc::parser
