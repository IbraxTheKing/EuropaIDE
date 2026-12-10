#pragma once

// Mod HTML/CSS/JSON : ou trouver Node.js et les serveurs de langage de VS Code
// (paquet npm vscode-langservers-extracted), comment les telecharger, et
// comment les declarer a l'hote. Fonctions sans entree/sortie, testees a part.

#include <filesystem>
#include <string>
#include <string_view>

#include "europa/base/json.hpp"

namespace eu::webmod {

inline constexpr std::string_view kNodeVersion = "26.15.0";
inline constexpr std::string_view kServersPackage = "vscode-langservers-extracted";
inline constexpr std::string_view kServersVersion = "4.10.0";
// Version minimale d'un Node.js deja installe sur le systeme.
inline constexpr int kMinNodeMajor = 18;

struct NodeArchive {
    std::string url;
    std::string file;     // nom de l'archive
    std::string folder;   // dossier contenu dans l'archive
};

// `platform` : linux-x64, windows-arm64, macos-arm64… (format du manifeste).
[[nodiscard]] NodeArchive node_archive(std::string_view platform, std::string_view version);

// Executable node dans un dossier de distribution Node.js.
[[nodiscard]] std::filesystem::path node_in(const std::filesystem::path& dist, bool windows);
// npm-cli.js a cote d'un executable node (distribution officielle).
[[nodiscard]] std::filesystem::path npm_cli_for(const std::filesystem::path& node, bool windows);

// « v22.3.1 » -> 22 ; 0 si illisible.
[[nodiscard]] int node_major(std::string_view version_output);

// Dossier des composants partages (Node.js, serveurs) par utilisateur.
[[nodiscard]] std::filesystem::path default_components_dir();

// Serveurs HTML, CSS et JSON a enregistrer aupres de l'hote.
[[nodiscard]] Json language_servers(const std::filesystem::path& node, const std::filesystem::path& package_dir,
                                    const std::filesystem::path& schemas_dir);

}  // namespace eu::webmod
