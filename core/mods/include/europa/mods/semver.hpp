#pragma once

// Versions et plages de versions des manifestes (engines, dependencies).
//
// Versions : 1 a 4 nombres (« 1.4 », « 0.2.0 », « 27.1.0.2 »), suffixe
// « -beta » ou « +build » accepte et ignore pour les comparaisons.
// Plages : « * », « 1.x », « ^1.4 », « ~1.4.2 », « >=1.2.0 <2.0.0 »,
// « =1.2.3 », « 1.2 » (= 1.2.x), alternatives separees par « || ».

#include <array>
#include <compare>
#include <optional>
#include <string>
#include <string_view>

namespace eu::mods {

struct Version {
    std::array<long, 4> n{};
    int parts = 0;  // nombres ecrits (1 a 4)

    [[nodiscard]] static std::optional<Version> parse(std::string_view text);
    [[nodiscard]] std::string str() const;
    friend std::strong_ordering operator<=>(const Version& a, const Version& b) { return a.n <=> b.n; }
    friend bool operator==(const Version& a, const Version& b) { return a.n == b.n; }
};

// La version `version` satisfait-elle la plage `range` ? Une plage ou une
// version illisible ne correspond a rien.
[[nodiscard]] bool satisfies(std::string_view version, std::string_view range);
// La plage est-elle lisible ?
[[nodiscard]] bool valid_range(std::string_view range);

}  // namespace eu::mods
