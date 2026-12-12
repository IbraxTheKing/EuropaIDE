#pragma once

// Session avec un serveur de langage (LSP 3.17) : initialisation,
// synchronisation des documents (texte complet), requetes, et reponses aux
// requetes du serveur (workspace/configuration, registerCapability…).
// Usage interne de l'hote des Mods.

#include <filesystem>
#include <functional>
#include <memory>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "europa/base/json.hpp"
#include "europa/rpc/child_connection.hpp"

namespace eu::mods {

[[nodiscard]] std::string path_to_uri(const std::filesystem::path& path);
[[nodiscard]] std::filesystem::path uri_to_path(std::string_view uri);

// Valeur de `section` (« css », « html.format »…) dans `settings`, ou objet vide.
[[nodiscard]] Json configuration_section(const Json& settings, std::string_view section);

struct LspServerSpec {
    std::string id;
    std::vector<std::string> languages;
    process::Spec process;
    Json initialization_options = Json::object();
    Json settings = Json::object();  // renvoye par workspace/configuration
};

class LspSession : public std::enable_shared_from_this<LspSession> {
public:
    struct Callbacks {
        // Notification du serveur (textDocument/publishDiagnostics,
        // window/logMessage, window/showMessage…).
        std::function<void(const std::string& method, const Json& params)> on_notification;
        std::function<void(std::string_view line)> on_stderr;
        // Fin du serveur ; `initialized` : il avait fini de s'initialiser.
        std::function<void(int code, bool initialized)> on_exit;
        // Initialisation terminee (ou echouee, avec un message).
        std::function<void(bool ok, const std::string& error)> on_ready;
        // workspace/applyEdit (params : {label, edit}) : modification a
        // appliquer par l'interface ; le serveur recoit applied = true.
        std::function<void(const Json& params)> on_apply_edit;
        // window/showDocument ({uri, selection, takeFocus}).
        std::function<void(const Json& params)> on_show_document;
    };

    // `roots` : dossiers de l'espace de travail, le principal en premier
    // (rootUri) ; tous sont annonces en workspaceFolders.
    static Expected<std::shared_ptr<LspSession>> start(LspServerSpec spec, const std::vector<std::filesystem::path>& roots, Callbacks callbacks);
    ~LspSession();

    [[nodiscard]] const LspServerSpec& spec() const { return spec_; }
    [[nodiscard]] bool ready() const;
    [[nodiscard]] Json capabilities() const;

    void did_open(const std::filesystem::path& path, const std::string& language, int version, const std::string& text);
    void did_change(const std::filesystem::path& path, int version, const std::string& text);
    void did_save(const std::filesystem::path& path);
    void did_close(const std::filesystem::path& path);
    void request(const std::string& method, Json params, rpc::Peer::ResponseCallback callback);
    // Notification libre (workspace/didChangeWorkspaceFolders…), apres l'initialisation.
    void notify(const std::string& method, Json params);

    // shutdown puis exit, puis arret du processus.
    void stop();

private:
    LspSession(LspServerSpec spec, std::unique_ptr<rpc::ChildConnection> conn);
    void install_handlers(const Callbacks& callbacks);
    // Messages envoyes avant la fin de l'initialisation : mis en attente.
    void send_or_queue(std::function<void()> send);
    // Diagnostics « tires » (LSP 3.17, textDocument/diagnostic) pour les
    // serveurs qui ne les publient pas d'eux-memes (TypeScript 7…) : le
    // resultat est remis comme une notification publishDiagnostics.
    [[nodiscard]] bool pulls_diagnostics() const;
    void pull_diagnostics(const std::string& uri);
    // Tous les documents ouverts, `first` d'abord (dependances entre fichiers).
    void pull_all_diagnostics(const std::string& first = {});

    LspServerSpec spec_;
    std::unique_ptr<rpc::ChildConnection> conn_;
    mutable std::mutex mutex_;
    bool ready_ = false;
    bool stopping_ = false;
    Json capabilities_ = Json::object();
    std::vector<std::function<void()>> queued_;
    std::function<void(const std::string& method, const Json& params)> on_notification_;
    std::set<std::string> open_uris_;
    std::map<std::string, std::uint64_t> pull_seq_;  // derniere demande par document
    // Dossiers annonces (workspace/workspaceFolders).
    Json folders_ = Json::array();
};

}  // namespace eu::mods
