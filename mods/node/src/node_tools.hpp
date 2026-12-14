#pragma once

// Node.js pour les Mods qui en ont besoin (HTML/CSS/JSON, JavaScript et
// TypeScript) : ou le trouver, comment le telecharger depuis nodejs.org et
// installer des paquets npm. Les Mods partagent le meme dossier de
// composants, donc une seule copie de Node.js par utilisateur.

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace eu::nodetools {

// Version installee par les Mods quand le systeme n'a pas de Node.js assez
// recent.
inline constexpr std::string_view kNodeVersion = "26.15.0";

#ifdef _WIN32
inline constexpr bool kWindows = true;
#else
inline constexpr bool kWindows = false;
#endif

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

// Messages de progression (sortie du Mod).
using Output = std::function<void(const std::string&)>;

// Node.js a utiliser : `configured` (parametre nodePath) s'il est donne,
// puis la copie installee par les Mods, puis celui du PATH s'il est au moins
// de version `min_major`. Vide si aucun. Leve une exception si `configured`
// n'existe pas.
[[nodiscard]] std::filesystem::path find_node(const std::filesystem::path& components, const std::string& configured, int min_major);

// Version majeure d'un executable node (0 si illisible).
[[nodiscard]] int node_major_of(const std::filesystem::path& node);

// Telecharge et extrait Node.js kNodeVersion dans <components>/node.
std::filesystem::path install_node(const std::filesystem::path& components, std::string_view platform, const Output& output);

// npm install --prefix `prefix` `packages` avec le npm livre avec `node`.
void npm_install(const std::filesystem::path& node, const std::filesystem::path& prefix, const std::vector<std::string>& packages,
                 const Output& output);

// Commande npm (programme + premiers arguments) pour `node` : node npm-cli.js
// si la distribution l'a, sinon npm du PATH.
[[nodiscard]] std::pair<std::filesystem::path, std::vector<std::string>> npm_command(const std::filesystem::path& node);

// PATH avec le dossier de `node` en tete (npm et les scripts lancent node).
[[nodiscard]] std::string path_with_node(const std::filesystem::path& node);

// Lance la commande et leve une exception si elle echoue ; sa sortie va a
// `output`.
void run_checked(const std::string& program, const std::vector<std::string>& args, const std::filesystem::path& cwd,
                 const std::string& what, const Output& output);

}  // namespace eu::nodetools
