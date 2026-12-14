#include "europa/mods/semver.hpp"

#include <charconv>
#include <vector>

namespace eu::mods {

namespace {

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

std::vector<std::string_view> split(std::string_view s, std::string_view sep) {
    std::vector<std::string_view> out;
    for (;;) {
        const auto p = s.find(sep);
        out.push_back(s.substr(0, p));
        if (p == std::string_view::npos) return out;
        s.remove_prefix(p + sep.size());
    }
}

// Version partielle : « 1 », « 1.x », « 1.2.* » ; `parts` = nombres fixes.
struct Partial {
    Version v;
    bool any = false;  // « * », « x » ou vide
};

std::optional<Partial> parse_partial(std::string_view text) {
    text = trim(text);
    if (text.starts_with('v') || text.starts_with('V')) text.remove_prefix(1);
    if (const auto cut = text.find_first_of("-+"); cut != std::string_view::npos) text = text.substr(0, cut);
    Partial p;
    if (text.empty() || text == "*" || text == "x" || text == "X") {
        p.any = true;
        return p;
    }
    int i = 0;
    for (auto part : split(text, ".")) {
        if (i >= 4) return std::nullopt;
        if (part == "x" || part == "X" || part == "*") break;
        long value = 0;
        auto [end, ec] = std::from_chars(part.data(), part.data() + part.size(), value);
        if (ec != std::errc() || end != part.data() + part.size() || part.empty()) return std::nullopt;
        p.v.n[static_cast<std::size_t>(i++)] = value;
    }
    p.v.parts = i;
    if (i == 0) p.any = true;
    return p;
}

// Plus petite version strictement au-dessus de toutes celles qui commencent
// par les `keep` premiers nombres de v.
Version bump(Version v, int keep) {
    if (keep <= 0) {
        v.n = {v.n[0] + 1, 0, 0, 0};
        return v;
    }
    const auto k = static_cast<std::size_t>(keep - 1);
    v.n[k] += 1;
    for (std::size_t j = k + 1; j < 4; ++j) v.n[j] = 0;
    return v;
}

struct Bound {
    enum class Op { Ge, Gt, Le, Lt, Eq } op;
    Version v;
    [[nodiscard]] bool test(const Version& x) const {
        switch (op) {
            case Op::Ge: return x >= v;
            case Op::Gt: return x > v;
            case Op::Le: return x <= v;
            case Op::Lt: return x < v;
            case Op::Eq: return x == v;
        }
        return false;
    }
};

// Un comparateur (« ^1.4 », « >=2 ») en bornes ; nullopt si illisible.
std::optional<std::vector<Bound>> comparator(std::string_view token) {
    using Op = Bound::Op;
    std::string_view op;
    for (std::string_view candidate : {">=", "<=", ">", "<", "=", "^", "~"}) {
        if (token.starts_with(candidate)) {
            op = candidate;
            break;
        }
    }
    auto p = parse_partial(token.substr(op.size()));
    if (!p) return std::nullopt;
    std::vector<Bound> out;
    if (p->any) {
        if (op == "<" ) out.push_back({Op::Lt, Version{}});  // rien
        return out;
    }
    const Version v = p->v;
    const int parts = v.parts;
    if (op == "^") {
        int keep = 1;
        while (keep < parts && v.n[static_cast<std::size_t>(keep - 1)] == 0) ++keep;
        out.push_back({Op::Ge, v});
        out.push_back({Op::Lt, bump(v, keep)});
    } else if (op == "~") {
        out.push_back({Op::Ge, v});
        out.push_back({Op::Lt, bump(v, parts >= 2 ? 2 : 1)});
    } else if (op == ">=") {
        out.push_back({Op::Ge, v});
    } else if (op == ">") {
        out.push_back(parts == 4 ? Bound{Op::Gt, v} : Bound{Op::Ge, bump(v, parts)});
    } else if (op == "<=") {
        out.push_back(parts == 4 ? Bound{Op::Le, v} : Bound{Op::Lt, bump(v, parts)});
    } else if (op == "<") {
        out.push_back({Op::Lt, v});
    } else if (parts >= 3) {  // « 1.2.3 » ou « =1.2.3 » : exacte (4e nombre libre si absent)
        if (parts == 4) {
            out.push_back({Op::Eq, v});
        } else {
            out.push_back({Op::Ge, v});
            out.push_back({Op::Lt, bump(v, parts)});
        }
    } else {  // « 1 », « 1.2 », « =1.2 » : 1.x, 1.2.x
        out.push_back({Op::Ge, v});
        out.push_back({Op::Lt, bump(v, parts)});
    }
    return out;
}

// Alternative : comparateurs separes par des espaces (« >= 1.2 » accepte).
std::optional<std::vector<Bound>> alternative(std::string_view text) {
    std::vector<std::string> tokens;
    std::string pending;
    for (auto raw : split(trim(text), " ")) {
        raw = trim(raw);
        if (raw.empty()) continue;
        if (raw.find_first_not_of("<>=^~") == std::string_view::npos) {
            pending += raw;  // operateur seul : colle au nombre suivant
            continue;
        }
        tokens.push_back(pending + std::string(raw));
        pending.clear();
    }
    if (!pending.empty()) return std::nullopt;
    std::vector<Bound> all;
    for (const auto& t : tokens) {
        auto b = comparator(t);
        if (!b) return std::nullopt;
        all.insert(all.end(), b->begin(), b->end());
    }
    return all;
}

}  // namespace

std::optional<Version> Version::parse(std::string_view text) {
    auto p = parse_partial(text);
    if (!p || p->any) return std::nullopt;
    return p->v;
}

std::string Version::str() const {
    std::string s;
    for (int i = 0; i < (parts == 0 ? 1 : parts); ++i) {
        if (i) s += '.';
        s += std::to_string(n[static_cast<std::size_t>(i)]);
    }
    return s;
}

bool valid_range(std::string_view range) {
    for (auto alt : split(range, "||")) {
        if (!alternative(alt)) return false;
    }
    return true;
}

bool satisfies(std::string_view version, std::string_view range) {
    const auto v = Version::parse(version);
    if (!v) return false;
    for (auto alt : split(range, "||")) {
        auto bounds = alternative(alt);
        if (!bounds) return false;
        bool ok = true;
        for (const auto& b : *bounds) ok = ok && b.test(*v);
        if (ok) return true;
    }
    return false;
}

}  // namespace eu::mods
