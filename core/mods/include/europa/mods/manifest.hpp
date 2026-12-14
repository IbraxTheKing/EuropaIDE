#pragma once

// Lecture des manifestes mod.json (schema v1, docs/mods/).
//
// Seuls les champs dont l'hote a besoin a l'execution sont extraits ; le
// manifeste complet reste disponible dans `raw` (et `contributes` pour
// l'interface).

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "europa/base/error.hpp"
#include "europa/base/json.hpp"

namespace eu::mods {

struct ProcessEntry {
    std::string executable;  // relatif au dossier du Mod, avec variables
    std::vector<std::string> args;
};

// Serveur externe lance pour le Mod (serveur de langage, adaptateur DAP).
struct ExternalServer {
    std::string id;
    std::string command;
    std::vector<std::string> args;
    std::vector<std::string> languages;
    Json raw;
};

// Dependance envers un autre Mod (dependencies.mods) ou une capacite
// (dependencies.capabilities, fournie par le « provides » d'un Mod).
struct Dependency {
    std::string id;
    std::string range = "*";
    std::string presence = "required";  // required | recommended | optional
};

// Permission declaree (permissions[]) : {id, scope, reason}.
struct Permission {
    std::string id;
    Json scope = Json::object();
    std::string reason;
};

struct Manifest {
    std::string id;
    std::string name;
    std::string version;
    std::string description;
    std::string category;
    std::filesystem::path dir;  // dossier contenant mod.json
    std::optional<ProcessEntry> process;
    std::vector<ExternalServer> language_servers;
    std::vector<std::string> activation;
    std::string isolation = "process";
    std::string restart_policy = "on-failure";
    // runtime.maxMemoryMb : memoire residente maximale du processus du
    // Mod (0 = limite de l'hote, HostConfig::default_memory_limit_mb).
    std::uint64_t memory_limit_mb = 0;
    Json contributes = Json::object();
    // Plages de versions acceptees (engines) ; vides : tout.
    std::string engine_core;
    std::string engine_mod_api;
    // Plateformes (os-arch ou « any ») ; vide : toutes.
    std::vector<std::string> platforms;
    std::vector<Dependency> mod_dependencies;
    std::vector<Dependency> capability_dependencies;
    // Capacites fournies : { "language.java": "0.1.0" }.
    Json provides = Json::object();
    // Services offerts aux autres Mods via le Core : { "java.project": "1.0.0" }.
    Json services = Json::object();
    std::vector<Permission> permissions;
    // Schema JSON des parametres (contributes.settings : fichier relatif au
    // Mod, ou schema en ligne). Objet vide : pas de schema.
    Json settings_schema = Json::object();
    // Espaces de noms du Mod : son identifiant et le premier segment de ses
    // commandes (« git » pour git.pull). Ses cles de contexte et ses
    // evenements commencent par l'un d'eux.
    std::vector<std::string> namespaces;
    Json raw;

    [[nodiscard]] bool owns_name(std::string_view wanted_name) const;
    [[nodiscard]] const Permission* permission(std::string_view id) const;
};

[[nodiscard]] Expected<Manifest> parse_manifest(const Json& json, const std::filesystem::path& dir);
[[nodiscard]] Expected<Manifest> load_manifest(const std::filesystem::path& mod_json);

struct Discovery {
    std::vector<Manifest> mods;
    std::vector<std::string> errors;  // manifestes illisibles ou en double
};

// Cherche <dossier>/<n'importe quoi>/mod.json dans chaque dossier, dans
// l'ordre : a identifiant egal, le premier trouve l'emporte.
[[nodiscard]] Discovery discover(const std::vector<std::filesystem::path>& dirs);

// Plateforme courante au format du manifeste : linux-x64, windows-arm64…
[[nodiscard]] std::string_view current_platform() noexcept;

// Remplace ${exe}, ${libext}, ${platform} et ${modDir}.
[[nodiscard]] std::string expand_variables(std::string_view text, const Manifest& mod);

// Le dossier `root` contient-il un chemin correspondant a `pattern` ?
// « **/nom » cherche recursivement (profondeur et nombre d'entrees bornes,
// dossiers .git, node_modules, build, target ignores) ; « * » et « ? » sont
// acceptes dans le dernier composant.
[[nodiscard]] bool workspace_contains(const std::filesystem::path& root, std::string_view pattern);

[[nodiscard]] bool glob_match(std::string_view pattern, std::string_view name);

// Dossier jamais parcouru (.git, node_modules, build, target…).
[[nodiscard]] bool is_skipped_dir(std::string_view name);

// Index des fichiers d'un espace de travail (un ou plusieurs dossiers),
// construit en un seul parcours : sert a toutes les activations
// « workspaceContains: » des Mods. Profondeur et nombre d'entrees bornes ;
// .git (repere a la racine seulement), node_modules, build, target… ignores.
class WorkspaceIndex {
public:
    WorkspaceIndex() = default;
    static WorkspaceIndex scan(const std::vector<std::filesystem::path>& roots, int max_depth = 12, std::size_t max_entries = 100000);

    // Premier chemin (relatif a son dossier, separateurs « / ») qui
    // correspond a `pattern`, ou vide. Memes regles que workspace_contains.
    [[nodiscard]] std::string find(std::string_view pattern) const;
    [[nodiscard]] std::size_t size() const { return entries_.size(); }
    // Le parcours s'est arrete a la borne d'entrees.
    [[nodiscard]] bool truncated() const { return truncated_; }

private:
    struct Entry {
        std::string rel;   // « src/main/App.java »
        std::string name;  // « App.java »
        bool dir = false;
    };
    std::vector<Entry> entries_;
    bool truncated_ = false;
};

}  // namespace eu::mods
