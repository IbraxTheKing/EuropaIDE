#pragma once

#include <compare>
#include <cstdint>
#include <string>
#include <string_view>

#include "europa/base/error.hpp"

namespace eu {

// Version semantique (semver 2.0.0). Les metadonnees de build (+...) sont
// conservees mais ignorees dans les comparaisons, comme le veut la norme.
struct Version {
    std::uint64_t major = 0;
    std::uint64_t minor = 0;
    std::uint64_t patch = 0;
    std::string prerelease;  // "beta.2", vide pour une version finale
    std::string build;       // "sha.5114f85", ignore dans les comparaisons

    [[nodiscard]] static Expected<Version> parse(std::string_view text);
    [[nodiscard]] std::string to_string() const;

    friend std::strong_ordering operator<=>(const Version& a, const Version& b);
    friend bool operator==(const Version& a, const Version& b) {
        return (a <=> b) == std::strong_ordering::equal;
    }
};

}  // namespace eu
