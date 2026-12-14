#pragma once

// Fichiers pour les Mods : surveillance des modifications et controle des
// chemins autorises par les permissions fs.read / fs.write.

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "europa/base/json.hpp"

namespace eu::mods {

// Surveillance par releves periodiques (portable : Windows, Linux, macOS,
// disques reseau). Chaque abonnement donne des motifs relatifs aux dossiers
// surveilles (« ** / *.java » s'ecrit « *.java » ou « src/ * » : « * »
// traverse aussi les « / ») ; les dossiers .git, node_modules, build…
// ne sont pas parcourus. Aucun releve tant qu'il n'y a pas d'abonnement.
class FileWatcher {
public:
    struct Change {
        std::string path;  // absolu, UTF-8
        std::string type;  // created | changed | deleted
    };
    // Appele depuis le fil de releve : abonnement concerne et ses changements.
    using Listener = std::function<void(const std::string& id, const std::vector<Change>& changes)>;

    explicit FileWatcher(Listener listener, std::chrono::milliseconds interval = std::chrono::milliseconds(1000));
    ~FileWatcher();
    FileWatcher(const FileWatcher&) = delete;
    FileWatcher& operator=(const FileWatcher&) = delete;

    void set_roots(std::vector<std::filesystem::path> roots);
    // Ajoute ou remplace l'abonnement `id`. Le premier releve sert de
    // reference : seuls les changements suivants sont signales.
    void watch(std::string id, std::vector<std::string> patterns);
    void unwatch(const std::string& id);
    // Retire tous les abonnements dont l'id commence par `prefix`.
    void unwatch_prefix(const std::string& prefix);
    // Releve immediat (tests, apres une operation de l'interface).
    void poll_now();

    struct State;

private:
    std::shared_ptr<State> state_;
};

// Le chemin `path` est-il couvert par la portee `paths` d'une permission ?
// Chaque entree est un dossier (tout ce qu'il contient) ou un motif ; les
// variables ${workspace}, ${modDir} et ${home} sont remplacees. Portee
// vide : tout chemin.
struct PathScope {
    std::filesystem::path workspace;
    std::vector<std::filesystem::path> folders;  // autres dossiers de l'espace de travail
    std::filesystem::path mod_dir;
};
[[nodiscard]] bool path_in_scope(const std::filesystem::path& path, const Json& scope_paths, const PathScope& vars);

}  // namespace eu::mods
