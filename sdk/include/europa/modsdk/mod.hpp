#pragma once

// SDK des Mods hors processus d'EuropaIDE.
//
// Un Mod est un executable qui parle a l'hote en JSON-RPC sur stdin/stdout
// (docs/mods/protocole.md). Le SDK s'occupe du protocole :
//
//   int main() {
//       eu::modsdk::Mod mod;
//       mod.command("git.refresh", [&](const eu::Json&) { refresh(); return eu::Json(); });
//       mod.on_initialized([&] { refresh(); });
//       return mod.run();
//   }
//
// Les commandes, actions de vue et notifications s'executent une a une sur un
// fil de travail du Mod : le fil de lecture reste libre, et deux operations
// (git commit, git push…) ne se chevauchent jamais. stdout est reserve au
// protocole : journaliser sur stderr (log()), qui apparait dans la sortie.

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "europa/base/json.hpp"

namespace eu::modsdk {

// Action de l'utilisateur dans une vue du Mod.
struct ViewAction {
    std::string view;
    std::string item;    // element concerne (vide : la vue elle-meme)
    std::string action;  // identifiant de l'action ("open" = element active)
    std::string value;   // texte saisi (champ de la vue)
};

class Mod {
public:
    Mod();
    ~Mod();
    Mod(const Mod&) = delete;
    Mod& operator=(const Mod&) = delete;

    // ── A declarer avant run() ──

    // Commande contribuee (contributes.commands) ; le resultat est renvoye a
    // l'appelant. Lever une exception renvoie une erreur.
    void command(std::string id, std::function<Json(const Json& args)> handler);
    // Reponse d'une commande asynchrone : resultat, ou message d'erreur.
    using Reply = std::function<void(Json result, std::string error)>;
    // Commande a reponse differee : `handler` est appele sur le fil de
    // lecture (il doit rendre la main tout de suite) et repond plus tard,
    // une seule fois, depuis n'importe quel fil (requetes longues qui ne
    // doivent pas bloquer les autres commandes : completion de l'IA…).
    void command_async(std::string id, std::function<void(const Json& args, Reply reply)> handler);
    void on_initialized(std::function<void()> handler);
    void on_view_opened(std::function<void(const std::string& view)> handler);
    void on_view_action(std::function<void(const ViewAction&)> handler);
    void on_did_save(std::function<void(const std::filesystem::path&)> handler);
    void on_did_open(std::function<void(const std::filesystem::path&, const std::string& language)> handler);
    void on_focus(std::function<void()> handler);
    // Appele sur le fil de travail juste avant la fin du Mod.
    void on_shutdown(std::function<void()> handler);
    // Autre notification de l'hote (par exemple languageServers/notification :
    // {server, method, params}, extension propre a un serveur du Mod).
    void on_notification(std::string method, std::function<void(const Json&)> handler);
    // Autre requete de l'hote (debug/resolve…), executee sur le fil de
    // travail ; lever une exception renvoie une erreur.
    void on_request(std::string method, std::function<Json(const Json&)> handler);

    // Boucle principale : renvoie le code de sortie du processus.
    int run();

    // ── Informations recues a l'initialisation ──

    [[nodiscard]] const Json& init() const;
    [[nodiscard]] std::filesystem::path workspace() const;
    [[nodiscard]] std::filesystem::path mod_dir() const;
    [[nodiscard]] Json settings() const;
    [[nodiscard]] std::string setting(std::string_view key, std::string fallback = {}) const;

    // ── Vers l'hote (depuis n'importe quel thread) ──

    // Remplace le contenu d'une vue (docs/mods/protocole.md, « Vues »).
    void update_view(std::string_view view, Json content);
    // Element de la barre d'etat : {id, text, tooltip, icon, command}.
    void set_status(Json item);
    void output(std::string_view text);
    void show_message(std::string_view level, std::string_view text);
    void open_file(const std::filesystem::path& path, int line = 0);
    // Tache longue : visible dans la barre d'etat tant que `done` est faux.
    void progress(std::string_view id, std::string_view title, bool done);
    void log(std::string_view text);
    // Requete a l'hote (bloquante ; pas depuis le fil de lecture). Leve
    // std::runtime_error en cas d'erreur.
    Json request(std::string_view method, Json params);
    // Declare un serveur de langage que l'hote lancera a l'ouverture d'un
    // document de ses langages : {id, languages, command, args,
    // initializationOptions, settings}.
    void register_language_server(Json server);
    // Requete a un serveur de langage declare par ce Mod (bloquante, comme
    // request()) : workspace/executeCommand, par exemple.
    Json lsp_request(std::string_view server, std::string_view method, Json params);

    // Execute `task` sur le fil de travail (apres les taches en attente).
    void post(std::function<void()> task);

    // Tache periodique (a declarer avant run()) : toutes les
    // `interval_seconds()` secondes (relu a chaque tour ; 0 = en pause),
    // `task` est postee sur le fil de travail.
    void every(std::function<int()> interval_seconds, std::function<void()> task);

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

}  // namespace eu::modsdk
