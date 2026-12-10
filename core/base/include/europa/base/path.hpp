#pragma once

// Conversions chemin <-> UTF-8. Sous Windows, std::filesystem::path(std::string)
// et path::string() utilisent la page de code ANSI : le Core echange toujours
// ses chemins en UTF-8 (JSON, API C), d'ou ces deux fonctions.

#include <filesystem>
#include <string>
#include <string_view>

namespace eu {

[[nodiscard]] inline std::filesystem::path path_from_utf8(std::string_view s) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

[[nodiscard]] inline std::string path_to_utf8(const std::filesystem::path& p) {
    const auto u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

}  // namespace eu
