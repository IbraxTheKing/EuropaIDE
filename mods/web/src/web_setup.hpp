#pragma once

// Mod HTML/CSS/JSON : serveurs de langage de VS Code (paquet npm
// vscode-langservers-extracted) et leur declaration a l'hote. Node.js :
// mods/node (node_tools.hpp), partage avec le Mod JavaScript et TypeScript.

#include <filesystem>
#include <string>
#include <string_view>

#include "europa/base/json.hpp"

namespace eu::webmod {

inline constexpr std::string_view kServersPackage = "vscode-langservers-extracted";
inline constexpr std::string_view kServersVersion = "4.10.0";
// Version minimale d'un Node.js deja installe sur le systeme.
inline constexpr int kMinNodeMajor = 18;

// Serveurs HTML, CSS et JSON a enregistrer aupres de l'hote.
[[nodiscard]] Json language_servers(const std::filesystem::path& node, const std::filesystem::path& package_dir,
                                    const std::filesystem::path& schemas_dir);

}  // namespace eu::webmod
