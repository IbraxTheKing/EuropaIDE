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
#include <vector>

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
    // Mod API 1.4 : proprietes des widgets d'une vue declaree en balisage
    // (views[].markup, fichier .nuiv) : {id: {text, visible, enabled,
    // checked, value, items, selected, tooltip}}. Les actions de la vue
    // (boutons action="…", champs, cases, listes) arrivent par on_view_action.
    void set_view(std::string_view view, Json values);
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

    // ── Mod API 1.1 : commandes, contexte, evenements, parametres ──
    // Comme request(), ces appels bloquent : jamais depuis le fil de lecture
    // (gestionnaires de command_async), toujours depuis le fil de travail ou
    // un fil a soi.

    // L'hote propose-t-il cette fonction (« events », « settings »…) ?
    [[nodiscard]] bool host_supports(std::string_view capability) const;
    // Execute une commande du registre. Celle d'un autre Mod demande la
    // permission commands.execute (portee « commands » : motifs d'ids).
    Json execute_command(std::string_view id, Json args = Json::array());
    // Commande creee a l'execution : {id, title, description, category,
    // enablement} ; l'id doit etre dans un espace de noms du Mod (son
    // identifiant, ou le premier segment de ses commandes declarees).
    void register_command(Json meta, std::function<Json(const Json& args)> handler);
    void unregister_command(std::string_view id);
    // Cle de contexte des clauses when/enablement (espace de noms du Mod).
    void set_context(std::string_view key, Json value);
    // Abonnement a des evenements : nom exact, « prefixe.* » ou « * ».
    // Evenements du Core : core.document.{opened,changed,saved,closed},
    // core.workspace.{foldersChanged,scanned}, core.mod.stateChanged,
    // core.context.changed, core.settings.changed. Le gestionnaire
    // s'execute sur le fil de travail. Avant ou apres run().
    using EventHandler = std::function<void(const std::string& event, const std::string& source, const Json& data)>;
    void subscribe(std::string pattern, EventHandler handler);
    // Publie un evenement (nom dans un espace de noms du Mod) pour les Mods abonnes.
    void publish(std::string_view event, Json data = Json::object());
    // Ecrit un parametre du Mod (valide par son schema) dans la couche
    // "user" ou "workspace" ; null le retire. Renvoie les parametres effectifs.
    Json update_setting(std::string_view key, Json value, std::string_view target = "user");
    // Appele (fil de travail) quand les parametres effectifs du Mod changent ;
    // settings() renvoie deja les nouvelles valeurs.
    void on_settings_changed(std::function<void(const Json& settings)> handler);

    // ── Mod API 1.2 : taches et outils ──
    // Tache : {command, args, cwd, env, label, group, input, background,
    // capture, dependsOn, dependsOrder, problemMatcher} ou {task: "nom"}.
    // Demande la permission process.spawn ; « ${workspace} » et « ${modDir} »
    // sont remplaces. Sortie dans la Sortie de l'IDE, problemes reconnus
    // dans Problemes.

    // Lance et attend la fin : evenement « ended » ({exitCode, ok,
    // cancelled, error, durationMs, stdout/stderr si capture}).
    Json run_task(Json task);
    // Lance sans attendre ; renvoie l'id d'execution (suivi par on_task).
    std::string start_task(Json task);
    bool cancel_task(std::string_view run_id);
    // Tache nommee (espace de noms du Mod), lancable depuis l'interface.
    void define_task(Json task);
    // Analyseur de sortie nomme : {name, regexp, file, line, column,
    // severity, message, code, source, progress}.
    void define_problem_matcher(Json matcher);
    // Etats des taches du Mod (started, progress, diagnostics, ended, et
    // output si {forwardOutput: true}), sur le fil de travail.
    void on_task(std::function<void(const Json& event)> handler);
    // Outil installe ? {name | names, paths, versionArgs, versionRegex,
    // version (plage)} -> {found, path, version, satisfies, output}.
    Json detect_tool(Json query);

    // ── Mod API 1.3 : fichiers et documents ──
    // Acces au disque par le Core, verifie par les permissions fs.read /
    // fs.write (portee « paths ») ; le dossier du Mod est toujours lisible.
    // Chemins absolus. Une ecriture previent l'interface et les autres Mods.
    std::string read_file(const std::filesystem::path& path);
    void write_file(const std::filesystem::path& path, std::string_view text);
    Json stat(const std::filesystem::path& path);           // {exists, type, size, mtime}
    Json list_dir(const std::filesystem::path& path);       // [{name, type}]
    void make_dir(const std::filesystem::path& path);
    void remove_path(const std::filesystem::path& path, bool recursive = false);
    void rename_path(const std::filesystem::path& from, const std::filesystem::path& to);
    // Surveillance (motifs relatifs aux dossiers de l'espace de travail) :
    // `handler` recoit [{path, type: created|changed|deleted}] sur le fil de travail.
    void watch_files(std::string id, std::vector<std::string> patterns, std::function<void(const Json& changes)> handler);
    void unwatch_files(std::string_view id);
    // Type de document d'un fichier : {type, candidates}.
    Json document_type(const std::filesystem::path& path);
    // Documents ouverts dans l'IDE ; texte courant (non enregistre compris).
    Json open_documents();
    Json document(const std::filesystem::path& path);  // {path, open, text, language?, version?}
    // Modification (WorkspaceEdit LSP) appliquee par l'interface.
    void apply_edit(Json workspace_edit, std::string_view label = {});
    // Participant a l'enregistrement : avant chaque enregistrement d'un
    // document concerne, `handler(path, language, text)` renvoie des TextEdit
    // LSP (tableau, vide = rien). Delai court : l'enregistrement n'attend pas.
    // Declarer aussi contributes.saveParticipants, ou appeler
    // register_save_participant apres run().
    using WillSaveHandler = std::function<Json(const std::filesystem::path& path, const std::string& language, const std::string& text)>;
    void on_will_save(WillSaveHandler handler);
    void register_save_participant(std::vector<std::string> languages, std::vector<std::string> patterns = {});

    // ── Mod API 1.6 : questions a l'utilisateur, vues en onglet ──
    // Sans bloquer : `then(reponse)` est appele sur le fil de travail, avec
    // null si l'utilisateur a annule (ou si l'hote ne sait pas poser la question).
    // Choix : {title, placeholder, items: [chaine | {label, description,
    // detail, picked}], canPickMany} -> {index} ou {indices}.
    void show_quick_pick(Json params, std::function<void(const Json& result)> then);
    // Saisie : {title, prompt, value, placeholder, buttons: [libelles]} ->
    // {value, button} (button : indice du bouton choisi, 0 sans `buttons`).
    void show_input_box(Json params, std::function<void(const Json& result)> then);
    // Dossier ou fichier : {title, folders, defaultPath} -> {path}.
    void show_open_dialog(Json params, std::function<void(const Json& result)> then);
    // Ouvre (ou montre) une vue declaree du Mod ; location « editor » : onglet.
    void open_view(std::string_view view, std::string_view title = {});
    // Ouvre un dossier dans l'IDE (projet cree), puis `file` s'il est donne.
    void open_folder(const std::filesystem::path& folder, const std::filesystem::path& file = {});
    // Participant au renommage (contributes.renameParticipants) : `handler`
    // recoit [{oldPath, newPath}] et renvoie un WorkspaceEdit (ou null).
    void on_will_rename(std::function<Json(const Json& files)> handler);

    // ── Mod API 1.7 : services entre Mods ──
    // Un service est declare dans mod.json (« services »: {"java.project":
    // "1.0.0"}, dans l'espace de noms du Mod) ; les autres Mods l'appellent
    // via le Core avec la permission mod.services (portee « services »).
    // Le gestionnaire s'execute sur le fil de travail ; une exception devient
    // une erreur pour l'appelant. A declarer avant run().
    using ServiceHandler = std::function<Json(const std::string& method, const Json& params, const std::string& caller)>;
    void provide_service(std::string service, ServiceHandler handler);
    // Appelle `method` du service (version : plage semver, « * » par defaut).
    // Bloquant : jamais depuis le fil de lecture, ni depuis un gestionnaire
    // de service si l'autre Mod peut rappeler celui-ci (interblocage) ;
    // exception en cas d'erreur.
    Json call_service(std::string_view service, std::string_view method, Json params = Json::object(), std::string_view version = "*");
    // Sans bloquer : `then(resultat, erreur)` sur le fil de travail.
    void call_service_async(std::string service, std::string method, Json params,
                            std::function<void(Json result, std::string error)> then, std::string version = "*");
    // Services disponibles : [{service, version, mod, state}].
    Json list_services();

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

// URI file:// d'un chemin (positions et modifications au format LSP).
[[nodiscard]] std::string file_uri(const std::filesystem::path& path);

}  // namespace eu::modsdk
