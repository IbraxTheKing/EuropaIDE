#pragma once

// Mod JavaScript et TypeScript : fonctions sans entree/sortie, testees a part.
//
//  - Serveur de langage : TypeScript 7 (compilateur natif, ecrit en Go), qui
//    a son propre serveur LSP (`tsc --lsp --stdio`) ; telecharge depuis le
//    registre npm sous forme d'executable, sans Node.js.
//  - Execution : Node.js (partage avec le Mod HTML/CSS/JSON) et un petit
//    adaptateur DAP (resources/debug/run-adapter.js).
//  - Debogage : js-debug de VS Code (adaptateur DAP), derriere
//    resources/debug/js-debug-proxy.js qui gere ses sessions enfants.
//  - Scripts npm : package.json du projet.

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "europa/base/json.hpp"

namespace eu::tsmod {

inline constexpr std::string_view kTypeScriptVersion = "7.0.2";
inline constexpr std::string_view kJsDebugVersion = "1.140.1";
// TypeScript s'execute directement a partir de Node.js 22.6 (types effaces) ;
// en dessous, le Mod installe sa propre copie de Node.js.
inline constexpr int kMinNodeMajor = 22;

struct Download {
    std::string url;
    std::string file;  // nom de l'archive
};

// Paquet npm de TypeScript natif pour une plateforme du manifeste
// (windows-x64, macos-arm64…) : @typescript/typescript-win32-x64.
[[nodiscard]] std::string typescript_platform_package(std::string_view platform);
[[nodiscard]] Download typescript_download(std::string_view platform, std::string_view version);
// Executable tsc dans le dossier ou l'archive a ete extraite.
[[nodiscard]] std::filesystem::path tsc_in(const std::filesystem::path& extracted, bool windows);

[[nodiscard]] Download js_debug_download(std::string_view version);
// dapDebugServer.js dans le dossier ou l'archive a ete extraite.
[[nodiscard]] std::filesystem::path js_debug_server_in(const std::filesystem::path& extracted);

// Serveur de langage a declarer a l'hote.
[[nodiscard]] Json language_server(const std::filesystem::path& tsc);

// Langage d'un fichier qu'on peut lancer avec Node.js : "javascript",
// "typescript", "html" (ouvert dans le navigateur) ; nullopt sinon (JSX,
// TSX, autres).
[[nodiscard]] std::optional<std::string> runnable_kind(const std::filesystem::path& file);

// Options de node pour lancer `file` avec cette version majeure de Node.js.
[[nodiscard]] std::vector<std::string> node_runtime_args(const std::filesystem::path& file, int node_major);

// Reponse a debug/resolve.
//  - Execution (ou HTML) : adaptateur `node run-adapter.js`.
//  - Debogage : `node js-debug-proxy.js dapDebugServer.js`, configuration
//    pwa-node de js-debug.
struct LaunchInput {
    std::filesystem::path node;
    std::filesystem::path program;
    std::filesystem::path cwd;
    std::vector<std::string> runtime_args;
    std::filesystem::path adapter_script;   // run-adapter.js ou js-debug-proxy.js
    std::filesystem::path js_debug_server;  // vide : execution sans debogage
    bool open_in_browser = false;           // fichier HTML
};
[[nodiscard]] Json launch_config(const LaunchInput& in);

// ── Scripts npm ──

struct NpmPackage {
    std::filesystem::path dir;  // dossier du package.json
    std::string name;           // « name » du package.json, ou nom du dossier
    std::vector<std::pair<std::string, std::string>> scripts;  // nom, commande
};

// package.json du dossier et de ses sous-dossiers (profondeur 3, hors
// node_modules et dossiers caches), racine d'abord.
[[nodiscard]] std::vector<NpmPackage> find_npm_packages(const std::filesystem::path& workspace, int max_depth = 3);
[[nodiscard]] std::optional<NpmPackage> read_npm_package(const std::filesystem::path& package_json);

// Identifiant d'un element de la vue : "<dossier relatif>|<script>".
[[nodiscard]] std::string script_item_id(const std::filesystem::path& workspace, const std::filesystem::path& dir,
                                         std::string_view script);
[[nodiscard]] std::optional<std::pair<std::filesystem::path, std::string>> parse_script_item(const std::filesystem::path& workspace,
                                                                                            std::string_view item);

// Vue « Scripts npm » (format des vues : docs/mods/protocole.md). `running` :
// identifiants des scripts en cours.
[[nodiscard]] Json npm_view(const std::filesystem::path& workspace, const std::vector<NpmPackage>& packages,
                            const std::vector<std::string>& running);

}  // namespace eu::tsmod
