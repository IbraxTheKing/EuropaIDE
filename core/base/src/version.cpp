#include "europa/base/version.hpp"

#include <algorithm>
#include <charconv>
#include <vector>

namespace eu {
namespace {

bool is_digits(std::string_view s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

bool is_identifier(std::string_view s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-';
    });
}

std::vector<std::string_view> split(std::string_view s, char sep) {
    std::vector<std::string_view> parts;
    std::size_t start = 0;
    while (true) {
        const auto pos = s.find(sep, start);
        parts.push_back(s.substr(start, pos == std::string_view::npos ? std::string_view::npos : pos - start));
        if (pos == std::string_view::npos) break;
        start = pos + 1;
    }
    return parts;
}

Expected<std::uint64_t> parse_number(std::string_view s, std::string_view what) {
    if (!is_digits(s) || (s.size() > 1 && s.front() == '0')) {
        return make_error(ErrorCode::Parse, "composante " + std::string(what) + " invalide : '" + std::string(s) + "'");
    }
    std::uint64_t value = 0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), value);
    if (ec != std::errc{} || ptr != s.data() + s.size()) {
        return make_error(ErrorCode::Parse, "composante " + std::string(what) + " hors limites");
    }
    return value;
}

bool valid_dotted(std::string_view s, bool numeric_rules) {
    for (auto id : split(s, '.')) {
        if (!is_identifier(id)) return false;
        if (numeric_rules && is_digits(id) && id.size() > 1 && id.front() == '0') return false;
    }
    return true;
}

// Ordre des identifiants de pre-version (semver 2.0.0, regle 11).
std::strong_ordering compare_prerelease(std::string_view a, std::string_view b) {
    if (a == b) return std::strong_ordering::equal;
    if (a.empty()) return std::strong_ordering::greater;  // 1.0.0 > 1.0.0-alpha
    if (b.empty()) return std::strong_ordering::less;
    const auto pa = split(a, '.');
    const auto pb = split(b, '.');
    for (std::size_t i = 0; i < std::min(pa.size(), pb.size()); ++i) {
        const bool na = is_digits(pa[i]);
        const bool nb = is_digits(pb[i]);
        if (na && nb) {
            if (pa[i].size() != pb[i].size()) return pa[i].size() <=> pb[i].size();
            if (const auto c = pa[i].compare(pb[i]); c != 0) return c <=> 0;
        } else if (na != nb) {
            return na ? std::strong_ordering::less : std::strong_ordering::greater;
        } else if (const auto c = pa[i].compare(pb[i]); c != 0) {
            return c <=> 0;
        }
    }
    return pa.size() <=> pb.size();
}

}  // namespace

Expected<Version> Version::parse(std::string_view text) {
    Version v;
    if (const auto plus = text.find('+'); plus != std::string_view::npos) {
        v.build = std::string(text.substr(plus + 1));
        text = text.substr(0, plus);
        if (!valid_dotted(v.build, false)) return make_error(ErrorCode::Parse, "metadonnees de build invalides");
    }
    if (const auto dash = text.find('-'); dash != std::string_view::npos) {
        v.prerelease = std::string(text.substr(dash + 1));
        text = text.substr(0, dash);
        if (!valid_dotted(v.prerelease, true)) return make_error(ErrorCode::Parse, "pre-version invalide");
    }
    const auto parts = split(text, '.');
    if (parts.size() != 3) return make_error(ErrorCode::Parse, "format attendu : MAJEUR.MINEUR.CORRECTIF");

    auto major = parse_number(parts[0], "majeure");
    if (!major) return std::unexpected(major.error());
    auto minor = parse_number(parts[1], "mineure");
    if (!minor) return std::unexpected(minor.error());
    auto patch = parse_number(parts[2], "corrective");
    if (!patch) return std::unexpected(patch.error());

    v.major = *major;
    v.minor = *minor;
    v.patch = *patch;
    return v;
}

std::string Version::to_string() const {
    std::string out = std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch);
    if (!prerelease.empty()) out += "-" + prerelease;
    if (!build.empty()) out += "+" + build;
    return out;
}

std::strong_ordering operator<=>(const Version& a, const Version& b) {
    if (const auto c = a.major <=> b.major; c != 0) return c;
    if (const auto c = a.minor <=> b.minor; c != 0) return c;
    if (const auto c = a.patch <=> b.patch; c != 0) return c;
    return compare_prerelease(a.prerelease, b.prerelease);
}

}  // namespace eu
