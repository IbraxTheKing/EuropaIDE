#include "europa/mods/host.hpp"

#include <algorithm>
#include <atomic>
#include <tuple>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <mutex>
#include <thread>

#include "europa/base/log.hpp"
#include "europa/base/path.hpp"
#include "europa/mods/manifest.hpp"
#include "europa/mods/files.hpp"
#include "europa/mods/semver.hpp"
#include "europa/mods/settings.hpp"
#include "europa/mods/tasks.hpp"
#include "europa/process/process.hpp"
#include "europa/mods/when.hpp"
#include "europa/rpc/child_connection.hpp"
#include "dap_session.hpp"
#include "lsp_session.hpp"

namespace eu::mods {

namespace {

// Version du protocole des Mods (docs/mods/protocole.md). Mineure : ajouts
// compatibles ; majeure : rupture (les Mods « ^1.0 » restent servis en 1.x).
constexpr std::string_view kModApi = "1.8";

// Fonctions de l'hote annoncees aux Mods (initialize.host.capabilities),
// pour qu'un Mod sache ce qu'il peut utiliser.
const char* const kCapabilities[] = {"commands", "context", "events", "settings", "permissions", "languageServers", "debug", "tasks", "tools", "documents", "files", "ui", "editors", "window", "services", "trace", "limits"};

// Codes d'erreur propres a l'API des Mods.
constexpr int kPermissionDenied = -32010;
constexpr int kCommandUnavailable = -32011;

enum class State { Inactive, Starting, Running, Stopped, Failed, Disabled, Incompatible };

std::string_view to_string(State s) {
    switch (s) {
        case State::Inactive: return "inactive";
        case State::Starting: return "starting";
        case State::Running: return "running";
        case State::Stopped: return "stopped";
        case State::Failed: return "failed";
        case State::Disabled: return "disabled";
        case State::Incompatible: return "incompatible";
    }
    return "inactive";
}

// Message a transmettre a un Mod des qu'il est pret.
struct Outgoing {
    std::string method;
    Json params;
    bool request = false;
    Json ui_request_id;  // reponse attendue par l'interface (requete seulement)
    // Reponse attendue par l'hote lui-meme (requete seulement).
    std::function<void(rpc::Result)> on_result = {};
};

// Trace du protocole d'un Mod : compteurs toujours tenus, messages
// transmis a l'interface quand `on` (setTrace).
struct TraceState {
    std::atomic<bool> on{false};
    std::atomic<std::uint64_t> sent{0};
    std::atomic<std::uint64_t> received{0};
};

struct ModRuntime {
    Manifest manifest;
    std::shared_ptr<TraceState> trace = std::make_shared<TraceState>();
    State state = State::Inactive;
    std::string error;
    std::shared_ptr<rpc::ChildConnection> conn;
    std::uint64_t generation = 0;
    int restarts = 0;
    bool stopping = false;
    std::vector<Outgoing> queued;
    // Pourquoi le Mod a ete active : « pom.xml », « onStartup », « java »
    // (langage d'un fichier ouvert), « commande »… (vide : pas encore).
    std::string activated_by;
    // Evenements suivis (events/subscribe) : noms exacts, « prefixe.* » ou « * ».
    std::vector<std::string> subscriptions;
    // Parametres effectifs (defauts du schema + utilisateur + projet).
    Json settings = Json::object();
    // Dernier etat publie (core.mod.stateChanged).
    std::string published_state;
    // Memoire residente mesuree par la surveillance (octets) : derniere, pic.
    std::uint64_t resident = 0;
    std::uint64_t resident_peak = 0;
};

// Commande du registre (contributes.commands ou commands/register).
struct CommandEntry {
    std::size_t mod = 0;
    Json meta;  // {id, title, description, category, icon, menu, enablement, keybindings, dynamic}
    bool enabled = true;
};

bool event_matches(std::string_view pattern, std::string_view event) {
    if (pattern == "*" || pattern == event) return true;
    if (pattern.ends_with(".*")) return event.starts_with(pattern.substr(0, pattern.size() - 1));
    return false;
}

Json read_json_file(const std::filesystem::path& file) {
    if (file.empty()) return Json::object();
    std::ifstream in(file, std::ios::binary);
    if (!in) return Json::object();
    std::stringstream ss;
    ss << in.rdbuf();
    Json j = Json::parse(ss.str(), nullptr, false, /*ignore_comments=*/true);
    return j.is_object() ? j : Json::object();
}

// Nom d'executable sans dossier ni extension Windows (« git », « node »).
std::string executable_stem(std::string_view program) {
    std::string name(program);
    if (auto slash = name.find_last_of("/\\"); slash != std::string::npos) name = name.substr(slash + 1);
    for (std::string_view ext : {".exe", ".cmd", ".bat", ".EXE", ".CMD", ".BAT"}) {
        if (name.size() > ext.size() && name.ends_with(ext)) {
            name.resize(name.size() - ext.size());
            break;
        }
    }
    return name;
}

// La portee `key` (paths, executables, commands…) de la permission
// accepte-t-elle `value` ? Sans portee : tout.
bool scope_allows(const Permission& p, const char* key, std::string_view value) {
    auto it = p.scope.find(key);
    if (it == p.scope.end() || !it->is_array() || it->empty()) return true;
    for (const auto& pattern : *it) {
        if (pattern.is_string() && glob_match(pattern.get<std::string>(), value)) return true;
    }
    return false;
}

// Serveur de langage declare par un Mod (manifeste ou languageServers/register).
struct ServerEntry {
    std::size_t mod = 0;
    LspServerSpec spec;
    std::shared_ptr<LspSession> session;
    std::uint64_t generation = 0;
    int failures = 0;
    bool failed = false;
    bool ready = false;
};

// Session de debogage en cours (une a la fois).
struct DebugState {
    std::shared_ptr<DapSession> session;
    std::uint64_t generation = 0;
    std::string type;
    Json capabilities = Json::object();
    bool initialized = false;  // evenement « initialized » recu
};

rpc::Result rpc_error(std::string message) {
    return std::unexpected(rpc::ResponseError{rpc::codes::InternalError, std::move(message), nullptr});
}

// Document ouvert dans l'interface.
struct Doc {
    std::string language;
    int version = 1;
    std::string text;
};

}  // namespace

struct Host::Impl : std::enable_shared_from_this<Host::Impl> {
    HostConfig config;
    mutable std::mutex mutex;
    std::vector<ModRuntime> mods;
    // Registre des commandes (id -> commande), toutes sources confondues.
    std::map<std::string, CommandEntry> commands;
    std::string commands_published;  // dernier evenement « commands » (evite les doublons)
    std::string ui_published;        // derniers evenements « menus », « views » et « customEditors »
    // Editeurs specialises : id de l'editeur -> Mod ; session ouverte -> Mod.
    std::map<std::string, std::size_t> editor_owner;
    std::map<std::string, std::size_t> editor_sessions;
    // Espace de noms -> Mod (cles de contexte, evenements, commandes dynamiques).
    std::map<std::string, std::size_t> namespace_owner;
    // Contexte des clauses when : cles de l'interface et des Mods.
    Json context = Json::object();
    // Couches de parametres (objets { "id.du.mod": { ... } }).
    Json user_settings = Json::object();
    Json workspace_settings = Json::object();
    // Mods en cours d'activation (dependances circulaires).
    std::set<std::size_t> activating;
    // Gestionnaire de taches (cree au demarrage, detruit a l'arret).
    std::unique_ptr<TaskManager> task_manager;
    // Requetes tasks/run {wait: true} en attente de la fin : runId -> reponse.
    std::map<std::string, rpc::Responder> task_waiters;
    // Fins recentes (une tache tres courte peut finir avant que tasks/run
    // n'enregistre son attente) : runId -> evenement « ended ».
    std::deque<std::pair<std::string, Json>> task_recent_ends;
    // Executions dont le proprietaire veut la sortie (forwardOutput).
    std::set<std::string> task_forward_output;
    // Fichiers ou chaque tache a signale des diagnostics (effaces au relancement).
    std::map<std::string, std::set<std::string>> task_diagnostic_paths;
    // Resultats de tools/detect (cle : requete).
    std::map<std::string, Json> tool_cache;
    // Surveillance des fichiers (abonnements « id.du.mod/id »).
    std::unique_ptr<FileWatcher> watcher;
    // Types de documents (contributes.documentTypes et languages) : {mod, ...}.
    std::vector<Json> document_types;
    // Participants a la sauvegarde : Mod, langages, motifs.
    struct SaveParticipant {
        std::size_t mod = 0;
        std::vector<std::string> languages;
        std::vector<std::string> patterns;
    };
    std::vector<SaveParticipant> save_participants;
    // Participants au renommage de fichiers (files/willRename) : memes filtres.
    std::vector<SaveParticipant> rename_participants;
    // Questions posees a l'utilisateur par un Mod (window/show*) : id -> Mod, reponse.
    std::map<std::string, std::pair<std::size_t, rpc::Responder>> prompts;
    std::uint64_t next_prompt = 0;
    std::map<std::string, std::size_t> view_owner;
    std::deque<Json> events;
    std::function<void()> wakeup;
    bool started = false;
    std::vector<ServerEntry> servers;
    std::map<std::string, Doc> docs;  // chemin UTF-8 -> document
    DebugState debug;
    // Points d'arret par fichier (chemin UTF-8) : [{line, condition}].
    std::map<std::string, Json> breakpoints;
    // Fichiers de l'espace de travail (parcouru au demarrage et quand les
    // dossiers changent), pour les activations workspaceContains.
    WorkspaceIndex ws_index;

    std::thread worker;
    // Surveillance des ressources des Mods (memoire residente).
    std::thread watchdog;
    std::condition_variable watchdog_cv;
    std::mutex task_mutex;
    // Messages traces en attente d'envoi a l'interface (setTrace).
    std::mutex trace_mutex;
    std::deque<Json> trace_queue;
    std::uint64_t trace_dropped = 0;
    std::condition_variable task_cv;
    std::deque<std::function<void()>> tasks;
    bool quitting = false;

    explicit Impl(HostConfig c) : config(std::move(c)) {}

    // Tous les dossiers de l'espace de travail, le principal en premier.
    std::vector<std::filesystem::path> roots() const {
        std::lock_guard lock(mutex);
        std::vector<std::filesystem::path> r{config.workspace};
        for (const auto& f : config.folders) {
            if (!f.empty() && std::find(r.begin(), r.end(), f) == r.end()) r.push_back(f);
        }
        return r;
    }

    Json workspace_json() const {
        Json folders = Json::array();
        for (const auto& r : roots()) folders.push_back(path_to_utf8(r));
        return Json{{"root", path_to_utf8(config.workspace)}, {"folders", std::move(folders)}};
    }

    // ── Evenements vers l'interface ──

    void emit(Json event) {
        std::function<void()> wake;
        {
            std::lock_guard lock(mutex);
            events.push_back(std::move(event));
            wake = wakeup;
        }
        if (wake) wake();
    }

    Json describe(const ModRuntime& m) const {
        Json j{{"id", m.manifest.id},
               {"name", m.manifest.name},
               {"version", m.manifest.version},
               {"description", m.manifest.description},
               {"category", m.manifest.category},
               {"state", to_string(m.state)},
               {"contributes", m.manifest.contributes},
               {"dir", path_to_utf8(m.manifest.dir)}};
        if (!m.error.empty()) j["error"] = m.error;
        if (!m.activated_by.empty()) j["activatedBy"] = m.activated_by;
        j["activation"] = m.manifest.activation;
        Json perms = Json::array();
        for (const auto& p : m.manifest.permissions) perms.push_back(Json{{"id", p.id}, {"scope", p.scope}, {"reason", p.reason}});
        j["permissions"] = std::move(perms);
        j["settings"] = Json{{"schema", m.manifest.settings_schema}, {"values", m.settings}};
        j["namespaces"] = m.manifest.namespaces;
        j["provides"] = m.manifest.provides;
        j["services"] = m.manifest.services;
        Json deps = Json::array();
        for (const auto& d : m.manifest.mod_dependencies) deps.push_back(Json{{"id", d.id}, {"version", d.range}, {"presence", d.presence}});
        for (const auto& d : m.manifest.capability_dependencies) deps.push_back(Json{{"capability", d.id}, {"version", d.range}, {"presence", d.presence}});
        j["dependencies"] = std::move(deps);
        j["engines"] = Json{{"core", m.manifest.engine_core}, {"modApi", m.manifest.engine_mod_api}};
        j["restarts"] = m.restarts;
        if (m.conn) j["pid"] = m.conn->pid();
        if (const auto limit = memory_limit_mb(m)) j["limits"] = Json{{"maxMemoryMb", limit}};
        if (m.resident_peak > 0) {
            j["memory"] = Json{{"residentMB", m.resident / (1024 * 1024)}, {"peakMB", m.resident_peak / (1024 * 1024)}};
        }
        j["trace"] = m.trace->on.load();
        j["messages"] = Json{{"sent", m.trace->sent.load()}, {"received", m.trace->received.load()}};
        return j;
    }

    Json list_locked() const {
        Json arr = Json::array();
        for (const auto& m : mods) arr.push_back(describe(m));
        return arr;
    }

    void emit_list() {
        Json list;
        std::vector<Json> changes;
        {
            std::lock_guard lock(mutex);
            list = list_locked();
            for (auto& m : mods) {
                const std::string state(to_string(m.state));
                if (state == m.published_state) continue;
                m.published_state = state;
                Json c{{"id", m.manifest.id}, {"state", state}};
                if (!m.error.empty()) c["error"] = m.error;
                changes.push_back(std::move(c));
            }
        }
        emit(Json{{"type", "mods"}, {"mods", std::move(list)}});
        for (auto& c : changes) publish("core.mod.stateChanged", std::move(c), "core");
        // L'etat d'un Mod change la disponibilite de ses commandes et ses menus.
        if (!changes.empty()) {
            emit_commands();
            emit_ui_contributions();
        }
    }

    // ── Registre des commandes ──

    static bool usable(const ModRuntime& m) { return m.state != State::Disabled && m.state != State::Incompatible; }

    // Ajoute une commande ; message d'erreur si refusee.
    std::string add_command_locked(std::size_t i, const Json& c, bool dynamic) {
        if (!c.is_object()) return "commande invalide";
        const std::string id = c.value("id", std::string());
        if (id.empty()) return "commande sans identifiant";
        if (!c.contains("title") || !c["title"].is_string()) return id + " : titre manquant";
        if (auto it = commands.find(id); it != commands.end()) {
            return id + " : deja fournie par " + mods[it->second.mod].manifest.id;
        }
        if (auto err = check_when(c.value("enablement", std::string())); !err.empty()) return id + " : enablement illisible (" + err + ")";
        Json meta{{"id", id},
                  {"title", c["title"]},
                  {"description", c.value("description", std::string())},
                  {"category", c.value("category", std::string())},
                  {"menu", c.value("menu", true)},
                  {"enablement", c.value("enablement", std::string())},
                  {"keybindings", Json::array()},
                  {"dynamic", dynamic}};
        if (c.contains("icon")) meta["icon"] = c["icon"];
        commands.emplace(id, CommandEntry{i, std::move(meta), true});
        return {};
    }

    Json commands_locked() const {
        Json arr = Json::array();
        for (const auto& [id, c] : commands) {
            Json j = c.meta;
            j["mod"] = mods[c.mod].manifest.id;
            j["enabled"] = c.enabled;
            arr.push_back(std::move(j));
        }
        return arr;
    }

    // Recalcule la disponibilite des commandes et publie la liste si elle a change.
    void emit_commands() {
        Json list;
        {
            std::lock_guard lock(mutex);
            for (auto& [id, c] : commands) {
                c.enabled = usable(mods[c.mod]) && evaluate_when(c.meta.value("enablement", std::string()), context);
            }
            list = commands_locked();
            auto dump = list.dump();
            if (dump == commands_published) return;
            commands_published = std::move(dump);
        }
        emit(Json{{"type", "commands"}, {"commands", std::move(list)}});
    }

    // ── Interface declarative (Mod API 1.4) ──

    // Emplacements de menus connus de l'interface.
    static bool known_menu(std::string_view where) {
        for (std::string_view k : {"commandPalette", "editor/context", "editor/title", "explorer/context", "view/title", "view/item/context",
                                   "toolbar", "tools"}) {
            if (where == k) return true;
        }
        return false;
    }

    // Fichier d'interface d'un Mod (.nuiv, .nuis) : relatif a son dossier,
    // sans en sortir. Chemin absolu, ou message d'erreur.
    static std::pair<std::string, std::string> mod_file(const Manifest& mf, const std::string& rel) {
        const auto p = path_from_utf8(rel);
        if (p.is_absolute() || p.has_root_name()) return {{}, rel + " : chemin relatif au dossier du Mod attendu"};
        const auto full = (mf.dir / p).lexically_normal();
        const auto inside = full.lexically_relative(mf.dir.lexically_normal());
        if (inside.empty() || path_to_utf8(*inside.begin()) == "..") return {{}, rel + " : en dehors du dossier du Mod"};
        std::error_code ec;
        if (!std::filesystem::is_regular_file(full, ec)) return {{}, rel + " : fichier introuvable"};
        return {path_to_utf8(full), {}};
    }

    // Editeur specialise declare (contributes.customEditors) : message
    // d'erreur s'il est refuse.
    static std::string check_custom_editor(const Manifest& mf, const Json& e) {
        const std::string id = e.value("id", std::string());
        if (id.empty() || !mf.owns_name(id)) return "editeur « " + id + " » hors de l'espace de noms du Mod";
        const std::string kind = e.value("kind", std::string("graph"));
        if (kind != "graph" && kind != "view") return id + " : genre d'editeur inconnu « " + kind + " » (graph ou view)";
        const Json patterns = e.value("filePatterns", Json::array());
        if (!patterns.is_array() || patterns.empty()) return id + " : filePatterns requis";
        if (kind == "view" && e.contains("markup")) {
            if (auto [path, err] = mod_file(mf, e.value("markup", std::string())); !err.empty()) return id + " : " + err;
        }
        return {};
    }

    // Menus, barres d'outils, palette et vues des Mods utilisables, verifies
    // (emplacement, commande, clause when, fichiers .nuiv/.nuis).
    void emit_ui_contributions() {
        Json menus = Json::object(), views = Json::array(), editors = Json::array(), templates = Json::array();
        Json inline_providers = Json::array();
        Json layout{{"moduleMarkers", Json::array()}, {"sourceRoots", Json::array()},       {"testRoots", Json::array()},
                    {"resourceRoots", Json::array()}, {"testResourceRoots", Json::array()}, {"exclude", Json::array()}};
        std::vector<std::pair<std::string, std::string>> notes;
        {
            std::lock_guard lock(mutex);
            editor_owner.clear();
            for (std::size_t mi = 0; mi < mods.size(); ++mi) {
                const auto& m = mods[mi];
                if (!usable(m)) continue;
                const auto& mf = m.manifest;
                for (const auto& e : mf.contributes.value("customEditors", Json::array())) {
                    if (auto err = check_custom_editor(mf, e); !err.empty()) {
                        notes.emplace_back(mf.id, err);
                        continue;
                    }
                    Json j = e;
                    j["mod"] = mf.id;
                    if (!j.contains("kind")) j["kind"] = "graph";
                    if (!j.contains("priority")) j["priority"] = "default";
                    if (j.contains("markup")) j["markupPath"] = mod_file(mf, e.value("markup", std::string())).first;
                    editor_owner[e.value("id", std::string())] = mi;
                    editors.push_back(std::move(j));
                }
                const Json declared = mf.contributes.value("menus", Json::object());
                for (const auto& [where, items] : declared.items()) {
                    if (!known_menu(where)) {
                        notes.emplace_back(mf.id, "emplacement de menu inconnu : " + where);
                        continue;
                    }
                    for (const auto& it : items.is_array() ? items : Json::array()) {
                        const std::string command = it.value("command", std::string());
                        auto c = commands.find(command);
                        if (c == commands.end() && !mf.owns_name(command)) {
                            notes.emplace_back(mf.id, "menu " + where + " : commande inconnue « " + command + " »");
                            continue;
                        }
                        const std::string when = it.value("when", std::string());
                        if (auto err = check_when(when); !err.empty()) {
                            notes.emplace_back(mf.id, "menu " + where + " : clause when illisible (" + err + ")");
                            continue;
                        }
                        Json e{{"command", command}, {"when", when}, {"group", it.value("group", std::string())}, {"order", it.value("order", 0)}, {"mod", mf.id}};
                        const Json meta = c != commands.end() ? c->second.meta : Json::object();
                        e["title"] = it.value("title", meta.value("title", command));
                        if (it.contains("icon") || meta.contains("icon")) e["icon"] = it.value("icon", meta.value("icon", Json()));
                        menus[where].push_back(std::move(e));
                    }
                }
                for (const auto& v : mf.contributes.value("views", Json::array())) {
                    if (!v.is_object()) continue;
                    Json j = v;
                    j["mod"] = mf.id;
                    bool ok = true;
                    for (const auto& [key, out] : {std::pair{"markup", "markupPath"}, std::pair{"style", "stylePath"}}) {
                        if (!v.contains(key)) continue;
                        auto [path, err] = mod_file(mf, v.value(key, std::string()));
                        if (!err.empty()) {
                            notes.emplace_back(mf.id, "vue " + v.value("id", std::string()) + " : " + err);
                            ok = false;
                        } else {
                            j[out] = path;
                        }
                    }
                    if (ok) views.push_back(std::move(j));
                }
            }
            // Contenu initial des nouveaux fichiers et organisation des projets.
            for (const auto& m : mods) {
                if (!usable(m)) continue;
                const auto& mf = m.manifest;
                for (const auto& t : mf.contributes.value("fileTemplates", Json::array())) {
                    const std::string command = t.value("command", std::string());
                    const Json patterns = t.value("filePatterns", Json::array());
                    if (!patterns.is_array() || patterns.empty()) {
                        notes.emplace_back(mf.id, "fileTemplates : filePatterns requis");
                        continue;
                    }
                    if (commands.find(command) == commands.end() && !mf.owns_name(command)) {
                        notes.emplace_back(mf.id, "fileTemplates : commande inconnue « " + command + " »");
                        continue;
                    }
                    templates.push_back(Json{{"mod", mf.id}, {"command", command}, {"filePatterns", patterns}});
                }
                // Propositions en ligne pendant la frappe (texte gris au curseur).
                for (const auto& p : mf.contributes.value("inlineCompletionProviders", Json::array())) {
                    const std::string command = p.value("command", std::string());
                    if (commands.find(command) == commands.end() && !mf.owns_name(command)) {
                        notes.emplace_back(mf.id, "inlineCompletionProviders : commande inconnue « " + command + " »");
                        continue;
                    }
                    const std::string when = p.value("when", std::string());
                    if (auto err = check_when(when); !err.empty()) {
                        notes.emplace_back(mf.id, "inlineCompletionProviders : clause when illisible (" + err + ")");
                        continue;
                    }
                    inline_providers.push_back(Json{{"mod", mf.id}, {"command", command}, {"when", when},
                                                    {"languages", p.value("languages", Json::array())}});
                }
                const Json pl = mf.contributes.value("projectLayout", Json::object());
                for (auto& [key, list] : layout.items()) {
                    for (const auto& v : pl.is_object() ? pl.value(key, Json::array()) : Json::array()) {
                        if (v.is_string() && std::find(list.begin(), list.end(), v) == list.end()) list.push_back(v);
                    }
                }
            }
            // Ordre stable : groupe, ordre, titre.
            for (auto& [where, items] : menus.items()) {
                std::stable_sort(items.begin(), items.end(), [](const Json& a, const Json& b) {
                    return std::tuple(a.value("group", std::string()), a.value("order", 0), a.value("title", std::string())) <
                           std::tuple(b.value("group", std::string()), b.value("order", 0), b.value("title", std::string()));
                });
            }
            auto dump = menus.dump() + views.dump() + editors.dump() + templates.dump() + layout.dump() + inline_providers.dump();
            if (dump == ui_published) return;
            ui_published = std::move(dump);
        }
        for (auto& [mod, text] : notes) mod_log(mod, text);
        emit(Json{{"type", "menus"}, {"menus", std::move(menus)}});
        emit(Json{{"type", "views"}, {"views", std::move(views)}});
        emit(Json{{"type", "customEditors"}, {"editors", std::move(editors)}});
        emit(Json{{"type", "fileTemplates"}, {"templates", std::move(templates)}});
        emit(Json{{"type", "projectLayout"}, {"layout", std::move(layout)}});
        emit(Json{{"type", "inlineCompletionProviders"}, {"providers", std::move(inline_providers)}});
    }

    // Sessions des editeurs specialises : l'interface ouvre un fichier dans
    // l'editeur d'un Mod, lui transmet les modifications, demande le texte a
    // enregistrer, puis ferme.
    void editor_message(const std::string& type, const Json& msg) {
        const Json request_id = msg.value("requestId", Json());
        const std::string session = msg.value("session", std::string());
        auto fail = [&](std::string why) {
            if (!request_id.is_null()) emit(Json{{"type", "result"}, {"requestId", request_id}, {"error", std::move(why)}});
        };
        if (session.empty()) return fail("session requise");
        std::optional<std::size_t> target;
        {
            std::lock_guard lock(mutex);
            if (type == "editorOpen") {
                auto it = editor_owner.find(msg.value("editor", std::string()));
                if (it != editor_owner.end()) {
                    target = it->second;
                    editor_sessions[session] = it->second;
                }
            } else if (auto it = editor_sessions.find(session); it != editor_sessions.end()) {
                target = it->second;
                if (type == "editorClose") editor_sessions.erase(it);
            }
        }
        if (!target) return fail(type == "editorOpen" ? "editeur inconnu : " + msg.value("editor", std::string()) : "session inconnue : " + session);
        if (type == "editorOpen") {
            // Le Core lit le fichier : le Mod n'a pas besoin de fs.read pour l'ouvrir.
            const std::string path = msg.value("path", std::string());
            std::string text;
            if (std::ifstream in(path_from_utf8(path), std::ios::binary); in) {
                std::stringstream ss;
                ss << in.rdbuf();
                text = ss.str();
            }
            deliver(*target, Outgoing{"editor/open", Json{{"session", session}, {"editor", msg.value("editor", std::string())}, {"path", path}, {"text", std::move(text)}},
                                      true, request_id});
        } else if (type == "editorEdit") {
            deliver(*target, Outgoing{"editor/edit", Json{{"session", session}, {"edit", msg.value("edit", Json::object())}}, true, request_id});
        } else if (type == "editorSave") {
            deliver(*target, Outgoing{"editor/save", Json{{"session", session}, {"path", msg.value("path", std::string())}}, true, request_id});
        } else {
            deliver(*target, Outgoing{"editor/close", Json{{"session", session}}, false, nullptr});
        }
    }

    // Execute une commande pour `caller` (nullopt : l'interface).
    void execute_command(const std::string& command, Json args, std::optional<std::size_t> caller, Json ui_request_id,
                         std::function<void(rpc::Result)> on_result) {
        std::optional<std::size_t> target;
        std::string refused;
        int code = kCommandUnavailable;
        {
            std::lock_guard lock(mutex);
            auto it = commands.find(command);
            if (it == commands.end()) {
                refused = "commande inconnue : " + command;
            } else if (!it->second.enabled) {
                refused = "commande indisponible : " + command;
            } else {
                target = it->second.mod;
                if (caller && *caller != *target) {
                    const auto* perm = mods[*caller].manifest.permission("commands.execute");
                    if (!perm || !scope_allows(*perm, "commands", command)) {
                        refused = mods[*caller].manifest.id + " n'a pas la permission commands.execute pour " + command;
                        code = kPermissionDenied;
                    }
                }
            }
        }
        if (!refused.empty()) {
            if (on_result) on_result(std::unexpected(rpc::ResponseError{code, refused, nullptr}));
            if (!ui_request_id.is_null()) emit(Json{{"type", "result"}, {"requestId", ui_request_id}, {"error", refused}});
            return;
        }
        Json params{{"command", command}, {"args", args.is_array() ? std::move(args) : Json::array()}};
        if (caller) params["caller"] = mod_id(*caller);
        deliver(*target, Outgoing{"command/execute", std::move(params), true, std::move(ui_request_id), std::move(on_result)});
    }

    std::string mod_id(std::size_t i) const {
        std::lock_guard lock(mutex);
        return mods[i].manifest.id;
    }

    // ── Trace du protocole (Mod API 1.7) ──

    static constexpr std::size_t kTraceMax = 2000;     // messages en attente au plus
    static constexpr std::size_t kTraceText = 16000;   // caracteres par message au plus

    // Appele depuis les fils de lecture et d'ecriture : jamais sous `mutex`.
    void push_trace(const std::string& mod, bool outgoing, std::string_view message) {
        std::string text(message.substr(0, kTraceText));
        if (message.size() > kTraceText) text += "…";
        bool first = false;
        {
            std::lock_guard lock(trace_mutex);
            first = trace_queue.empty();
            if (trace_queue.size() >= kTraceMax) {
                trace_queue.pop_front();
                ++trace_dropped;
            }
            // « out » : du Core vers le Mod.
            trace_queue.push_back(Json{{"type", "trace"}, {"mod", mod}, {"direction", outgoing ? "out" : "in"}, {"message", std::move(text)}});
        }
        if (first) {
            std::weak_ptr<Impl> weak = weak_from_this();
            schedule([weak] {
                if (auto self = weak.lock()) self->flush_trace();
            });
        }
    }

    void flush_trace() {
        std::deque<Json> out;
        std::uint64_t dropped = 0;
        {
            std::lock_guard lock(trace_mutex);
            out.swap(trace_queue);
            std::swap(dropped, trace_dropped);
        }
        if (dropped) emit(Json{{"type", "trace"}, {"mod", ""}, {"direction", "info"}, {"message", std::to_string(dropped) + " message(s) non traces (trop rapides)"}});
        for (auto& e : out) emit(std::move(e));
    }

    // Interface : {"type": "setTrace", "mod": id ou "*", "on": bool}.
    void set_trace(const Json& msg) {
        const std::string which = msg.value("mod", std::string("*"));
        const bool on = msg.value("on", true);
        {
            std::lock_guard lock(mutex);
            for (auto& m : mods) {
                if (which == "*" || m.manifest.id == which) m.trace->on = on;
            }
        }
        emit_list();
    }

    void install_tap(rpc::ChildConnection& c, std::size_t i, const std::string& id) {
        std::shared_ptr<TraceState> ts;
        {
            std::lock_guard lock(mutex);
            ts = mods[i].trace;
        }
        // EUROPA_MODS_TRACE=* ou liste d'identifiants separes par des virgules.
        if (auto env = process::get_env("EUROPA_MODS_TRACE")) {
            const std::string list = "," + *env + ",";
            if (*env == "*" || list.find("," + id + ",") != std::string::npos) ts->on = true;
        }
        std::weak_ptr<Impl> weak = weak_from_this();
        c.peer().set_tap([weak, ts, id](bool outgoing, std::string_view message) {
            (outgoing ? ts->sent : ts->received)++;
            if (!ts->on) return;
            if (auto self = weak.lock()) self->push_trace(id, outgoing, message);
        });
    }

    // ── Services entre Mods (Mod API 1.7) ──

    // Mod qui offre `service` (dans son espace de noms) dans la plage `range`.
    std::optional<std::size_t> service_provider_locked(const std::string& service, const std::string& range) const {
        for (std::size_t i = 0; i < mods.size(); ++i) {
            const auto& m = mods[i];
            if (m.state == State::Incompatible || m.state == State::Disabled) continue;
            auto it = m.manifest.services.find(service);
            if (it == m.manifest.services.end() || !it->is_string() || !m.manifest.owns_name(service)) continue;
            if (range.empty() || range == "*" || satisfies(it->get<std::string>(), range)) return i;
        }
        return std::nullopt;
    }

    // services/call {service, method, params, version} du Mod `caller`.
    void call_service(std::size_t caller, const Json& params, rpc::Responder respond) {
        const std::string service = params.value("service", std::string());
        const std::string method = params.value("method", std::string());
        const std::string range = params.value("version", std::string("*"));
        std::optional<std::size_t> target;
        std::string refused, caller_id;
        int code = kCommandUnavailable;
        {
            std::lock_guard lock(mutex);
            caller_id = mods[caller].manifest.id;
            target = service_provider_locked(service, range);
            if (service.empty() || method.empty()) {
                refused = "service et method requis";
                code = rpc::codes::InvalidParams;
            } else if (!target) {
                refused = "service indisponible : " + service + (range == "*" ? std::string() : " " + range);
            } else if (*target != caller) {
                const auto* perm = mods[caller].manifest.permission("mod.services");
                if (!perm || !scope_allows(*perm, "services", service)) {
                    refused = caller_id + " n'a pas la permission mod.services pour " + service;
                    code = kPermissionDenied;
                }
            }
        }
        if (!refused.empty()) {
            respond(std::unexpected(rpc::ResponseError{code, refused, nullptr}));
            return;
        }
        Json p{{"service", service}, {"method", method}, {"params", params.value("params", Json())}, {"caller", caller_id}};
        deliver(*target, Outgoing{"services/handle", std::move(p), true, nullptr, [respond](rpc::Result r) { respond(std::move(r)); }});
    }

    Json services_locked() const {
        Json out = Json::array();
        for (const auto& m : mods) {
            if (m.state == State::Incompatible || m.state == State::Disabled) continue;
            for (const auto& [name, version] : m.manifest.services.items()) {
                if (!m.manifest.owns_name(name)) continue;
                out.push_back(Json{{"service", name}, {"version", version}, {"mod", m.manifest.id}, {"state", to_string(m.state)}});
            }
        }
        return out;
    }

    // ── Questions a l'utilisateur (Mod API 1.6) ──

    // Reponse de l'interface : null si l'utilisateur a annule.
    void prompt_result(const Json& msg) {
        std::optional<rpc::Responder> respond;
        {
            std::lock_guard lock(mutex);
            auto it = prompts.find(msg.value("promptId", std::string()));
            if (it == prompts.end()) return;
            respond = it->second.second;
            prompts.erase(it);
        }
        (*respond)(msg.value("result", Json()));
    }

    // Mod arrete : ses questions sont annulees (reponse null), l'interface les ferme.
    void cancel_prompts(std::size_t i) {
        std::vector<std::pair<std::string, rpc::Responder>> cancelled;
        {
            std::lock_guard lock(mutex);
            for (auto it = prompts.begin(); it != prompts.end();) {
                if (it->second.first == i) {
                    cancelled.emplace_back(it->first, it->second.second);
                    it = prompts.erase(it);
                } else {
                    ++it;
                }
            }
        }
        for (auto& [id, respond] : cancelled) {
            respond(nullptr);
            emit(Json{{"type", "promptClosed"}, {"promptId", id}});
        }
    }

    // ── Renommage de fichiers (Mod API 1.6) ──

    // Avant un deplacement ou un renommage : les Mods participants
    // (contributes.renameParticipants) renvoient des WorkspaceEdit (packages,
    // imports, references) que l'interface applique avant de deplacer.
    void will_rename(const Json& msg) {
        const Json request_id = msg.value("requestId", Json());
        const Json files = msg.value("files", Json::array());
        std::vector<std::size_t> targets;
        {
            std::lock_guard lock(mutex);
            for (const auto& p : rename_participants) {
                bool match = false;
                for (const auto& f : files) {
                    for (const char* k : {"oldPath", "newPath"}) {
                        const std::string path = f.value(k, std::string());
                        const std::string name = path_to_utf8(path_from_utf8(path).filename());
                        for (const auto& g : p.patterns) match = match || glob_match(g, name) || glob_match(g, path);
                        // Un dossier deplace contient peut-etre des fichiers concernes.
                        match = match || (!path.empty() && std::filesystem::is_directory(path_from_utf8(path)));
                    }
                }
                if (match && usable(mods[p.mod]) && std::find(targets.begin(), targets.end(), p.mod) == targets.end()) targets.push_back(p.mod);
            }
        }
        struct Collect {
            std::mutex m;
            Json edits = Json::array();
            Json participants = Json::array();
            std::size_t pending = 0;
            bool sent = false;
        };
        auto col = std::make_shared<Collect>();
        col->pending = targets.size();
        std::weak_ptr<Impl> weak = weak_from_this();
        auto send = [weak, col, request_id]() {
            auto self = weak.lock();
            Json result;
            {
                std::lock_guard lock(col->m);
                if (col->sent) return;
                col->sent = true;
                result = Json{{"edits", col->edits}, {"participants", col->participants}};
            }
            if (self) self->emit(Json{{"type", "result"}, {"requestId", request_id}, {"result", std::move(result)}});
        };
        if (targets.empty()) return send();
        const auto budget = std::chrono::milliseconds(msg.value("timeoutMs", 10000));
        std::thread([send, budget] {
            std::this_thread::sleep_for(budget);
            send();
        }).detach();
        for (auto i : targets) {
            const std::string id = mod_id(i);
            deliver(i, Outgoing{"files/willRename", Json{{"files", files}}, true, nullptr, [col, send, id](rpc::Result r) {
                                    bool last = false;
                                    {
                                        std::lock_guard lock(col->m);
                                        if (r && r->is_object() && (r->contains("changes") || r->contains("documentChanges"))) {
                                            col->edits.push_back(*r);
                                            col->participants.push_back(id);
                                        }
                                        last = --col->pending == 0;
                                    }
                                    if (last) send();
                                }});
        }
    }

    // ── Contexte (clauses when) ──

    // `values` : { cle: valeur } (null retire la cle).
    void set_context(const Json& values, std::string_view source) {
        Json changed = Json::object();
        {
            std::lock_guard lock(mutex);
            for (const auto& [k, v] : values.items()) {
                if (v.is_null()) {
                    if (context.erase(k) > 0) changed[k] = nullptr;
                } else if (auto it = context.find(k); it == context.end() || *it != v) {
                    context[k] = v;
                    changed[k] = v;
                }
            }
        }
        if (changed.empty()) return;
        emit(Json{{"type", "context"}, {"values", changed}, {"source", source}});
        publish("core.context.changed", Json{{"values", changed}, {"source", source}}, "core");
        emit_commands();
    }

    // ── Evenements entre composants ──

    // Transmet `event` aux Mods abonnes (sauf `except`, l'emetteur).
    void publish(const std::string& event, Json data, const std::string& source, std::optional<std::size_t> except = std::nullopt) {
        std::vector<std::shared_ptr<rpc::ChildConnection>> targets;
        {
            std::lock_guard lock(mutex);
            for (std::size_t i = 0; i < mods.size(); ++i) {
                const auto& m = mods[i];
                if ((except && *except == i) || m.state != State::Running || !m.conn) continue;
                for (const auto& pattern : m.subscriptions) {
                    if (event_matches(pattern, event)) {
                        targets.push_back(m.conn);
                        break;
                    }
                }
            }
        }
        if (targets.empty()) return;
        const Json params{{"event", event}, {"source", source}, {"data", std::move(data)}};
        for (auto& c : targets) c->peer().notify("events/notify", params);
    }

    void mod_log(const std::string& mod, std::string text) { emit(Json{{"type", "log"}, {"mod", mod}, {"text", std::move(text)}}); }

    // ── Parametres ──

    bool has_settings_files() const { return !config.user_settings_file.empty() || !config.workspace_settings_file.empty(); }

    // Relit les couches (fichiers, ou parametres fusionnes donnes par l'interface).
    void load_settings_layers(const Json* merged = nullptr) {
        Json user, workspace;
        if (has_settings_files()) {
            user = read_json_file(config.user_settings_file);
            workspace = read_json_file(config.workspace_settings_file);
        } else {
            user = merged ? *merged : config.settings;
            workspace = Json::object();
        }
        std::lock_guard lock(mutex);
        if (merged && !has_settings_files()) config.settings = *merged;
        user_settings = std::move(user);
        workspace_settings = std::move(workspace);
    }

    // Recalcule les parametres effectifs ; previent les Mods dont les valeurs changent.
    void refresh_settings(bool notify) {
        std::vector<std::pair<std::shared_ptr<rpc::ChildConnection>, Json>> running;
        std::vector<std::string> changed_ids;
        std::vector<std::pair<std::string, std::string>> warnings;
        {
            std::lock_guard lock(mutex);
            for (auto& m : mods) {
                std::vector<std::string> w;
                Json fresh = effective_settings(m.manifest.settings_schema, user_settings.value(m.manifest.id, Json::object()),
                                                workspace_settings.value(m.manifest.id, Json::object()), &w);
                for (auto& line : w) warnings.emplace_back(m.manifest.id, "parametre ignore : " + line);
                if (fresh == m.settings) continue;
                m.settings = std::move(fresh);
                changed_ids.push_back(m.manifest.id);
                if (notify && m.state == State::Running && m.conn) running.emplace_back(m.conn, Json{{"settings", m.settings}});
            }
        }
        for (auto& [mod, line] : warnings) mod_log(mod, line);
        if (!notify) return;
        for (auto& [c, params] : running) c->peer().notify("settings/didChange", params);
        for (auto& id : changed_ids) publish("core.settings.changed", Json{{"mod", id}}, "core");
        if (!changed_ids.empty()) emit_list();
    }

    // Ecrit un parametre du Mod i (settings/update, ou l'interface).
    rpc::Result update_setting(std::size_t i, const Json& params) {
        const std::string key = params.value("key", std::string());
        const std::string target = params.value("target", std::string("user"));
        const Json value = params.value("value", Json());
        if (key.empty()) return std::unexpected(rpc::ResponseError{rpc::codes::InvalidParams, "key manquant", nullptr});
        if (target != "user" && target != "workspace") {
            return std::unexpected(rpc::ResponseError{rpc::codes::InvalidParams, "target : user ou workspace", nullptr});
        }
        std::string id;
        Json schema;
        {
            std::lock_guard lock(mutex);
            id = mods[i].manifest.id;
            schema = mods[i].manifest.settings_schema;
        }
        const Json* props = schema.contains("properties") ? &schema["properties"] : nullptr;
        if (props && props->is_object() && !props->contains(key)) {
            return std::unexpected(rpc::ResponseError{rpc::codes::InvalidParams, id + " : parametre inconnu « " + key + " »", nullptr});
        }
        if (!value.is_null() && props && props->contains(key)) {
            if (auto err = validate_setting((*props)[key], value); !err.empty()) {
                return std::unexpected(rpc::ResponseError{rpc::codes::InvalidParams, key + " : " + err, nullptr});
            }
        }
        if (!setting_scope_allows(schema, key, target)) {
            return std::unexpected(rpc::ResponseError{rpc::codes::InvalidParams, key + " ne peut pas etre defini dans la couche " + target, nullptr});
        }
        if (has_settings_files()) {
            const auto& file = target == "user" ? config.user_settings_file : config.workspace_settings_file;
            if (file.empty()) return std::unexpected(rpc::ResponseError{rpc::codes::InvalidParams, "aucun fichier de parametres " + target, nullptr});
            Json all = read_json_file(file);
            Json& section = all[id];
            if (!section.is_object()) section = Json::object();
            if (value.is_null()) {
                section.erase(key);
            } else {
                section[key] = value;
            }
            if (section.empty()) all.erase(id);
            std::error_code ec;
            std::filesystem::create_directories(file.parent_path(), ec);
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            if (!out) return std::unexpected(rpc::ResponseError{rpc::codes::InternalError, "ecriture impossible : " + path_to_utf8(file), nullptr});
            out << all.dump(2) << '\n';
            out.close();
            load_settings_layers();
        } else {
            // Sans fichiers (tests, integrations) : en memoire seulement.
            std::lock_guard lock(mutex);
            Json& layer = target == "user" ? user_settings : workspace_settings;
            if (value.is_null()) {
                if (layer.contains(id)) layer[id].erase(key);
            } else {
                layer[id][key] = value;
            }
        }
        refresh_settings(true);
        std::lock_guard lock(mutex);
        return Json{{"settings", mods[i].settings}};
    }

    // ── Documents et fichiers ──

    static std::string lower(std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    }

    // Type de document d'un fichier : le plus precis (nom exact, puis
    // extension la plus longue, puis motif), a priorite egale le premier Mod.
    Json document_type(const std::string& path_utf8) const {
        const auto p = path_from_utf8(path_utf8);
        const std::string name = lower(path_to_utf8(p.filename()));
        Json best;
        int best_score = -1;
        Json candidates = Json::array();
        std::lock_guard lock(mutex);
        for (const auto& t : document_types) {
            int score = -1;
            for (const auto& f : t.value("filenames", Json::array())) {
                if (f.is_string() && lower(f.get<std::string>()) == name) score = std::max(score, 3000);
            }
            for (const auto& e : t.value("extensions", Json::array())) {
                if (!e.is_string()) continue;
                const auto ext = lower(e.get<std::string>());
                if (name.size() > ext.size() && name.ends_with(ext)) score = std::max(score, 1000 + static_cast<int>(ext.size()));
            }
            for (const auto& g : t.value("patterns", Json::array())) {
                if (g.is_string() && (glob_match(g.get<std::string>(), name) || glob_match(g.get<std::string>(), path_utf8))) score = std::max(score, 500);
            }
            if (score < 0) continue;
            score += t.value("priority", 0);
            candidates.push_back(t);
            if (score > best_score) {
                best_score = score;
                best = t;
            }
        }
        return Json{{"type", best}, {"candidates", std::move(candidates)}};
    }

    void load_document_types() {
        std::lock_guard lock(mutex);
        document_types.clear();
        save_participants.clear();
        rename_participants.clear();
        for (std::size_t i = 0; i < mods.size(); ++i) {
            const auto& m = mods[i];
            if (!usable(m)) continue;
            for (const auto& t : m.manifest.contributes.value("documentTypes", Json::array())) {
                if (!t.is_object() || t.value("id", std::string()).empty()) continue;
                Json j = t;
                j["mod"] = m.manifest.id;
                document_types.push_back(std::move(j));
            }
            // Un langage declare est aussi un type de document texte.
            for (const auto& l : m.manifest.contributes.value("languages", Json::array())) {
                if (!l.is_object() || l.value("id", std::string()).empty()) continue;
                Json j{{"id", l["id"]},
                       {"name", l.value("aliases", Json::array()).empty() ? l["id"] : l["aliases"][0]},
                       {"language", l["id"]},
                       {"extensions", l.value("extensions", Json::array())},
                       {"filenames", l.value("filenames", Json::array())},
                       {"mod", m.manifest.id},
                       {"priority", -1}};  // un documentType explicite l'emporte
                document_types.push_back(std::move(j));
            }
            for (const auto& sp : m.manifest.contributes.value("saveParticipants", Json::array())) {
                SaveParticipant p{i, {}, {}};
                for (const auto& l : sp.value("languages", Json::array())) {
                    if (l.is_string()) p.languages.push_back(l.get<std::string>());
                }
                for (const auto& g : sp.value("patterns", Json::array())) {
                    if (g.is_string()) p.patterns.push_back(g.get<std::string>());
                }
                save_participants.push_back(std::move(p));
            }
            for (const auto& rp : m.manifest.contributes.value("renameParticipants", Json::array())) {
                SaveParticipant p{i, {}, {}};
                for (const auto& g : rp.value("filePatterns", Json::array())) {
                    if (g.is_string()) p.patterns.push_back(g.get<std::string>());
                }
                if (!p.patterns.empty()) rename_participants.push_back(std::move(p));
            }
        }
    }

    void emit_document_types() {
        Json types = Json::array(), participants = Json::array(), renames = Json::array();
        {
            std::lock_guard lock(mutex);
            for (const auto& t : document_types) types.push_back(t);
            for (const auto& p : save_participants) {
                participants.push_back(Json{{"mod", mods[p.mod].manifest.id}, {"languages", p.languages}, {"patterns", p.patterns}});
            }
            for (const auto& p : rename_participants) renames.push_back(Json{{"mod", mods[p.mod].manifest.id}, {"filePatterns", p.patterns}});
        }
        emit(Json{{"type", "documentTypes"}, {"types", std::move(types)}, {"saveParticipants", std::move(participants)}, {"renameParticipants", std::move(renames)}});
    }

    // Le Mod i peut-il lire (write = false) ou ecrire ce chemin ? Son propre
    // dossier est toujours lisible. Message d'erreur si refuse.
    std::string check_fs(std::size_t i, const std::filesystem::path& path, bool write) const {
        Manifest mf;
        PathScope vars;
        {
            std::lock_guard lock(mutex);
            mf = mods[i].manifest;
            vars.workspace = config.workspace;
            vars.folders = config.folders;
            vars.mod_dir = mf.dir;
        }
        if (path.empty() || path.is_relative()) return "chemin absolu attendu";
        if (!write && path_in_scope(path, Json::array({"${modDir}"}), vars)) return {};
        const char* wanted = write ? "fs.write" : "fs.read";
        const Permission* perm = mf.permission(wanted);
        if (!perm && !write) perm = mf.permission("fs.write");  // ecrire implique lire
        if (!perm) return mf.id + " n'a pas la permission " + wanted;
        if (!path_in_scope(path, perm->scope.value("paths", Json::array()), vars)) {
            return mf.id + " : " + path_to_utf8(path) + " hors de la portee de " + perm->id;
        }
        return {};
    }

    // Changements releves pour l'abonnement « id.du.mod/id ».
    void on_watch(const std::string& sub, const std::vector<FileWatcher::Change>& changes) {
        const auto slash = sub.find('/');
        const std::string mod = sub.substr(0, slash), id = sub.substr(slash + 1);
        Json list = Json::array();
        for (const auto& c : changes) list.push_back(Json{{"path", c.path}, {"type", c.type}});
        std::shared_ptr<rpc::ChildConnection> conn;
        {
            std::lock_guard lock(mutex);
            if (auto i = find_locked(mod); i && mods[*i].state == State::Running) conn = mods[*i].conn;
        }
        if (conn) conn->peer().notify("fs/didChange", Json{{"id", id}, {"changes", std::move(list)}});
    }

    // Fichiers modifies par le Core (fs/*) ou l'interface : Mods et bus prevenus.
    void files_changed(const Json& changes, const std::string& source) {
        if (changes.empty()) return;
        emit(Json{{"type", "filesChanged"}, {"changes", changes}, {"source", source}});
        publish("core.files.changed", Json{{"changes", changes}, {"source", source}}, "core");
    }

    rpc::Result fs_request(std::size_t i, const std::string& op, const Json& params) {
        auto fail = [](int code, std::string m) -> rpc::Result { return std::unexpected(rpc::ResponseError{code, std::move(m), nullptr}); };
        const auto path = path_from_utf8(params.value("path", std::string()));
        const bool write = op == "write" || op == "mkdir" || op == "delete" || op == "rename";
        if (auto err = check_fs(i, path, write); !err.empty()) return fail(kPermissionDenied, err);
        std::error_code ec;
        const std::string id = mod_id(i);
        if (op == "stat") {
            const auto st = std::filesystem::status(path, ec);
            if (ec || !std::filesystem::exists(st)) return Json{{"exists", false}};
            Json j{{"exists", true}, {"type", std::filesystem::is_directory(st) ? "directory" : "file"}};
            if (!std::filesystem::is_directory(st)) j["size"] = std::filesystem::file_size(path, ec);
            const auto t = std::filesystem::last_write_time(path, ec);
            j["mtime"] = std::chrono::duration_cast<std::chrono::milliseconds>(t.time_since_epoch()).count();
            return j;
        }
        if (op == "list") {
            Json out = Json::array();
            for (auto it = std::filesystem::directory_iterator(path, ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
                std::error_code e2;
                out.push_back(Json{{"name", path_to_utf8(it->path().filename())}, {"type", it->is_directory(e2) ? "directory" : "file"}});
            }
            if (ec) return fail(rpc::codes::InvalidParams, path_to_utf8(path) + " : " + ec.message());
            return out;
        }
        if (op == "read") {
            std::ifstream in(path, std::ios::binary);
            if (!in) return fail(rpc::codes::InvalidParams, "lecture impossible : " + path_to_utf8(path));
            std::stringstream ss;
            ss << in.rdbuf();
            std::string data = ss.str();
            if (params.value("encoding", std::string("utf8")) == "base64") return Json{{"base64", base64_encode(data)}};
            return Json{{"text", std::move(data)}};
        }
        if (op == "write") {
            const bool existed = std::filesystem::exists(path, ec);
            std::string data;
            if (params.contains("base64")) {
                data = base64_decode(params.value("base64", std::string()));
            } else {
                data = params.value("text", std::string());
            }
            if (params.value("createParents", true)) std::filesystem::create_directories(path.parent_path(), ec);
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            if (!out) return fail(rpc::codes::InvalidParams, "ecriture impossible : " + path_to_utf8(path));
            out << data;
            out.close();
            files_changed(Json::array({Json{{"path", path_to_utf8(path)}, {"type", existed ? "changed" : "created"}}}), id);
            return Json::object();
        }
        if (op == "mkdir") {
            std::filesystem::create_directories(path, ec);
            if (ec) return fail(rpc::codes::InvalidParams, ec.message());
            files_changed(Json::array({Json{{"path", path_to_utf8(path)}, {"type", "created"}}}), id);
            return Json::object();
        }
        if (op == "delete") {
            if (params.value("recursive", false)) {
                std::filesystem::remove_all(path, ec);
            } else {
                std::filesystem::remove(path, ec);
            }
            if (ec) return fail(rpc::codes::InvalidParams, ec.message());
            files_changed(Json::array({Json{{"path", path_to_utf8(path)}, {"type", "deleted"}}}), id);
            return Json::object();
        }
        if (op == "rename") {
            const auto to = path_from_utf8(params.value("to", std::string()));
            if (auto err = check_fs(i, to, true); !err.empty()) return fail(kPermissionDenied, err);
            std::filesystem::create_directories(to.parent_path(), ec);
            std::filesystem::rename(path, to, ec);
            if (ec) return fail(rpc::codes::InvalidParams, ec.message());
            files_changed(Json::array({Json{{"path", path_to_utf8(path)}, {"type", "deleted"}, {"renamedTo", path_to_utf8(to)}},
                                       Json{{"path", path_to_utf8(to)}, {"type", "created"}, {"renamedFrom", path_to_utf8(path)}}}),
                          id);
            return Json::object();
        }
        return fail(rpc::codes::MethodNotFound, "fs/" + op);
    }

    static std::string base64_encode(std::string_view in) {
        static constexpr char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        unsigned v = 0;
        int bits = -6;
        for (unsigned char c : in) {
            v = (v << 8) + c;
            bits += 8;
            while (bits >= 0) {
                out += t[(v >> bits) & 0x3F];
                bits -= 6;
            }
        }
        if (bits > -6) out += t[((v << 8) >> (bits + 8)) & 0x3F];
        while (out.size() % 4) out += '=';
        return out;
    }

    static std::string base64_decode(std::string_view in) {
        std::string out;
        unsigned v = 0;
        int bits = -8;
        for (char c : in) {
            int d;
            if (c >= 'A' && c <= 'Z') d = c - 'A';
            else if (c >= 'a' && c <= 'z') d = c - 'a' + 26;
            else if (c >= '0' && c <= '9') d = c - '0' + 52;
            else if (c == '+') d = 62;
            else if (c == '/') d = 63;
            else continue;
            v = (v << 6) + static_cast<unsigned>(d);
            bits += 6;
            if (bits >= 0) {
                out += static_cast<char>((v >> bits) & 0xFF);
                bits -= 8;
            }
        }
        return out;
    }

    // Chemins touches par un WorkspaceEdit (changes et documentChanges).
    static std::vector<std::filesystem::path> edit_paths(const Json& edit) {
        std::vector<std::filesystem::path> out;
        const Json changes = edit.value("changes", Json::object());
        for (const auto& [uri, edits] : changes.items()) out.push_back(uri_to_path(uri));
        for (const auto& dc : edit.value("documentChanges", Json::array())) {
            if (dc.contains("textDocument")) out.push_back(uri_to_path(dc["textDocument"].value("uri", std::string())));
            for (const char* k : {"uri", "oldUri", "newUri"}) {
                if (dc.contains(k)) out.push_back(uri_to_path(dc.value(k, std::string())));
            }
        }
        return out;
    }

    // Avant l'enregistrement : modifications des Mods participants.
    void will_save(const Json& msg) {
        const std::string path = msg.value("path", std::string());
        std::string language = msg.value("language", std::string());
        const Json request_id = msg.value("requestId", Json());
        std::vector<std::size_t> targets;
        std::string text;
        {
            std::lock_guard lock(mutex);
            if (auto d = docs.find(path); d != docs.end()) {
                text = d->second.text;
                if (language.empty()) language = d->second.language;
            }
            const std::string name = path_to_utf8(path_from_utf8(path).filename());
            for (const auto& p : save_participants) {
                bool match = p.languages.empty() && p.patterns.empty();
                for (const auto& l : p.languages) match = match || l == language || l == "*";
                for (const auto& g : p.patterns) match = match || glob_match(g, name) || glob_match(g, path);
                if (match && usable(mods[p.mod]) && std::find(targets.begin(), targets.end(), p.mod) == targets.end()) targets.push_back(p.mod);
            }
        }
        struct Collect {
            std::mutex m;
            Json edits = Json::array();
            Json participants = Json::array();
            std::size_t pending = 0;
            bool sent = false;
        };
        auto col = std::make_shared<Collect>();
        col->pending = targets.size();
        std::weak_ptr<Impl> weak = weak_from_this();
        const std::string uri = path_to_uri(path_from_utf8(path));
        auto send = [weak, col, request_id, uri, path]() {
            auto self = weak.lock();
            Json result;
            {
                std::lock_guard lock(col->m);
                if (col->sent) return;
                col->sent = true;
                Json changes = Json::object();
                if (!col->edits.empty()) changes[uri] = col->edits;
                result = Json{{"path", path}, {"edit", {{"changes", changes}}}, {"participants", col->participants}};
            }
            if (self) self->emit(Json{{"type", "result"}, {"requestId", request_id}, {"result", std::move(result)}});
        };
        if (targets.empty()) {
            send();
            return;
        }
        // Delai global : l'enregistrement ne doit jamais attendre longtemps.
        const auto budget = std::chrono::milliseconds(msg.value("timeoutMs", 1500));
        std::thread([send, budget] {
            std::this_thread::sleep_for(budget);
            send();
        }).detach();
        for (auto i : targets) {
            const std::string id = mod_id(i);
            deliver(i, Outgoing{"documents/willSave", Json{{"path", path}, {"language", language}, {"text", text}, {"reason", msg.value("reason", std::string("manual"))}},
                                true, nullptr, [col, send, id](rpc::Result r) {
                                    bool last = false;
                                    {
                                        std::lock_guard lock(col->m);
                                        if (r) {
                                            const Json edits = r->is_array() ? *r : r->value("edits", Json::array());
                                            for (const auto& e : edits) col->edits.push_back(e);
                                            if (!edits.empty()) col->participants.push_back(id);
                                        }
                                        last = --col->pending == 0;
                                    }
                                    if (last) send();
                                }});
        }
    }

    // ── Taches ──

    // ${workspace}, ${workspaceFolder}, puis ${exe}, ${platform}, ${modDir}.
    std::string expand_task(std::string_view text, const Manifest* mod) const {
        std::string out(text);
        const std::string ws = path_to_utf8(config.workspace);
        for (std::string_view key : {"${workspaceFolder}", "${workspace}"}) {
            for (auto p = out.find(key); p != std::string::npos; p = out.find(key, p + ws.size())) out.replace(p, key.size(), ws);
        }
        if (mod) return expand_variables(out, *mod);
        Manifest none;
        return expand_variables(out, none);
    }

    // Definition de tache depuis JSON (manifeste, tasks/define, tasks/run).
    Expected<TaskDefinition> task_from_json(const Json& j, const Manifest* mod, const std::string& owner) const {
        TaskDefinition t;
        t.name = j.value("name", std::string());
        t.label = j.value("label", std::string());
        t.owner = owner;
        t.group = j.value("group", std::string());
        const std::string command = expand_task(j.value("command", std::string()), mod);
        if (command.empty() && !j.contains("dependsOn")) return make_error(ErrorCode::InvalidArgument, "tache " + t.name + " : command manquant");
        auto program = path_from_utf8(command);
        // Chemin relatif avec dossier : relatif au Mod (outil livre avec lui).
        if (mod && program.has_parent_path() && program.is_relative()) program = mod->dir / program;
        t.program = program;
        for (const auto& a : j.value("args", Json::array())) {
            if (a.is_string()) t.args.push_back(expand_task(a.get<std::string>(), mod));
        }
        auto cwd = path_from_utf8(expand_task(j.value("cwd", std::string()), mod));
        t.cwd = cwd.empty() ? config.workspace : (cwd.is_relative() ? config.workspace / cwd : cwd);
        if (auto env = j.find("env"); env != j.end() && env->is_object()) {
            for (const auto& [k, v] : env->items()) {
                if (v.is_string()) t.env.emplace_back(k, expand_task(v.get<std::string>(), mod));
            }
        }
        t.input = j.value("input", std::string());
        t.background = j.value("background", false);
        t.capture = j.value("capture", false);
        for (const auto& d : j.value("dependsOn", Json::array())) {
            if (d.is_string()) t.depends_on.push_back(d.get<std::string>());
        }
        t.parallel_dependencies = j.value("dependsOrder", std::string("sequence")) == "parallel";
        const Json pm = j.value("problemMatcher", j.value("problemMatchers", Json()));
        for (const auto& m : pm.is_array() ? pm : Json::array({pm})) {
            if (m.is_string()) {
                t.matcher_names.push_back(m.get<std::string>());
            } else if (m.is_object()) {
                auto parsed = ProblemMatcher::from_json(m);
                if (!parsed) return std::unexpected(parsed.error());
                t.matchers.push_back(std::move(*parsed));
            }
        }
        // Tache composee (seulement des dependances) : rien a lancer elle-meme.
        if (command.empty()) {
#if defined(_WIN32)
            t.program = "cmd.exe";
            t.args = {"/c", "exit", "0"};
#else
            t.program = "true";
#endif
        }
        return t;
    }

    void emit_task_definitions() {
        if (!task_manager) return;
        Json defs = Json::array();
        for (const auto& d : task_manager->definitions()) defs.push_back(d.to_json());
        emit(Json{{"type", "tasks"}, {"definitions", std::move(defs)}});
    }

    // Evenement du gestionnaire de taches (fils internes).
    void on_task_event(const Json& e) {
        const std::string event = e.value("event", std::string());
        const std::string run_id = e.value("runId", std::string());
        const std::string owner = e.value("owner", std::string());
        const std::string key = "task:" + (e.value("task", std::string()).empty() ? e.value("label", std::string()) : e.value("task", std::string()));
        if (event == "diagnostics") {
            std::set<std::string> fresh, stale;
            const Json files = e.value("files", Json::object());
            for (const auto& [path, list] : files.items()) {
                fresh.insert(path);
                emit(Json{{"type", "diagnostics"}, {"server", key}, {"path", path}, {"diagnostics", list}});
            }
            {
                std::lock_guard lock(mutex);
                auto& known = task_diagnostic_paths[key];
                for (const auto& p : known) {
                    if (!fresh.contains(p)) stale.insert(p);
                }
                known = fresh;
            }
            for (const auto& p : stale) emit(Json{{"type", "diagnostics"}, {"server", key}, {"path", p}, {"diagnostics", Json::array()}});
            return;
        }
        if (event == "started") {
            // Nouvelle execution : les problemes de la precedente disparaissent.
            std::set<std::string> old;
            {
                std::lock_guard lock(mutex);
                old = std::exchange(task_diagnostic_paths[key], {});
            }
            for (const auto& p : old) emit(Json{{"type", "diagnostics"}, {"server", key}, {"path", p}, {"diagnostics", Json::array()}});
        }
        Json ui = e;
        ui["type"] = "task";
        emit(ui);
        // Proprietaire (Mod) : etats, et sortie s'il l'a demandee.
        std::shared_ptr<rpc::ChildConnection> conn;
        bool forward = event != "output";
        {
            std::lock_guard lock(mutex);
            if (event == "output") forward = task_forward_output.contains(run_id);
            if (forward && owner != "ui") {
                if (auto i = find_locked(owner); i && mods[*i].state == State::Running) conn = mods[*i].conn;
            }
        }
        if (conn) conn->peer().notify("tasks/didChange", e);
        if (event == "started" || event == "ended") {
            Json data = e;
            data.erase("event");
            data.erase("stdout");
            data.erase("stderr");
            publish("core.task." + event, std::move(data), "core");
        }
        if (event == "ended") {
            std::optional<rpc::Responder> waiter;
            {
                std::lock_guard lock(mutex);
                task_forward_output.erase(run_id);
                if (auto it = task_waiters.find(run_id); it != task_waiters.end()) {
                    waiter = std::move(it->second);
                    task_waiters.erase(it);
                } else {
                    task_recent_ends.emplace_back(run_id, e);
                    if (task_recent_ends.size() > 64) task_recent_ends.pop_front();
                }
            }
            if (waiter) (*waiter)(e);
        }
    }

    // Lance une tache pour `caller` (nullopt : l'interface). Renvoie runId.
    rpc::Result start_task(const Json& params, std::optional<std::size_t> caller) {
        if (!task_manager) return rpc_error("gestionnaire de taches indisponible");
        std::string owner = "ui";
        Manifest mod_copy;
        const Manifest* mod = nullptr;
        if (caller) {
            std::lock_guard lock(mutex);
            mod_copy = mods[*caller].manifest;
            owner = mod_copy.id;
            mod = &mod_copy;
        }
        Expected<std::string> id = make_error(ErrorCode::Internal, "");
        std::string exe;
        if (params.contains("task") && params["task"].is_string()) {
            exe = params["task"].get<std::string>();
            if (mod && !mod->permission("process.spawn")) {
                return std::unexpected(rpc::ResponseError{kPermissionDenied, owner + " n'a pas la permission process.spawn", nullptr});
            }
            id = task_manager->run(exe);
        } else {
            auto def = task_from_json(params, mod, owner);
            if (!def) return std::unexpected(rpc::ResponseError{rpc::codes::InvalidParams, def.error().message(), nullptr});
            if (mod) {
                const auto* perm = mod->permission("process.spawn");
                if (!perm) return std::unexpected(rpc::ResponseError{kPermissionDenied, owner + " n'a pas la permission process.spawn", nullptr});
                const auto stem = executable_stem(path_to_utf8(def->program));
                if (!scope_allows(*perm, "executables", stem)) {
                    return std::unexpected(rpc::ResponseError{kPermissionDenied, owner + " : process.spawn ne couvre pas « " + stem + " »", nullptr});
                }
            }
            id = task_manager->run(std::move(*def));
        }
        if (!id) return std::unexpected(rpc::ResponseError{rpc::codes::InvalidParams, id.error().message(), nullptr});
        if (params.value("forwardOutput", false)) {
            std::lock_guard lock(mutex);
            task_forward_output.insert(*id);
        }
        return Json{{"runId", *id}};
    }

    // tools/detect : outil installe ? chemin et version (dans un fil a part).
    Json detect_tool(const Json& params) {
        const std::string cache_key = params.dump();
        {
            std::lock_guard lock(mutex);
            if (auto it = tool_cache.find(cache_key); it != tool_cache.end() && !params.value("refresh", false)) return it->second;
        }
        std::vector<std::filesystem::path> candidates;
        for (const auto& p : params.value("paths", Json::array())) {
            if (p.is_string() && !p.get<std::string>().empty()) candidates.push_back(path_from_utf8(expand_task(p.get<std::string>(), nullptr)));
        }
        for (const auto& n : params.value("names", Json::array({params.value("name", std::string())}))) {
            if (!n.is_string() || n.get<std::string>().empty()) continue;
            if (auto found = process::find_executable(n.get<std::string>())) candidates.push_back(*found);
        }
        Json result{{"found", false}};
        for (const auto& c : candidates) {
            std::error_code ec;
            if (!std::filesystem::exists(c, ec)) continue;
            result = Json{{"found", true}, {"path", path_to_utf8(c)}};
            const Json args = params.value("versionArgs", Json::array({"--version"}));
            if (!args.empty()) {
                process::Spec spec;
                spec.program = c;
                for (const auto& a : args) {
                    if (a.is_string()) spec.args.push_back(a.get<std::string>());
                }
                spec.kill_tree = true;
                auto out = run_with_timeout(spec, std::chrono::milliseconds(params.value("timeoutMs", 10000)));
                result["output"] = out;
                std::string pattern = params.value("versionRegex", std::string(R"((\d+(?:\.\d+)+))"));
                try {
                    std::smatch m;
                    if (std::regex_search(out, m, std::regex(pattern)) && m.size() > 1) result["version"] = m[1].str();
                } catch (const std::regex_error&) {
                }
                if (auto range = params.value("version", std::string()); !range.empty()) {
                    result["satisfies"] = result.contains("version") && satisfies(result["version"].get<std::string>(), range);
                }
            }
            break;
        }
        std::lock_guard lock(mutex);
        tool_cache[cache_key] = result;
        return result;
    }

    // Sortie (stdout + stderr) d'une commande courte, tuee apres `timeout`.
    static std::string run_with_timeout(const process::Spec& spec, std::chrono::milliseconds timeout) {
        auto child = process::Child::spawn(spec);
        if (!child) return {};
        std::shared_ptr<process::Child> c = std::move(*child);
        c->close_stdin();
        std::mutex m;
        std::condition_variable cv;
        bool done = false;
        std::thread guard([&] {
            std::unique_lock lock(m);
            if (!cv.wait_for(lock, timeout, [&] { return done; })) c->kill();
        });
        std::string err;
        std::thread errs([&] {
            char buf[4096];
            for (std::size_t n; (n = c->read_stderr(buf, sizeof buf)) > 0;) err.append(buf, n);
        });
        std::string out;
        char buf[4096];
        for (std::size_t n; (n = c->read_stdout(buf, sizeof buf)) > 0 && out.size() < (1u << 16);) out.append(buf, n);
        errs.join();
        (void)c->wait();
        {
            std::lock_guard lock(m);
            done = true;
        }
        cv.notify_all();
        guard.join();
        return out + err;
    }

    // ── Compatibilite et dependances ──

    std::optional<std::size_t> find_locked(const std::string& id) const {
        for (std::size_t i = 0; i < mods.size(); ++i) {
            if (mods[i].manifest.id == id) return i;
        }
        return std::nullopt;
    }

    // Mod qui fournit la capacite `cap` dans la plage `range`.
    std::optional<std::size_t> provider_locked(const std::string& cap, const std::string& range) const {
        for (std::size_t i = 0; i < mods.size(); ++i) {
            if (mods[i].state == State::Incompatible) continue;
            auto it = mods[i].manifest.provides.find(cap);
            if (it != mods[i].manifest.provides.end() && it->is_string() && satisfies(it->get<std::string>(), range)) return i;
        }
        return std::nullopt;
    }

    // Mods dont depend le Mod i (dependances requises), ou erreur.
    std::string required_locked(const Manifest& mf, std::vector<std::size_t>* out) const {
        for (const auto& d : mf.mod_dependencies) {
            if (d.presence != "required") continue;
            auto dep = find_locked(d.id);
            if (!dep) return "depend de " + d.id + ", qui n'est pas installe";
            const auto& dm = mods[*dep];
            if (!satisfies(dm.manifest.version, d.range)) return "depend de " + d.id + " " + d.range + " (installe : " + dm.manifest.version + ")";
            if (dm.state == State::Incompatible) return "depend de " + d.id + ", incompatible";
            if (out) out->push_back(*dep);
        }
        for (const auto& d : mf.capability_dependencies) {
            if (d.presence != "required") continue;
            auto p = provider_locked(d.id, d.range);
            if (!p) return "a besoin de la capacite " + d.id + " " + d.range + ", fournie par aucun Mod";
            if (out) out->push_back(*p);
        }
        return {};
    }

    // Marque incompatibles les Mods que cet hote ne peut pas servir.
    void check_compatibility_locked() {
        const auto platform = std::string(current_platform());
        for (auto& m : mods) {
            const auto& mf = m.manifest;
            std::string why;
            if (!mf.engine_mod_api.empty() && !satisfies(kModApi, mf.engine_mod_api)) {
                why = "Mod API " + mf.engine_mod_api + " requise (hote : " + std::string(kModApi) + ")";
            } else if (!mf.engine_core.empty() && Version::parse(config.core_version) && !satisfies(config.core_version, mf.engine_core)) {
                why = "Core " + mf.engine_core + " requis (version : " + config.core_version + ")";
            } else if (!mf.platforms.empty() && std::find(mf.platforms.begin(), mf.platforms.end(), platform) == mf.platforms.end() &&
                       std::find(mf.platforms.begin(), mf.platforms.end(), "any") == mf.platforms.end()) {
                why = "plateforme " + platform + " non prise en charge";
            } else if (!mf.engine_mod_api.empty() && !valid_range(mf.engine_mod_api)) {
                why = "engines.modApi illisible : " + mf.engine_mod_api;
            }
            if (!why.empty()) {
                m.state = State::Incompatible;
                m.error = std::move(why);
            }
        }
        // Dependances : un Mod incompatible rend incompatibles ceux qui en dependent.
        for (bool changed = true; changed;) {
            changed = false;
            for (auto& m : mods) {
                if (m.state == State::Incompatible) continue;
                auto why = required_locked(m.manifest, nullptr);
                if (!why.empty()) {
                    m.state = State::Incompatible;
                    m.error = std::move(why);
                    changed = true;
                }
            }
        }
    }

    // Le Mod i ne peut pas demarrer : echec sans relance, requetes en attente refusees.
    void refuse_start(std::size_t i, std::string error) {
        std::vector<Outgoing> dropped;
        std::string name;
        {
            std::lock_guard lock(mutex);
            auto& m = mods[i];
            m.state = State::Failed;
            m.error = error;
            m.restarts = config.max_restarts + 1;
            dropped.swap(m.queued);
            name = m.manifest.name;
        }
        for (auto& o : dropped) {
            if (o.on_result) o.on_result(rpc_error(error));
            if (!o.ui_request_id.is_null()) emit(Json{{"type", "result"}, {"requestId", o.ui_request_id}, {"error", error}});
        }
        cancel_prompts(i);
        message("error", name + " : " + error);
        emit_list();
    }

    void message(std::string_view level, std::string text, std::string_view mod = {}) {
        Json e{{"type", "message"}, {"level", level}, {"text", std::move(text)}};
        if (!mod.empty()) e["mod"] = mod;
        emit(std::move(e));
    }

    // ── Fil de travail : cycle de vie des Mods ──

    void run_worker() {
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock lock(task_mutex);
                task_cv.wait(lock, [&] { return quitting || !tasks.empty(); });
                if (tasks.empty()) return;
                task = std::move(tasks.front());
                tasks.pop_front();
            }
            try {
                task();
            } catch (const std::exception& e) {
                log::error("mods", e.what());
            }
        }
    }

    std::uint64_t memory_limit_mb(const ModRuntime& m) const {
        return m.manifest.memory_limit_mb > 0 ? m.manifest.memory_limit_mb : config.default_memory_limit_mb;
    }

    // Toutes les watchdog_interval : mesure chaque Mod en cours ; celui qui
    // depasse sa limite est arrete (echec, sans relance).
    void run_watchdog() {
        for (;;) {
            {
                std::unique_lock lock(task_mutex);
                watchdog_cv.wait_for(lock, config.watchdog_interval, [&] { return quitting; });
                if (quitting) return;
            }
            struct Probe {
                std::size_t i;
                std::uint64_t generation;
                long pid;
                std::uint64_t limit;
            };
            std::vector<Probe> probes;
            {
                std::lock_guard lock(mutex);
                for (std::size_t i = 0; i < mods.size(); ++i) {
                    const auto& m = mods[i];
                    if (!m.conn || (m.state != State::Starting && m.state != State::Running)) continue;
                    probes.push_back({i, m.generation, m.conn->pid(), memory_limit_mb(m)});
                }
            }
            for (const auto& p : probes) {
                const auto bytes = process::resident_bytes(p.pid);
                if (!bytes) continue;
                {
                    std::lock_guard lock(mutex);
                    auto& m = mods[p.i];
                    if (m.generation != p.generation) continue;
                    m.resident = *bytes;
                    m.resident_peak = std::max(m.resident_peak, *bytes);
                }
                const std::uint64_t mb = *bytes / (1024 * 1024);
                if (p.limit > 0 && mb > p.limit) {
                    fail(p.i, p.generation,
                         "limite mémoire dépassée (" + std::to_string(mb) + " Mo, limite " + std::to_string(p.limit) + " Mo)");
                }
            }
        }
    }

    void schedule(std::function<void()> task) {
        {
            std::lock_guard lock(task_mutex);
            if (quitting) return;
            tasks.push_back(std::move(task));
        }
        task_cv.notify_one();
    }

    // Active le Mod i (sur le fil de travail) ; `reason` : voir activated_by.
    void activate(std::size_t i, std::string reason = {}) {
        // Dependances requises d'abord (dans l'ordre du manifeste).
        if (activating.contains(i)) return;  // dependance circulaire : deja en cours
        std::vector<std::size_t> deps;
        std::string missing, name;
        {
            std::lock_guard lock(mutex);
            auto& m = mods[i];
            if (m.state == State::Starting || m.state == State::Running || !usable(m)) return;
            name = m.manifest.id;
            missing = required_locked(m.manifest, &deps);
            for (auto d : deps) {
                if (missing.empty() && mods[d].state == State::Disabled) missing = "depend de " + mods[d].manifest.id + ", qui est desactive";
            }
        }
        if (!missing.empty()) {
            refuse_start(i, missing);
            return;
        }
        activating.insert(i);
        for (auto d : deps) activate(d, "dependance de " + name);
        activating.erase(i);

        process::Spec spec;
        std::uint64_t generation = 0;
        std::string id;
        Json settings, permissions = Json::array();
        {
            std::lock_guard lock(mutex);
            auto& m = mods[i];
            if (m.state == State::Starting || m.state == State::Running || !usable(m)) return;
            settings = m.settings;
            for (const auto& p : m.manifest.permissions) permissions.push_back(p.id);
            id = m.manifest.id;
            if (!reason.empty() || m.activated_by.empty()) m.activated_by = reason.empty() ? std::string("demande") : reason;
            if (!m.manifest.process) {
                // Mod declaratif (grammaires, serveurs de langage) : rien a lancer.
                m.state = State::Running;
                m.queued.clear();
            } else {
                m.state = State::Starting;
                m.error.clear();
                m.stopping = false;
                generation = ++m.generation;
                const auto exe = expand_variables(m.manifest.process->executable, m.manifest);
                auto program = path_from_utf8(exe);
                if (program.is_relative()) program = m.manifest.dir / program;
                spec.program = program;
                for (const auto& a : m.manifest.process->args) spec.args.push_back(expand_variables(a, m.manifest));
                spec.cwd = config.workspace;
                spec.env = {{"EUROPA_MOD_ID", m.manifest.id},
                            {"EUROPA_MOD_DIR", path_to_utf8(m.manifest.dir)},
                            {"EUROPA_WORKSPACE", path_to_utf8(config.workspace)}};
            }
        }
        if (generation == 0) {
            emit_list();
            return;
        }
        emit_list();

        auto conn = rpc::ChildConnection::spawn(spec);
        if (!conn) {
            fail(i, generation, "lancement impossible : " + conn.error().message());
            return;
        }
        std::shared_ptr<rpc::ChildConnection> c = std::move(*conn);
        c->peer().set_strict_params(true);
        install_handlers(*c, i, id);
        install_tap(*c, i, id);
        {
            std::lock_guard lock(mutex);
            mods[i].conn = c;
        }
        std::weak_ptr<Impl> weak = weak_from_this();
        c->start({[weak, id](std::string_view line) {
                      if (auto self = weak.lock()) {
                          self->emit(Json{{"type", "log"}, {"mod", id}, {"text", std::string(line)}});
                      }
                  },
                  [weak, i, generation](int code) {
                      if (auto self = weak.lock()) {
                          self->schedule([self, i, generation, code] { self->on_exit(i, generation, code); });
                      }
                  }});

        Json init{{"modApi", kModApi},
                  {"host", host_json()},
                  {"core", {{"version", config.core_version}}},
                  {"mod", {{"id", id}, {"dir", spec.env[1].second}}},
                  {"workspace", workspace_json()},
                  {"platform", current_platform()},
                  {"settings", std::move(settings)},
                  {"permissions", std::move(permissions)}};
        c->peer().request("initialize", std::move(init), [weak, i, generation](rpc::Result r) {
            auto self = weak.lock();
            if (!self) return;
            if (!r) {
                self->schedule([self, i, generation, msg = r.error().message] {
                    self->fail(i, generation, "initialisation en echec : " + msg);
                });
                return;
            }
            self->schedule([self, i, generation] { self->on_ready(i, generation); });
        });
    }

    void install_handlers(rpc::ChildConnection& c, std::size_t i, const std::string& id) {
        std::weak_ptr<Impl> weak = weak_from_this();
        auto forward = [&](const char* method, const char* type) {
            c.peer().on_notification(method, [weak, id, type](const Json& params) {
                auto self = weak.lock();
                if (!self) return;
                Json e = params.is_object() ? params : Json::object();
                e["type"] = type;
                e["mod"] = id;
                self->emit(std::move(e));
            });
        };
        forward("view/update", "view");
        // Nouveau document d'une session d'editeur ouverte par ce Mod.
        c.peer().on_notification("editor/update", [weak, i](const Json& params) {
            auto self = weak.lock();
            if (!self) return;
            const std::string session = params.value("session", std::string());
            {
                std::lock_guard lock(self->mutex);
                auto it = self->editor_sessions.find(session);
                if (it == self->editor_sessions.end() || it->second != i) return;
            }
            Json e = params;
            e["type"] = "editorUpdate";
            self->emit(std::move(e));
        });
        // Proprietes des widgets d'une vue .nuiv : {view, values: {id: {prop: valeur}}}.
        c.peer().on_notification("view/set", [weak, i](const Json& params) {
            auto self = weak.lock();
            if (!self) return;
            const std::string view = params.value("view", std::string());
            if (self->owner(self->view_owner, view) != std::optional<std::size_t>(i)) {
                self->mod_log(self->mod_id(i), "view/set : la vue « " + view + " » n'est pas declaree par ce Mod");
                return;
            }
            self->emit(Json{{"type", "viewSet"}, {"mod", self->mod_id(i)}, {"view", view}, {"values", params.value("values", Json::object())}});
        });
        // Ouvrir ou montrer une vue du Mod (onglet d'editeur si location = editor).
        c.peer().on_notification("view/open", [weak, i](const Json& params) {
            auto self = weak.lock();
            if (!self) return;
            const std::string view = params.value("view", std::string());
            if (self->owner(self->view_owner, view) != std::optional<std::size_t>(i)) {
                self->mod_log(self->mod_id(i), "view/open : la vue « " + view + " » n'est pas declaree par ce Mod");
                return;
            }
            self->emit(Json{{"type", "viewOpen"}, {"mod", self->mod_id(i)}, {"view", view}, {"title", params.value("title", std::string())}});
        });
        // Questions a l'utilisateur : l'interface repond par promptResult.
        for (const char* kind : {"quickPick", "inputBox", "openDialog"}) {
            const std::string method = std::string("window/show") + static_cast<char>(std::toupper(kind[0])) + (kind + 1);
            c.peer().on_request_async(method, [weak, i, kind = std::string(kind)](const Json& params, rpc::Responder respond) {
                auto self = weak.lock();
                if (!self) return respond(nullptr);
                std::string prompt_id;
                {
                    std::lock_guard lock(self->mutex);
                    prompt_id = self->mods[i].manifest.id + "#" + std::to_string(++self->next_prompt);
                    self->prompts.emplace(prompt_id, std::pair{i, respond});
                }
                Json e = params.is_object() ? params : Json::object();
                e["type"] = "prompt";
                e["kind"] = kind;
                e["promptId"] = prompt_id;
                e["mod"] = self->mod_id(i);
                self->emit(std::move(e));
            });
        }
        // Ouvrir un dossier (projet cree par le Mod) : l'interface demande
        // d'abord d'enregistrer les documents modifies.
        forward("workspace/openFolder", "openFolder");
        forward("status/set", "status");
        forward("output/append", "output");
        forward("window/showMessage", "message");
        forward("editor/open", "open");
        forward("progress/report", "progress");
        c.peer().on_request("languageServers/register", [weak, i](const Json& params) -> rpc::Result {
            auto self = weak.lock();
            if (!self) return nullptr;
            LspServerSpec spec;
            spec.id = params.value("id", std::string());
            for (const auto& l : params.value("languages", Json::array())) spec.languages.push_back(l.get<std::string>());
            spec.process.program = path_from_utf8(params.value("command", std::string()));
            for (const auto& a : params.value("args", Json::array())) spec.process.args.push_back(a.get<std::string>());
            spec.initialization_options = params.value("initializationOptions", Json::object());
            spec.settings = params.value("settings", Json::object());
            // start : demarrer sans attendre un document ouvert (analyse de
            // tout le projet des l'ouverture du dossier).
            const bool start_now = params.value("start", false);
            if (spec.id.empty() || spec.languages.empty() || spec.process.program.empty()) {
                throw rpc::RpcException(rpc::codes::InvalidParams, "id, languages et command sont requis");
            }
            // Le serveur est un processus lance pour le Mod : il lui faut process.spawn.
            const std::string exe = executable_stem(path_to_utf8(spec.process.program));
            std::string mod, refused;
            {
                std::lock_guard lock(self->mutex);
                const auto& mf = self->mods[i].manifest;
                mod = mf.id;
                const auto* perm = mf.permission("process.spawn");
                if (!perm) refused = mod + " n'a pas la permission process.spawn";
                else if (!scope_allows(*perm, "executables", exe)) refused = mod + " : process.spawn ne couvre pas « " + exe + " »";
            }
            if (!refused.empty()) throw rpc::RpcException(kPermissionDenied, refused);
            self->schedule([self, i, start_now, spec = std::move(spec)]() mutable { self->register_server(i, std::move(spec), start_now); });
            return Json::object();
        });
        c.peer().on_request_async("languageServers/request", [weak, i](const Json& params, rpc::Responder respond) {
            auto self = weak.lock();
            if (!self) return respond(rpc_error("hote arrete"));
            self->schedule([self, i, params, respond] { self->mod_lsp_request(i, params, respond); });
        });
        c.peer().on_request("host/info", [weak](const Json&) -> rpc::Result {
            auto self = weak.lock();
            if (!self) return Json::object();
            return Json{{"modApi", kModApi},
                        {"host", host_json()},
                        {"core", {{"version", self->config.core_version}}},
                        {"workspace", self->workspace_json()}};
        });
        install_api_handlers(c, i, id);
    }

    static Json host_json() {
        Json caps = Json::array();
        for (const char* c : kCapabilities) caps.push_back(c);
        return Json{{"modApi", kModApi}, {"capabilities", std::move(caps)}};
    }

    // Mod API 1.1 : commandes, contexte, evenements, parametres.
    void install_api_handlers(rpc::ChildConnection& c, std::size_t i, const std::string& id) {
        std::weak_ptr<Impl> weak = weak_from_this();
        auto& peer = c.peer();
        peer.on_request_async("services/call", [weak, i](const Json& params, rpc::Responder respond) {
            auto self = weak.lock();
            if (!self) return respond(rpc_error("hote arrete"));
            self->schedule([self, i, params, respond] { self->call_service(i, params, respond); });
        });
        peer.on_request("services/list", [weak](const Json&) -> rpc::Result {
            auto self = weak.lock();
            if (!self) return Json::array();
            std::lock_guard lock(self->mutex);
            return self->services_locked();
        });
        peer.on_request_async("commands/execute", [weak, i](const Json& params, rpc::Responder respond) {
            auto self = weak.lock();
            if (!self) return respond(rpc_error("hote arrete"));
            self->schedule([self, i, params, respond] {
                self->execute_command(params.value("command", std::string()), params.value("args", Json::array()), i, nullptr,
                                      [respond](rpc::Result r) { respond(std::move(r)); });
            });
        });
        peer.on_request("commands/list", [weak](const Json&) -> rpc::Result {
            auto self = weak.lock();
            if (!self) return Json::array();
            std::lock_guard lock(self->mutex);
            return self->commands_locked();
        });
        peer.on_request("commands/register", [weak, i, id](const Json& params) -> rpc::Result {
            auto self = weak.lock();
            if (!self) return nullptr;
            std::string err;
            {
                std::lock_guard lock(self->mutex);
                const std::string cmd = params.value("id", std::string());
                if (!self->mods[i].manifest.owns_name(cmd)) {
                    err = id + " : « " + cmd + " » n'est pas dans ses espaces de noms";
                } else {
                    err = self->add_command_locked(i, params, true);
                }
            }
            if (!err.empty()) throw rpc::RpcException(rpc::codes::InvalidParams, err);
            self->schedule([self] { self->emit_commands(); });
            return Json::object();
        });
        peer.on_request("commands/unregister", [weak, i](const Json& params) -> rpc::Result {
            auto self = weak.lock();
            if (!self) return nullptr;
            {
                std::lock_guard lock(self->mutex);
                auto it = self->commands.find(params.value("id", std::string()));
                if (it == self->commands.end() || it->second.mod != i || !it->second.meta.value("dynamic", false)) {
                    throw rpc::RpcException(rpc::codes::InvalidParams, "commande dynamique inconnue");
                }
                self->commands.erase(it);
            }
            self->schedule([self] { self->emit_commands(); });
            return Json::object();
        });
        peer.on_notification("context/set", [weak, i, id](const Json& params) {
            auto self = weak.lock();
            if (!self) return;
            Json values = params.contains("values") ? params["values"] : Json{{params.value("key", std::string()), params.value("value", Json())}};
            if (!values.is_object()) return;
            Json accepted = Json::object();
            {
                std::lock_guard lock(self->mutex);
                for (const auto& [k, v] : values.items()) {
                    if (self->mods[i].manifest.owns_name(k)) accepted[k] = v;
                }
            }
            if (accepted.size() != values.size()) self->mod_log(id, "context/set : cles hors des espaces de noms du Mod ignorees");
            self->schedule([self, accepted, id] { self->set_context(accepted, id); });
        });
        peer.on_request("events/subscribe", [weak, i](const Json& params) -> rpc::Result {
            auto self = weak.lock();
            if (!self) return nullptr;
            std::lock_guard lock(self->mutex);
            auto& subs = self->mods[i].subscriptions;
            for (const auto& e : params.value("events", Json::array())) {
                if (e.is_string() && std::find(subs.begin(), subs.end(), e.get<std::string>()) == subs.end()) subs.push_back(e.get<std::string>());
            }
            return Json{{"events", subs}};
        });
        peer.on_request("events/unsubscribe", [weak, i](const Json& params) -> rpc::Result {
            auto self = weak.lock();
            if (!self) return nullptr;
            std::lock_guard lock(self->mutex);
            auto& subs = self->mods[i].subscriptions;
            const Json wanted = params.value("events", Json::array());
            if (wanted.empty()) {
                subs.clear();
            } else {
                for (const auto& e : wanted) {
                    if (e.is_string()) std::erase(subs, e.get<std::string>());
                }
            }
            return Json{{"events", subs}};
        });
        peer.on_notification("events/publish", [weak, i, id](const Json& params) {
            auto self = weak.lock();
            if (!self) return;
            const std::string event = params.value("event", std::string());
            bool owned = false;
            {
                std::lock_guard lock(self->mutex);
                owned = self->mods[i].manifest.owns_name(event);
            }
            if (!owned) {
                self->mod_log(id, "events/publish refuse : « " + event + " » n'est pas dans les espaces de noms du Mod");
                return;
            }
            self->schedule([self, event, data = params.value("data", Json()), id, i] { self->publish(event, data, id, i); });
        });
        peer.on_request("settings/get", [weak, i](const Json&) -> rpc::Result {
            auto self = weak.lock();
            if (!self) return Json::object();
            std::lock_guard lock(self->mutex);
            return Json{{"settings", self->mods[i].settings}, {"schema", self->mods[i].manifest.settings_schema}};
        });
        peer.on_request("tasks/define", [weak, i, id](const Json& params) -> rpc::Result {
            auto self = weak.lock();
            if (!self) return nullptr;
            Manifest mf;
            {
                std::lock_guard lock(self->mutex);
                mf = self->mods[i].manifest;
            }
            const std::string name = params.value("name", std::string());
            if (!mf.owns_name(name)) throw rpc::RpcException(rpc::codes::InvalidParams, id + " : « " + name + " » n'est pas dans ses espaces de noms");
            if (!mf.permission("process.spawn")) throw rpc::RpcException(kPermissionDenied, id + " n'a pas la permission process.spawn");
            auto def = self->task_from_json(params, &mf, id);
            if (!def) throw rpc::RpcException(rpc::codes::InvalidParams, def.error().message());
            if (self->task_manager) self->task_manager->define(std::move(*def));
            self->schedule([self] { self->emit_task_definitions(); });
            return Json::object();
        });
        peer.on_request("tasks/defineMatcher", [weak, i, id](const Json& params) -> rpc::Result {
            auto self = weak.lock();
            if (!self) return nullptr;
            {
                std::lock_guard lock(self->mutex);
                if (!self->mods[i].manifest.owns_name(params.value("name", std::string()))) {
                    throw rpc::RpcException(rpc::codes::InvalidParams, id + " : analyseur hors de ses espaces de noms");
                }
            }
            auto m = ProblemMatcher::from_json(params);
            if (!m) throw rpc::RpcException(rpc::codes::InvalidParams, m.error().message());
            if (self->task_manager) self->task_manager->define_matcher(std::move(*m));
            return Json::object();
        });
        peer.on_request_async("tasks/run", [weak, i](const Json& params, rpc::Responder respond) {
            auto self = weak.lock();
            if (!self) return respond(rpc_error("hote arrete"));
            auto r = self->start_task(params, i);
            if (!r || !params.value("wait", false)) return respond(std::move(r));
            const std::string run = (*r)["runId"].get<std::string>();
            Json ended;
            {
                std::lock_guard lock(self->mutex);
                for (const auto& [rid, ev] : self->task_recent_ends) {
                    if (rid == run) ended = ev;
                }
                if (ended.is_null()) self->task_waiters[run] = respond;
            }
            if (!ended.is_null()) respond(std::move(ended));
        });
        peer.on_request("tasks/cancel", [weak, id](const Json& params) -> rpc::Result {
            auto self = weak.lock();
            if (!self || !self->task_manager) return false;
            const std::string run = params.value("runId", std::string());
            bool mine = false;
            for (const auto& r : self->task_manager->list()) mine = mine || (r["runId"] == run && r["owner"] == id);
            if (!mine) throw rpc::RpcException(rpc::codes::InvalidParams, "execution inconnue : " + run);
            return self->task_manager->cancel(run);
        });
        peer.on_request("tasks/list", [weak](const Json&) -> rpc::Result {
            auto self = weak.lock();
            if (!self || !self->task_manager) return Json::object();
            Json defs = Json::array();
            for (const auto& d : self->task_manager->definitions()) defs.push_back(d.to_json());
            return Json{{"definitions", std::move(defs)}, {"runs", self->task_manager->list()}};
        });
        peer.on_request_async("tools/detect", [weak](const Json& params, rpc::Responder respond) {
            auto self = weak.lock();
            if (!self) return respond(rpc_error("hote arrete"));
            std::thread([self, params, respond] { respond(self->detect_tool(params)); }).detach();
        });
        for (const char* op : {"read", "write", "stat", "list", "mkdir", "delete", "rename"}) {
            peer.on_request_async(std::string("fs/") + op, [weak, i, op = std::string(op)](const Json& params, rpc::Responder respond) {
                auto self = weak.lock();
                if (!self) return respond(rpc_error("hote arrete"));
                // Disque : hors du fil de lecture et du fil de travail.
                std::thread([self, i, op, params, respond] { respond(self->fs_request(i, op, params)); }).detach();
            });
        }
        peer.on_request("fs/watch", [weak, i, id](const Json& params) -> rpc::Result {
            auto self = weak.lock();
            if (!self || !self->watcher) return nullptr;
            {
                std::lock_guard lock(self->mutex);
                const auto& mf = self->mods[i].manifest;
                if (!mf.permission("fs.read") && !mf.permission("fs.write")) throw rpc::RpcException(kPermissionDenied, id + " n'a pas la permission fs.read");
            }
            std::vector<std::string> patterns;
            for (const auto& p : params.value("patterns", Json::array())) {
                if (p.is_string()) patterns.push_back(p.get<std::string>());
            }
            if (patterns.empty()) throw rpc::RpcException(rpc::codes::InvalidParams, "patterns requis");
            self->watcher->watch(id + "/" + params.value("id", std::string("defaut")), std::move(patterns));
            return Json::object();
        });
        peer.on_request("fs/unwatch", [weak, id](const Json& params) -> rpc::Result {
            auto self = weak.lock();
            if (self && self->watcher) self->watcher->unwatch(id + "/" + params.value("id", std::string("defaut")));
            return Json::object();
        });
        peer.on_request("documents/typeOf", [weak](const Json& params) -> rpc::Result {
            auto self = weak.lock();
            if (!self) return nullptr;
            return self->document_type(params.value("path", std::string()));
        });
        peer.on_request("documents/list", [weak](const Json&) -> rpc::Result {
            auto self = weak.lock();
            if (!self) return Json::array();
            std::lock_guard lock(self->mutex);
            Json out = Json::array();
            for (const auto& [path, d] : self->docs) out.push_back(Json{{"path", path}, {"language", d.language}, {"version", d.version}});
            return out;
        });
        peer.on_request_async("documents/get", [weak, i](const Json& params, rpc::Responder respond) {
            auto self = weak.lock();
            if (!self) return respond(rpc_error("hote arrete"));
            const std::string path = params.value("path", std::string());
            {
                std::lock_guard lock(self->mutex);
                if (auto d = self->docs.find(path); d != self->docs.end()) {
                    return respond(Json{{"path", path}, {"open", true}, {"language", d->second.language}, {"version", d->second.version}, {"text", d->second.text}});
                }
            }
            std::thread([self, i, path, respond] {
                auto r = self->fs_request(i, "read", Json{{"path", path}});
                if (!r) return respond(std::move(r));
                respond(Json{{"path", path}, {"open", false}, {"text", (*r)["text"]}});
            }).detach();
        });
        peer.on_request("documents/applyEdit", [weak, i, id](const Json& params) -> rpc::Result {
            auto self = weak.lock();
            if (!self) return nullptr;
            const Json edit = params.value("edit", Json::object());
            for (const auto& p : edit_paths(edit)) {
                if (auto err = self->check_fs(i, p, true); !err.empty()) throw rpc::RpcException(kPermissionDenied, err);
            }
            self->emit(Json{{"type", "applyEdit"}, {"server", id}, {"label", params.value("label", std::string())}, {"edit", edit}});
            return Json::object();
        });
        peer.on_request("documents/registerSaveParticipant", [weak, i](const Json& params) -> rpc::Result {
            auto self = weak.lock();
            if (!self) return nullptr;
            {
                std::lock_guard lock(self->mutex);
                SaveParticipant p{i, {}, {}};
                for (const auto& l : params.value("languages", Json::array())) {
                    if (l.is_string()) p.languages.push_back(l.get<std::string>());
                }
                for (const auto& g : params.value("patterns", Json::array())) {
                    if (g.is_string()) p.patterns.push_back(g.get<std::string>());
                }
                self->save_participants.push_back(std::move(p));
            }
            self->schedule([self] { self->emit_document_types(); });
            return Json::object();
        });
        peer.on_request_async("settings/update", [weak, i](const Json& params, rpc::Responder respond) {
            auto self = weak.lock();
            if (!self) return respond(rpc_error("hote arrete"));
            self->schedule([self, i, params, respond] { respond(self->update_setting(i, params)); });
        });
    }

    void on_ready(std::size_t i, std::uint64_t generation) {
        std::shared_ptr<rpc::ChildConnection> c;
        std::vector<Outgoing> queued;
        std::vector<Json> open_docs;
        {
            std::lock_guard lock(mutex);
            auto& m = mods[i];
            if (m.generation != generation || m.state != State::Starting) return;
            m.state = State::Running;
            c = m.conn;
            queued.swap(m.queued);
            for (const auto& [path, doc] : docs) open_docs.push_back(Json{{"path", path}, {"language", doc.language}});
        }
        emit_list();
        c->peer().notify("initialized", Json::object());
        // Documents deja ouverts avant le demarrage du Mod.
        for (auto& d : open_docs) c->peer().notify("workspace/didOpen", std::move(d));
        for (auto& o : queued) send(c, i, std::move(o));
    }

    void send(const std::shared_ptr<rpc::ChildConnection>& c, std::size_t i, Outgoing o) {
        if (!o.request) {
            c->peer().notify(o.method, std::move(o.params));
            return;
        }
        std::weak_ptr<Impl> weak = weak_from_this();
        std::string id;
        {
            std::lock_guard lock(mutex);
            id = mods[i].manifest.id;
        }
        c->peer().request(o.method, std::move(o.params), [weak, id, ui = o.ui_request_id, on_result = o.on_result](rpc::Result r) {
            if (on_result) return on_result(std::move(r));
            auto self = weak.lock();
            if (!self) return;
            if (!ui.is_null()) {
                Json e{{"type", "result"}, {"requestId", ui}, {"mod", id}};
                if (r) {
                    e["result"] = *r;
                } else {
                    e["error"] = r.error().message;
                }
                self->emit(std::move(e));
            } else if (!r && r.error().code != rpc::codes::RequestCancelled) {
                self->message("error", r.error().message, id);
            }
        });
    }

    // Transmet au Mod i, en l'activant si besoin.
    void deliver(std::size_t i, Outgoing o) {
        std::shared_ptr<rpc::ChildConnection> c;
        bool needs_activation = false;
        std::string refused;
        {
            std::lock_guard lock(mutex);
            auto& m = mods[i];
            switch (m.state) {
                case State::Running:
                    if (!m.manifest.process) return;  // declaratif : rien a recevoir
                    c = m.conn;
                    break;
                case State::Starting:
                    m.queued.push_back(std::move(o));
                    return;
                case State::Inactive:
                case State::Stopped:
                case State::Failed:
                    if (m.state == State::Failed && m.restarts > config.max_restarts) {
                        refused = m.manifest.name + " est arrete apres trop d'echecs : " + m.error;
                        break;
                    }
                    m.queued.push_back(std::move(o));
                    needs_activation = true;
                    break;
                case State::Disabled:
                    refused = m.manifest.name + " est desactive.";
                    break;
                case State::Incompatible:
                    refused = m.manifest.name + " est incompatible : " + m.error;
                    break;
            }
        }
        if (!refused.empty()) {
            if (o.on_result) {
                o.on_result(rpc_error(refused));
            } else if (!o.ui_request_id.is_null()) {
                emit(Json{{"type", "result"}, {"requestId", o.ui_request_id}, {"error", refused}});
            } else if (o.request) {
                message("warning", refused);
            }
            return;
        }
        if (needs_activation) {
            activate(i);
            return;
        }
        if (c) send(c, i, std::move(o));
    }

    void fail(std::size_t i, std::uint64_t generation, std::string error) {
        std::vector<Outgoing> dropped;
        std::shared_ptr<rpc::ChildConnection> old;
        std::string name;
        {
            std::lock_guard lock(mutex);
            auto& m = mods[i];
            if (m.generation != generation || (m.state != State::Starting && m.state != State::Running)) return;
            m.state = State::Failed;
            m.error = error;
            m.restarts = config.max_restarts + 1;  // pas de relance : echec au demarrage
            dropped.swap(m.queued);
            old = std::move(m.conn);
            name = m.manifest.name;
        }
        if (old) old->stop(std::chrono::milliseconds(0));
        old.reset();
        for (auto& o : dropped) {
            if (o.on_result) o.on_result(rpc_error(error));
            if (!o.ui_request_id.is_null()) emit(Json{{"type", "result"}, {"requestId", o.ui_request_id}, {"error", error}});
        }
        cancel_prompts(i);
        message("error", name + " : " + error);
        emit_list();
    }

    void on_exit(std::size_t i, std::uint64_t generation, int code) {
        std::shared_ptr<rpc::ChildConnection> old;
        bool restart = false;
        std::string name;
        {
            std::lock_guard lock(mutex);
            auto& m = mods[i];
            if (m.generation != generation || !m.conn) return;
            old = std::move(m.conn);
            name = m.manifest.name;
            if (m.stopping || code == 0) {
                m.state = m.state == State::Disabled ? State::Disabled : State::Stopped;
            } else {
                m.state = State::Failed;
                m.error = "arret inattendu (code " + std::to_string(code) + ")";
                restart = m.manifest.restart_policy == "on-failure" && m.restarts < config.max_restarts;
                if (restart) {
                    ++m.restarts;
                } else {
                    m.restarts = config.max_restarts + 1;
                }
            }
        }
        old.reset();  // attend la fin des threads de lecture
        cancel_prompts(i);
        if (restart) {
            message("warning", name + " s'est arrete (code " + std::to_string(code) + "), relance.");
            activate(i);
        } else {
            emit_list();
        }
    }

    void stop_mod(std::size_t i, State final_state) {
        std::shared_ptr<rpc::ChildConnection> c;
        {
            std::lock_guard lock(mutex);
            auto& m = mods[i];
            m.stopping = true;
            if (final_state == State::Disabled) m.state = State::Disabled;
            c = m.conn;
        }
        // Les taches et surveillances d'un Mod desactive s'arretent avec lui.
        if (final_state == State::Disabled && task_manager) task_manager->cancel_owner(mod_id(i));
        if (final_state == State::Disabled && watcher) watcher->unwatch_prefix(mod_id(i) + "/");
        if (final_state == State::Disabled) {
            // Ses editeurs ouverts sont fermes par l'interface.
            std::vector<std::string> closed;
            {
                std::lock_guard lock(mutex);
                for (auto it = editor_sessions.begin(); it != editor_sessions.end();) {
                    if (it->second == i) {
                        closed.push_back(it->first);
                        it = editor_sessions.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            for (const auto& sid : closed) emit(Json{{"type", "editorUpdate"}, {"session", sid}, {"closed", true}, {"error", mod_id(i) + " est desactive."}});
            cancel_prompts(i);
        }
        if (c) {
            (void)c->peer().call("shutdown", nullptr, std::chrono::milliseconds(1500));
            c->peer().notify("exit", nullptr);
            c->stop(std::chrono::milliseconds(1500));
        }
        emit_list();
    }


    // ── Serveurs de langage ──

    void emit_servers() {
        Json list = Json::array();
        std::vector<std::shared_ptr<LspSession>> sessions;
        {
            std::lock_guard lock(mutex);
            for (const auto& s : servers) {
                std::string state = s.failed ? "failed" : s.ready ? "running" : s.session ? "starting" : "idle";
                list.push_back({{"id", s.spec.id}, {"mod", mods[s.mod].manifest.id}, {"languages", s.spec.languages}, {"state", state}});
                sessions.push_back(s.ready ? s.session : nullptr);
            }
        }
        // Capacites annoncees par le serveur (caracteres de completion, formatage...),
        // lues hors du verrou de l'hote.
        for (std::size_t i = 0; i < sessions.size(); ++i) {
            if (sessions[i]) list[i]["capabilities"] = sessions[i]->capabilities();
        }
        emit(Json{{"type", "languageServers"}, {"servers", std::move(list)}});
    }

    static bool serves(const ServerEntry& s, const std::string& language) {
        for (const auto& l : s.spec.languages) {
            if (l == language) return true;
        }
        return false;
    }

    void register_server(std::size_t mod, LspServerSpec spec, bool start_now = false) {
        std::shared_ptr<LspSession> old;
        std::size_t index;
        bool has_docs = false;
        {
            std::lock_guard lock(mutex);
            spec.process.cwd = config.workspace;
            auto it = std::find_if(servers.begin(), servers.end(), [&](const ServerEntry& e) { return e.mod == mod && e.spec.id == spec.id; });
            if (it == servers.end()) {
                servers.push_back(ServerEntry{});
                it = std::prev(servers.end());
            }
            old = std::move(it->session);
            it->mod = mod;
            it->spec = std::move(spec);
            it->failures = 0;
            it->failed = false;
            it->ready = false;
            ++it->generation;
            index = static_cast<std::size_t>(it - servers.begin());
            for (const auto& [path, doc] : docs) has_docs = has_docs || serves(*it, doc.language);
        }
        if (old) old->stop();
        old.reset();
        if (has_docs || start_now) start_server(index);
        emit_servers();
    }

    // Demarre le serveur `index` et lui ouvre les documents de ses langages.
    void start_server(std::size_t index) {
        LspServerSpec spec;
        std::uint64_t generation;
        {
            std::lock_guard lock(mutex);
            auto& e = servers[index];
            if (e.session || e.failed) return;
            spec = e.spec;
            generation = e.generation;
        }
        std::size_t owner_mod;
        {
            std::lock_guard lock(mutex);
            owner_mod = servers[index].mod;
        }
        std::weak_ptr<Impl> weak = weak_from_this();
        const std::string sid = spec.id;
        LspSession::Callbacks cb;
        cb.on_apply_edit = [weak, sid](const Json& params) {
            if (auto self = weak.lock()) {
                self->emit(Json{{"type", "applyEdit"}, {"server", sid}, {"label", params.value("label", std::string())},
                                {"edit", params.value("edit", Json::object())}});
            }
        };
        cb.on_show_document = [weak](const Json& params) {
            auto self = weak.lock();
            if (!self) return;
            const std::string uri = params.value("uri", std::string());
            if (!uri.starts_with("file:")) return;
            self->emit(Json{{"type", "open"}, {"path", path_to_utf8(uri_to_path(uri))},
                            {"line", params.contains("selection") ? params["selection"]["start"].value("line", 0) + 1 : 0}});
        };
        cb.on_notification = [weak, sid, owner_mod](const std::string& method, const Json& params) {
            auto self = weak.lock();
            if (!self) return;
            if (method == "textDocument/publishDiagnostics") {
                self->emit(Json{{"type", "diagnostics"},
                                {"server", sid},
                                {"path", path_to_utf8(uri_to_path(params.value("uri", std::string())))},
                                {"diagnostics", params.value("diagnostics", Json::array())}});
            } else if (method == "window/logMessage" || method == "window/showMessage") {
                self->emit(Json{{"type", "log"}, {"mod", sid}, {"text", params.value("message", std::string())}});
            } else if (!method.starts_with("$/") && !method.starts_with("textDocument/") && !method.starts_with("window/") &&
                       !method.starts_with("telemetry/")) {
                // Extension propre au serveur (language/status de JDT LS…) :
                // transmise au Mod qui l'a declare.
                self->schedule([self, owner_mod, sid, method, params] {
                    self->deliver(owner_mod, Outgoing{"languageServers/notification",
                                                      Json{{"server", sid}, {"method", method}, {"params", params}}, false, nullptr});
                });
            }
        };
        cb.on_stderr = [weak, sid](std::string_view line) {
            if (auto self = weak.lock()) self->emit(Json{{"type", "log"}, {"mod", sid}, {"text", std::string(line)}});
        };
        cb.on_exit = [weak, index, generation](int code, bool) {
            if (auto self = weak.lock()) self->schedule([self, index, generation, code] { self->on_server_exit(index, generation, code); });
        };
        cb.on_ready = [weak, index, generation, sid](bool ok, const std::string& error) {
            auto self = weak.lock();
            if (!self) return;
            {
                std::lock_guard lock(self->mutex);
                if (self->servers[index].generation != generation) return;
                self->servers[index].ready = ok;
            }
            if (!ok) self->message("error", "Serveur de langage " + sid + " : " + error);
            self->emit_servers();
        };
        auto session = LspSession::start(spec, roots(), std::move(cb));
        if (!session) {
            {
                std::lock_guard lock(mutex);
                servers[index].failed = true;
            }
            message("error", "Serveur de langage " + sid + " : lancement impossible : " + session.error().message());
            emit_servers();
            return;
        }
        std::vector<std::pair<std::string, Doc>> open;
        {
            std::lock_guard lock(mutex);
            auto& e = servers[index];
            if (e.generation != generation) {
                (*session)->stop();
                return;
            }
            e.session = *session;
            for (const auto& [path, doc] : docs) {
                if (serves(e, doc.language)) open.emplace_back(path, doc);
            }
        }
        for (const auto& [path, doc] : open) (*session)->did_open(path_from_utf8(path), doc.language, doc.version, doc.text);
        emit_servers();
    }

    void on_server_exit(std::size_t index, std::uint64_t generation, int code) {
        std::shared_ptr<LspSession> old;
        bool restart = false;
        std::string sid;
        {
            std::lock_guard lock(mutex);
            auto& e = servers[index];
            if (e.generation != generation || !e.session) return;
            old = std::move(e.session);
            e.ready = false;
            sid = e.spec.id;
            if (++e.failures > config.max_restarts) {
                e.failed = true;
            } else {
                restart = true;
            }
        }
        old.reset();
        if (restart) {
            message("warning", "Le serveur de langage " + sid + " s'est arrete (code " + std::to_string(code) + "), relance.");
            start_server(index);
        } else {
            message("error", "Le serveur de langage " + sid + " s'est arrete trop souvent.");
            emit_servers();
        }
    }

    // Sessions des serveurs du langage `language` ; demarre ceux qui ne
    // tournent pas (ils recoivent alors tous les documents ouverts).
    std::vector<std::shared_ptr<LspSession>> sessions_for(const std::string& language, bool start_missing) {
        std::vector<std::shared_ptr<LspSession>> out;
        std::vector<std::size_t> to_start;
        {
            std::lock_guard lock(mutex);
            for (std::size_t i = 0; i < servers.size(); ++i) {
                if (!serves(servers[i], language)) continue;
                if (servers[i].session) {
                    out.push_back(servers[i].session);
                } else if (!servers[i].failed) {
                    to_start.push_back(i);
                }
            }
        }
        if (start_missing) {
            for (auto i : to_start) start_server(i);
        }
        return out;
    }

    // Session d'un serveur designe par son identifiant (demarre si besoin).
    std::shared_ptr<LspSession> session_by_id(const std::string& id, std::optional<std::size_t> mod = std::nullopt) {
        std::optional<std::size_t> index;
        {
            std::lock_guard lock(mutex);
            for (std::size_t k = 0; k < servers.size(); ++k) {
                if (servers[k].spec.id == id && (!mod || servers[k].mod == *mod)) index = k;
            }
        }
        if (!index) return nullptr;
        start_server(*index);
        std::lock_guard lock(mutex);
        return servers[*index].session;
    }

    // Requete d'un Mod a un de ses serveurs : {server, method, params}.
    void mod_lsp_request(std::size_t mod, const Json& params, const rpc::Responder& respond) {
        const std::string sid = params.value("server", std::string());
        auto session = session_by_id(sid, mod);
        if (!session) return respond(rpc_error("serveur de langage inconnu ou indisponible : " + sid));
        session->request(params.value("method", std::string()), params.value("params", Json::object()),
                         [respond](rpc::Result r) { respond(std::move(r)); });
    }

    // Requete de l'interface a un serveur de langage : {requestId, method,
    // params} et, pour choisir le serveur, path (document ouvert), language
    // ou server. textDocument est ajoute pour un document, sauf si params
    // le contient deja ou si document = false.
    void lsp_request(const Json& msg) {
        const Json request_id = msg.value("requestId", Json());
        const std::string path = msg.value("path", std::string());
        const std::string server = msg.value("server", std::string());
        auto reply_error = [&](std::string error) {
            emit(Json{{"type", "result"}, {"requestId", request_id}, {"error", std::move(error)}});
        };
        std::string language = msg.value("language", std::string());
        if (!path.empty()) {
            std::lock_guard lock(mutex);
            auto it = docs.find(path);
            if (it != docs.end()) language = it->second.language;
        }
        std::vector<std::shared_ptr<LspSession>> sessions;
        if (!server.empty()) {
            if (auto s = session_by_id(server)) sessions.push_back(std::move(s));
        } else if (!language.empty()) {
            sessions = sessions_for(language, true);
        } else {
            return reply_error("document non ouvert");
        }
        if (sessions.empty()) return reply_error("aucun serveur de langage pour " + (server.empty() ? language : server));
        Json params = msg.value("params", Json::object());
        if (!path.empty() && !params.contains("textDocument") && msg.value("document", true)) {
            params["textDocument"] = {{"uri", path_to_uri(path_from_utf8(path))}};
        }
        std::weak_ptr<Impl> weak = weak_from_this();
        sessions.front()->request(msg.value("method", std::string()), std::move(params), [weak, request_id](rpc::Result r) {
            auto self = weak.lock();
            if (!self) return;
            Json e{{"type", "result"}, {"requestId", request_id}};
            if (r) {
                e["result"] = *r;
            } else {
                e["error"] = r.error().message;
            }
            self->emit(std::move(e));
        });
    }

    // ── Debogage (Debug Adapter Protocol) ──

    void emit_debug(std::string event, Json body = Json::object()) {
        emit(Json{{"type", "debug"}, {"event", std::move(event)}, {"body", std::move(body)}});
    }

    // Mod dont contributes.debuggers sert `type` ou `language`.
    std::optional<std::pair<std::size_t, std::string>> find_debugger(const std::string& type, const std::string& language) {
        std::lock_guard lock(mutex);
        for (std::size_t i = 0; i < mods.size(); ++i) {
            if (mods[i].state == State::Disabled) continue;
            auto ds = mods[i].manifest.contributes.find("debuggers");
            if (ds == mods[i].manifest.contributes.end() || !ds->is_array()) continue;
            for (const auto& d : *ds) {
                const std::string t = d.value("type", std::string());
                bool match = !type.empty() && t == type;
                if (!match && type.empty() && !language.empty()) {
                    for (const auto& l : d.value("languages", Json::array())) match = match || (l.is_string() && l.get<std::string>() == language);
                }
                if (match) return std::pair{i, t};
            }
        }
        return std::nullopt;
    }

    // {type: debug, action: start, path, language, type?, noDebug, requestId}
    void debug_start(const Json& msg) {
        const Json request_id = msg.value("requestId", Json());
        const std::string path = msg.value("path", std::string());
        std::string language = msg.value("language", std::string());
        if (language.empty() && !path.empty()) {
            std::lock_guard lock(mutex);
            if (auto it = docs.find(path); it != docs.end()) language = it->second.language;
        }
        auto debugger = find_debugger(msg.value("debugType", std::string()), language);
        if (!debugger) {
            emit(Json{{"type", "result"}, {"requestId", request_id},
                      {"error", "Aucun débogueur pour " + (language.empty() ? std::string("ce fichier") : language) + "."}});
            return;
        }
        debug_stop();
        Json params{{"type", debugger->second},
                    {"path", path},
                    {"language", language},
                    {"noDebug", msg.value("noDebug", false)},
                    {"workspace", path_to_utf8(config.workspace)}};
        std::weak_ptr<Impl> weak = weak_from_this();
        const std::string type = debugger->second;
        emit_debug("resolving", Json{{"type", type}, {"noDebug", msg.value("noDebug", false)}});
        deliver(debugger->first, Outgoing{"debug/resolve", std::move(params), true, nullptr, [weak, request_id, type](rpc::Result r) {
                    if (auto self = weak.lock()) {
                        self->schedule([self, request_id, type, r = std::move(r)] { self->debug_launch(request_id, type, r); });
                    }
                }});
    }

    // Lance l'adaptateur que le Mod a choisi : {adapter: {command, args, cwd,
    // env}, request: launch|attach, arguments, name}.
    void debug_launch(const Json& request_id, const std::string& type, const rpc::Result& r) {
        auto fail = [&](const std::string& error) {
            emit(Json{{"type", "result"}, {"requestId", request_id}, {"error", error}});
            emit_debug("ended");
        };
        if (!r) return fail(r.error().message);
        const Json cfg = *r;
        const Json adapter = cfg.value("adapter", Json::object());
        process::Spec spec;
        spec.program = path_from_utf8(adapter.value("command", std::string()));
        for (const auto& a : adapter.value("args", Json::array())) spec.args.push_back(a.get<std::string>());
        spec.cwd = adapter.contains("cwd") ? path_from_utf8(adapter.value("cwd", std::string())) : config.workspace;
        const Json env = adapter.value("env", Json::object());
        for (const auto& [k, v] : env.items()) spec.env.emplace_back(k, v.get<std::string>());
        if (spec.program.empty()) return fail("le Mod n'a pas donné d'adaptateur de débogage");

        std::uint64_t generation;
        {
            std::lock_guard lock(mutex);
            generation = ++debug.generation;
        }
        std::weak_ptr<Impl> weak = weak_from_this();
        DapSession::Callbacks cb;
        cb.on_event = [weak, generation](const std::string& event, const Json& body) {
            if (auto self = weak.lock()) self->schedule([self, generation, event, body] { self->on_debug_event(generation, event, body); });
        };
        cb.on_stderr = [weak](std::string_view line) {
            if (auto self = weak.lock()) self->emit(Json{{"type", "log"}, {"mod", "debug"}, {"text", std::string(line)}});
        };
        cb.on_exit = [weak, generation](int) {
            if (auto self = weak.lock()) self->schedule([self, generation] { self->debug_ended(generation); });
        };
        auto session = DapSession::start(spec, std::move(cb));
        if (!session) return fail("adaptateur de débogage : " + session.error().message());
        {
            std::lock_guard lock(mutex);
            debug.session = *session;
            debug.type = type;
            debug.initialized = false;
            debug.capabilities = Json::object();
        }
        emit_debug("started", Json{{"type", type}, {"name", cfg.value("name", type)}, {"noDebug", cfg.value("noDebug", false)}});
        auto s = *session;
        const Json init{{"clientID", "europaide"}, {"clientName", "EuropaIDE"}, {"adapterID", type}, {"pathFormat", "path"},
                        {"linesStartAt1", true}, {"columnsStartAt1", true}, {"supportsVariableType", true},
                        {"supportsRunInTerminalRequest", false}, {"locale", "fr"}};
        s->request("initialize", init, [weak, generation, cfg, request_id, s](bool ok, const Json& body, const std::string& message) {
            auto self = weak.lock();
            if (!self) return;
            if (!ok) {
                self->emit(Json{{"type", "result"}, {"requestId", request_id}, {"error", "initialisation du débogueur : " + message}});
                self->schedule([self] { self->debug_stop(); });
                return;
            }
            {
                std::lock_guard lock(self->mutex);
                if (self->debug.generation == generation) self->debug.capabilities = body;
            }
            self->emit_debug("capabilities", body);
            s->request(cfg.value("request", std::string("launch")), cfg.value("arguments", Json::object()),
                       [weak, request_id](bool ok2, const Json&, const std::string& message2) {
                           auto self2 = weak.lock();
                           if (!self2) return;
                           if (ok2) {
                               self2->emit(Json{{"type", "result"}, {"requestId", request_id}, {"result", Json::object()}});
                           } else {
                               self2->emit(Json{{"type", "result"}, {"requestId", request_id}, {"error", message2}});
                               self2->schedule([self2] { self2->debug_stop(); });
                           }
                       });
        });
    }

    void send_breakpoints(const std::shared_ptr<DapSession>& s, const std::string& path, const Json& list) {
        Json bps = Json::array();
        for (const auto& b : list) {
            Json bp{{"line", b.value("line", 1)}};
            if (auto c = b.value("condition", std::string()); !c.empty()) bp["condition"] = c;
            bps.push_back(std::move(bp));
        }
        const auto file = path_from_utf8(path);
        std::weak_ptr<Impl> weak = weak_from_this();
        s->request("setBreakpoints", Json{{"source", {{"path", path}, {"name", path_to_utf8(file.filename())}}}, {"breakpoints", bps}},
                   [weak, path](bool ok, const Json& body, const std::string&) {
                       auto self = weak.lock();
                       if (!self || !ok) return;
                       self->emit_debug("breakpoints", Json{{"path", path}, {"breakpoints", body.value("breakpoints", Json::array())}});
                   });
    }

    void on_debug_event(std::uint64_t generation, const std::string& event, const Json& body) {
        std::shared_ptr<DapSession> s;
        std::map<std::string, Json> bps;
        bool configuration_done = false;
        {
            std::lock_guard lock(mutex);
            if (debug.generation != generation || !debug.session) return;
            s = debug.session;
            if (event == "initialized") {
                debug.initialized = true;
                bps = breakpoints;
                configuration_done = debug.capabilities.value("supportsConfigurationDoneRequest", false);
            }
        }
        if (event == "initialized") {
            for (const auto& [path, list] : bps) send_breakpoints(s, path, list);
            if (configuration_done) s->request("configurationDone", Json::object());
        }
        emit_debug(event, body);
        if (event == "terminated") debug_stop();
    }

    void debug_ended(std::uint64_t generation) {
        std::shared_ptr<DapSession> s;
        {
            std::lock_guard lock(mutex);
            if (debug.generation != generation || !debug.session) return;
            s = std::move(debug.session);
        }
        emit_debug("ended");
        // Le fil de lecture de la session vient de se terminer : la
        // liberer depuis le fil de travail.
        s.reset();
    }

    // Arrete la session en cours (disconnect, puis arret de l'adaptateur).
    void debug_stop() {
        std::shared_ptr<DapSession> s;
        {
            std::lock_guard lock(mutex);
            s = std::move(debug.session);
            ++debug.generation;
        }
        if (!s) return;
        if (s->running()) {
            std::mutex m;
            std::condition_variable cv;
            bool done = false;
            s->request("disconnect", Json{{"terminateDebuggee", true}}, [&](bool, const Json&, const std::string&) {
                std::lock_guard lock(m);
                done = true;
                cv.notify_all();
            });
            std::unique_lock lock(m);
            cv.wait_for(lock, std::chrono::milliseconds(1500), [&] { return done; });
        }
        s->stop(1000);
        emit_debug("ended");
    }

    void handle_debug(const Json& msg) {
        const std::string action = msg.value("action", std::string());
        if (action == "start") return debug_start(msg);
        if (action == "stop") return debug_stop();
        if (action == "setBreakpoints") {
            const std::string path = msg.value("path", std::string());
            const Json list = msg.value("breakpoints", Json::array());
            std::shared_ptr<DapSession> s;
            {
                std::lock_guard lock(mutex);
                if (list.empty()) {
                    breakpoints.erase(path);
                } else {
                    breakpoints[path] = list;
                }
                if (debug.initialized) s = debug.session;
            }
            if (s) send_breakpoints(s, path, list);
        }
    }

    // Requete DAP de l'interface : {requestId, command, arguments}.
    void dap_request(const Json& msg) {
        const Json request_id = msg.value("requestId", Json());
        std::shared_ptr<DapSession> s;
        {
            std::lock_guard lock(mutex);
            s = debug.session;
        }
        if (!s) {
            emit(Json{{"type", "result"}, {"requestId", request_id}, {"error", "aucune session de débogage"}});
            return;
        }
        std::weak_ptr<Impl> weak = weak_from_this();
        s->request(msg.value("command", std::string()), msg.value("arguments", Json::object()),
                   [weak, request_id](bool ok, const Json& body, const std::string& message) {
                       auto self = weak.lock();
                       if (!self || request_id.is_null()) return;
                       Json e{{"type", "result"}, {"requestId", request_id}};
                       if (ok) {
                           e["result"] = body;
                       } else {
                           e["error"] = message.empty() ? std::string("échec") : message;
                       }
                       self->emit(std::move(e));
                   });
    }

    // ── Messages de l'interface ──

    std::optional<std::size_t> find(const std::string& id) {
        std::lock_guard lock(mutex);
        for (std::size_t i = 0; i < mods.size(); ++i) {
            if (mods[i].manifest.id == id) return i;
        }
        return std::nullopt;
    }

    std::optional<std::size_t> owner(const std::map<std::string, std::size_t>& table, const std::string& key) {
        std::lock_guard lock(mutex);
        auto it = table.find(key);
        if (it == table.end()) return std::nullopt;
        return it->second;
    }

    void broadcast(const std::string& method, const Json& params) {
        std::vector<std::pair<std::size_t, std::shared_ptr<rpc::ChildConnection>>> running;
        {
            std::lock_guard lock(mutex);
            for (std::size_t i = 0; i < mods.size(); ++i) {
                if (mods[i].state == State::Running && mods[i].conn) running.emplace_back(i, mods[i].conn);
            }
        }
        for (auto& [i, c] : running) c->peer().notify(method, params);
    }

    void activate_matching(std::string_view event) {
        std::vector<std::size_t> matching;
        {
            std::lock_guard lock(mutex);
            for (std::size_t i = 0; i < mods.size(); ++i) {
                for (const auto& a : mods[i].manifest.activation) {
                    // « onLanguage:* » : le premier document ouvert, quel qu'il soit.
                    if (a == event || (a == "onLanguage:*" && event.starts_with("onLanguage:"))) {
                        matching.push_back(i);
                        break;
                    }
                }
            }
        }
        const auto colon = event.find(':');
        const std::string reason(colon == std::string_view::npos ? event : event.substr(colon + 1));
        for (auto i : matching) activate(i, reason);
    }

    void handle(const Json& msg) {
        const std::string type = msg.value("type", std::string());
        if (type == "command") {
            execute_command(msg.value("command", std::string()), msg.value("args", Json::array()), std::nullopt, msg.value("requestId", Json()), nullptr);
        } else if (type == "context") {
            set_context(msg.value("values", Json::object()), "ui");
        } else if (type == "runTask") {
            const Json request_id = msg.value("requestId", Json());
            auto r = start_task(msg, std::nullopt);
            if (!request_id.is_null()) {
                Json e{{"type", "result"}, {"requestId", request_id}};
                if (r) {
                    e["result"] = *r;
                } else {
                    e["error"] = r.error().message;
                }
                emit(std::move(e));
            } else if (!r) {
                message("error", r.error().message);
            }
        } else if (type == "editorOpen" || type == "editorEdit" || type == "editorSave" || type == "editorClose") {
            editor_message(type, msg);
        } else if (type == "willSave") {
            will_save(msg);
        } else if (type == "documentType") {
            emit(Json{{"type", "result"}, {"requestId", msg.value("requestId", Json())}, {"result", document_type(msg.value("path", std::string()))}});
        } else if (type == "didCreateFiles" || type == "didDeleteFiles" || type == "didRenameFiles") {
            // Operations de l'interface (explorateur) : Mods, bus, surveillance.
            const std::string kind = type == "didCreateFiles" ? "created" : type == "didDeleteFiles" ? "deleted" : "renamed";
            Json params{{"files", msg.value("files", Json::array())}};
            broadcast("workspace/" + type, params);
            Json changes = Json::array();
            for (const auto& f : params["files"]) {
                if (kind == "renamed") {
                    changes.push_back(Json{{"path", f.value("from", std::string())}, {"type", "deleted"}, {"renamedTo", f.value("to", std::string())}});
                    changes.push_back(Json{{"path", f.value("to", std::string())}, {"type", "created"}, {"renamedFrom", f.value("from", std::string())}});
                } else {
                    changes.push_back(Json{{"path", f.is_string() ? f.get<std::string>() : f.value("path", std::string())}, {"type", kind}});
                }
            }
            publish("core.files." + kind, params, "ui");
            publish("core.files.changed", Json{{"changes", changes}, {"source", "ui"}}, "core");
        } else if (type == "cancelTask") {
            if (task_manager) (void)task_manager->cancel(msg.value("runId", std::string()));
        } else if (type == "reloadSettings") {
            if (msg.contains("settings")) {
                load_settings_layers(&msg["settings"]);
            } else {
                load_settings_layers();
            }
            refresh_settings(true);
        } else if (type == "updateSetting") {
            const auto i = find(msg.value("mod", std::string()));
            const Json request_id = msg.value("requestId", Json());
            rpc::Result r = i ? update_setting(*i, msg) : rpc_error("Mod inconnu : " + msg.value("mod", std::string()));
            if (!request_id.is_null()) {
                Json e{{"type", "result"}, {"requestId", request_id}};
                if (r) {
                    e["result"] = *r;
                } else {
                    e["error"] = r.error().message;
                }
                emit(std::move(e));
            } else if (!r) {
                message("error", r.error().message);
            }
        } else if (type == "promptResult") {
            prompt_result(msg);
        } else if (type == "willRenameFiles") {
            will_rename(msg);
        } else if (type == "setTrace") {
            set_trace(msg);
        } else if (type == "viewAction") {
            const auto i = owner(view_owner, msg.value("view", std::string()));
            if (!i) return;
            Json params = msg;
            params.erase("type");
            deliver(*i, Outgoing{"view/action", std::move(params), false, nullptr});
        } else if (type == "viewOpened") {
            const std::string view = msg.value("view", std::string());
            const auto i = owner(view_owner, view);
            if (!i) return;
            deliver(*i, Outgoing{"view/opened", Json{{"view", view}}, false, nullptr});
        } else if (type == "didOpen") {
            const std::string path = msg.value("path", std::string());
            const std::string language = msg.value("language", std::string());
            if (!language.empty()) activate_matching("onLanguage:" + language);
            Json notice = msg;
            notice.erase("text");
            notice.erase("type");
            broadcast("workspace/didOpen", notice);
            publish("core.document.opened", Json{{"path", path}, {"language", language}}, "core");
            if (path.empty() || !msg.contains("text")) return;
            Doc doc{language, 1, msg.value("text", std::string())};
            {
                std::lock_guard lock(mutex);
                docs[path] = doc;
            }
            for (auto& session : sessions_for(language, true)) session->did_open(path_from_utf8(path), language, doc.version, doc.text);
        } else if (type == "didChange") {
            const std::string path = msg.value("path", std::string());
            Doc doc;
            {
                std::lock_guard lock(mutex);
                auto it = docs.find(path);
                if (it == docs.end()) return;
                ++it->second.version;
                it->second.text = msg.value("text", std::string());
                doc = it->second;
            }
            for (auto& session : sessions_for(doc.language, false)) session->did_change(path_from_utf8(path), doc.version, doc.text);
            publish("core.document.changed", Json{{"path", path}, {"language", doc.language}, {"version", doc.version}}, "core");
        } else if (type == "didClose") {
            const std::string path = msg.value("path", std::string());
            std::string language;
            {
                std::lock_guard lock(mutex);
                auto it = docs.find(path);
                if (it == docs.end()) return;
                language = it->second.language;
                docs.erase(it);
            }
            for (auto& session : sessions_for(language, false)) session->did_close(path_from_utf8(path));
            publish("core.document.closed", Json{{"path", path}, {"language", language}}, "core");
        } else if (type == "lsp") {
            lsp_request(msg);
        } else if (type == "debug") {
            handle_debug(msg);
        } else if (type == "dap") {
            dap_request(msg);
        } else if (type == "didSave") {
            broadcast("workspace/didSave", msg);
            std::string language;
            const std::string path = msg.value("path", std::string());
            {
                std::lock_guard lock(mutex);
                auto it = docs.find(path);
                if (it != docs.end()) language = it->second.language;
            }
            if (!language.empty()) {
                for (auto& session : sessions_for(language, false)) session->did_save(path_from_utf8(path));
            }
            publish("core.document.saved", Json{{"path", path}, {"language", language}}, "core");
        } else if (type == "setFolders") {
            set_folders(msg);
        } else if (type == "rescan") {
            scan_workspace();
        } else if (type == "focus") {
            broadcast("window/focus", msg);
        } else if (type == "enable" || type == "disable") {
            const auto i = find(msg.value("id", std::string()));
            if (!i) return;
            if (type == "disable") {
                stop_mod(*i, State::Disabled);
            } else {
                {
                    std::lock_guard lock(mutex);
                    auto& m = mods[*i];
                    if (m.state != State::Disabled && m.state != State::Failed) return;
                    m.state = State::Inactive;
                    m.restarts = 0;
                    m.error.clear();
                }
                activate_for_workspace(*i);
                emit_list();
            }
        }
    }

    // Active le Mod i si un de ses evenements de demarrage correspond
    // (index de l'espace de travail : aucun nouveau parcours du disque).
    void activate_for_workspace(std::size_t i) {
        std::vector<std::string> activation;
        {
            std::lock_guard lock(mutex);
            activation = mods[i].manifest.activation;
        }
        constexpr std::string_view prefix = "workspaceContains:";
        for (const auto& a : activation) {
            if (a == "onStartup") {
                activate(i, "onStartup");
                return;
            }
            if (a.starts_with(prefix)) {
                auto found = ws_index.find(std::string_view(a).substr(prefix.size()));
                if (!found.empty()) {
                    activate(i, std::move(found));
                    return;
                }
            }
        }
    }

    // Parcourt tout l'espace de travail, puis active les Mods qu'il demande.
    void scan_workspace() {
        const auto r = roots();
        const auto started_at = std::chrono::steady_clock::now();
        auto fresh = WorkspaceIndex::scan(r);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started_at).count();
        const Json scanned{{"files", fresh.size()}, {"truncated", fresh.truncated()}, {"folders", r.size()}, {"ms", ms}};
        Json e = scanned;
        e["type"] = "workspaceScanned";
        emit(std::move(e));
        publish("core.workspace.scanned", scanned, "core");
        ws_index = std::move(fresh);
        std::size_t n;
        {
            std::lock_guard lock(mutex);
            n = mods.size();
        }
        for (std::size_t i = 0; i < n; ++i) activate_for_workspace(i);
    }

    // Dossiers de l'espace de travail modifies (ajout, retrait) : nouveau
    // parcours, Mods et serveurs de langage prevenus.
    void set_folders(const Json& msg) {
        const auto before = roots();
        {
            std::lock_guard lock(mutex);
            config.folders.clear();
            for (const auto& f : msg.value("folders", Json::array())) {
                if (f.is_string()) config.folders.push_back(path_from_utf8(f.get<std::string>()));
            }
        }
        const auto after = roots();
        Json added = Json::array(), removed = Json::array();
        for (const auto& f : after) {
            if (std::find(before.begin(), before.end(), f) == before.end()) added.push_back(Json{{"uri", path_to_uri(f)}, {"name", path_to_utf8(f.filename())}});
        }
        for (const auto& f : before) {
            if (std::find(after.begin(), after.end(), f) == after.end()) removed.push_back(Json{{"uri", path_to_uri(f)}, {"name", path_to_utf8(f.filename())}});
        }
        if (added.empty() && removed.empty()) return;
        std::vector<std::shared_ptr<LspSession>> sessions;
        {
            std::lock_guard lock(mutex);
            for (auto& e : servers) {
                if (e.session) sessions.push_back(e.session);
            }
        }
        const Json event{{"event", {{"added", added}, {"removed", removed}}}};
        for (auto& s : sessions) s->notify("workspace/didChangeWorkspaceFolders", event);
        broadcast("workspace/didChangeFolders", workspace_json());
        if (watcher) watcher->set_roots(roots());
        publish("core.workspace.foldersChanged", Json{{"workspace", workspace_json()}, {"added", added}, {"removed", removed}}, "core");
        scan_workspace();
    }

    void start() {
        auto found = discover(config.mod_dirs);
        {
            std::lock_guard lock(mutex);
            for (auto& m : found.mods) {
                ModRuntime r;
                r.manifest = std::move(m);
                for (const auto& d : config.disabled) {
                    if (d == r.manifest.id) r.state = State::Disabled;
                }
                const std::size_t index = mods.size();
                if (auto views = r.manifest.contributes.find("views"); views != r.manifest.contributes.end() && views->is_array()) {
                    for (const auto& v : *views) view_owner.emplace(v.value("id", std::string()), index);
                }
                mods.push_back(std::move(r));
            }
        }
        for (const auto& e : found.errors) message("warning", "Mod ignore : " + e);
        std::vector<std::pair<std::string, std::string>> notes;  // (mod, texte) pour la sortie
        {
            std::lock_guard lock(mutex);
            check_compatibility_locked();
            for (std::size_t i = 0; i < mods.size(); ++i) {
                auto& mf = mods[i].manifest;
                if (mods[i].state == State::Incompatible) {
                    notes.emplace_back(mf.id, "incompatible : " + mods[i].error);
                    continue;
                }
                // Espaces de noms : le premier Mod qui en revendique un le garde.
                std::vector<std::string> kept;
                for (const auto& ns : mf.namespaces) {
                    auto [it, inserted] = namespace_owner.emplace(ns, i);
                    if (inserted || it->second == i) {
                        kept.push_back(ns);
                    } else {
                        notes.emplace_back(mf.id, "espace de noms « " + ns + " » deja pris par " + mods[it->second].manifest.id);
                    }
                }
                mf.namespaces = std::move(kept);
                if (auto cmds = mf.contributes.find("commands"); cmds != mf.contributes.end() && cmds->is_array()) {
                    for (const auto& c : *cmds) {
                        if (auto err = add_command_locked(i, c, false); !err.empty()) notes.emplace_back(mf.id, err);
                    }
                }
            }
            // Raccourcis (contributes.keybindings) rattaches a leur commande.
            for (std::size_t i = 0; i < mods.size(); ++i) {
                const auto& mf = mods[i].manifest;
                if (mods[i].state == State::Incompatible) continue;
                auto kb = mf.contributes.find("keybindings");
                if (kb == mf.contributes.end() || !kb->is_array()) continue;
                for (const auto& k : *kb) {
                    auto it = commands.find(k.value("command", std::string()));
                    if (it == commands.end()) {
                        notes.emplace_back(mf.id, "raccourci pour une commande inconnue : " + k.value("command", std::string()));
                        continue;
                    }
                    Json binding{{"key", k.value("key", std::string())}, {"when", k.value("when", std::string())}};
                    if (k.contains("mac")) binding["mac"] = k["mac"];
                    it->second.meta["keybindings"].push_back(std::move(binding));
                }
            }
        }
        for (auto& [mod, text] : notes) mod_log(mod, text);
        load_settings_layers();
        refresh_settings(false);
        // Taches et analyseurs declares (contributes.problemMatchers, contributes.tasks).
        {
            std::weak_ptr<Impl> weak = weak_from_this();
            task_manager = std::make_unique<TaskManager>([weak](const Json& e) {
                if (auto self = weak.lock()) self->on_task_event(e);
            });
            std::vector<Manifest> usable_mods;
            {
                std::lock_guard lock(mutex);
                for (const auto& m : mods) {
                    if (usable(m)) usable_mods.push_back(m.manifest);
                }
            }
            for (const auto& mf : usable_mods) {
                for (const auto& pm : mf.contributes.value("problemMatchers", Json::array())) {
                    auto m = ProblemMatcher::from_json(pm);
                    if (!m) {
                        mod_log(mf.id, m.error().message());
                    } else if (!mf.owns_name(m->name)) {
                        mod_log(mf.id, "analyseur « " + m->name + " » hors des espaces de noms du Mod");
                    } else {
                        task_manager->define_matcher(std::move(*m));
                    }
                }
            }
            for (const auto& mf : usable_mods) {
                for (const auto& tj : mf.contributes.value("tasks", Json::array())) {
                    auto t = task_from_json(tj, &mf, mf.id);
                    if (!t) {
                        mod_log(mf.id, t.error().message());
                    } else if (!mf.owns_name(t->name)) {
                        mod_log(mf.id, "tache « " + t->name + " » hors des espaces de noms du Mod");
                    } else if (!mf.permission("process.spawn")) {
                        mod_log(mf.id, "tache « " + t->name + " » ignoree : permission process.spawn non declaree");
                    } else if (!scope_allows(*mf.permission("process.spawn"), "executables", executable_stem(path_to_utf8(t->program)))) {
                        mod_log(mf.id, "tache « " + t->name + " » ignoree : process.spawn ne couvre pas « " +
                                           executable_stem(path_to_utf8(t->program)) + " »");
                    } else {
                        task_manager->define(std::move(*t));
                    }
                }
            }
        }
        // Serveurs de langage declares dans les manifestes.
        std::vector<std::pair<std::size_t, LspServerSpec>> declared;
        std::vector<std::pair<std::string, std::string>> refused_servers;
        {
            std::lock_guard lock(mutex);
            for (std::size_t i = 0; i < mods.size(); ++i) {
                if (!usable(mods[i])) continue;
                for (const auto& ls : mods[i].manifest.language_servers) {
                    LspServerSpec spec;
                    spec.id = ls.id;
                    spec.languages = ls.languages;
                    auto program = path_from_utf8(expand_variables(ls.command, mods[i].manifest));
                    if (program.has_parent_path() && program.is_relative()) program = mods[i].manifest.dir / program;
                    spec.process.program = program;
                    for (const auto& a : ls.args) spec.process.args.push_back(expand_variables(a, mods[i].manifest));
                    spec.initialization_options = ls.raw.value("initializationOptions", Json::object());
                    spec.settings = ls.raw.value("settings", Json::object());
                    const auto* perm = mods[i].manifest.permission("process.spawn");
                    const auto stem = executable_stem(path_to_utf8(program));
                    if (!perm || !scope_allows(*perm, "executables", stem)) {
                        refused_servers.emplace_back(mods[i].manifest.id, "serveur « " + ls.id + " » ignore : process.spawn ne couvre pas « " + stem + " »");
                        continue;
                    }
                    declared.emplace_back(i, std::move(spec));
                }
            }
        }
        for (auto& [mod, why] : refused_servers) mod_log(mod, why);
        for (auto& [i, spec] : declared) register_server(i, std::move(spec));
        {
            std::weak_ptr<Impl> weak = weak_from_this();
            watcher = std::make_unique<FileWatcher>([weak](const std::string& sub, const std::vector<FileWatcher::Change>& changes) {
                if (auto self = weak.lock()) self->on_watch(sub, changes);
            });
            watcher->set_roots(roots());
        }
        load_document_types();
        emit_list();
        emit_commands();
        emit_ui_contributions();
        emit_task_definitions();
        emit_document_types();
        scan_workspace();
    }

    void shutdown() {
        {
            std::lock_guard lock(task_mutex);
            quitting = true;
        }
        task_cv.notify_all();
        watchdog_cv.notify_all();
        if (worker.joinable()) worker.join();
        if (watchdog.joinable()) watchdog.join();
        // Taches : arretees avant les Mods (et leurs sous-processus avec).
        std::unique_ptr<TaskManager> stopping_tasks;
        {
            std::lock_guard lock(mutex);
            stopping_tasks = std::move(task_manager);
        }
        stopping_tasks.reset();
        std::unique_ptr<FileWatcher> stopping_watcher;
        {
            std::lock_guard lock(mutex);
            stopping_watcher = std::move(watcher);
        }
        stopping_watcher.reset();
        debug_stop();
        // Arret en parallele : chaque Mod a droit a son delai de grace.
        std::vector<std::thread> stoppers;
        std::size_t n;
        {
            std::lock_guard lock(mutex);
            n = mods.size();
        }
        for (std::size_t i = 0; i < n; ++i) {
            stoppers.emplace_back([this, i] {
                std::shared_ptr<rpc::ChildConnection> c;
                {
                    std::lock_guard lock(mutex);
                    mods[i].stopping = true;
                    c = mods[i].conn;
                }
                if (!c) return;
                (void)c->peer().call("shutdown", nullptr, std::chrono::milliseconds(1000));
                c->peer().notify("exit", nullptr);
                c->stop(std::chrono::milliseconds(1000));
            });
        }
        std::vector<std::shared_ptr<LspSession>> sessions;
        {
            std::lock_guard lock(mutex);
            for (auto& e : servers) {
                if (e.session) sessions.push_back(std::move(e.session));
            }
        }
        for (auto& session : sessions) stoppers.emplace_back([session] { session->stop(); });
        for (auto& t : stoppers) t.join();
        sessions.clear();
        std::vector<std::shared_ptr<rpc::ChildConnection>> conns;
        {
            std::lock_guard lock(mutex);
            for (auto& m : mods) {
                if (m.conn) conns.push_back(std::move(m.conn));
            }
        }
        conns.clear();
    }
};

Host::Host(HostConfig config) : impl_(std::make_shared<Impl>(std::move(config))) {
    impl_->worker = std::thread([impl = impl_.get()] { impl->run_worker(); });
    impl_->watchdog = std::thread([impl = impl_.get()] { impl->run_watchdog(); });
}

Host::~Host() { impl_->shutdown(); }

void Host::start() {
    {
        std::lock_guard lock(impl_->mutex);
        if (impl_->started) return;
        impl_->started = true;
    }
    impl_->schedule([impl = impl_.get()] { impl->start(); });
}

void Host::post(Json message) {
    impl_->schedule([impl = impl_.get(), m = std::move(message)] { impl->handle(m); });
}

std::optional<Json> Host::poll() {
    std::lock_guard lock(impl_->mutex);
    if (impl_->events.empty()) return std::nullopt;
    Json e = std::move(impl_->events.front());
    impl_->events.pop_front();
    return e;
}

void Host::set_wakeup(std::function<void()> wakeup) {
    std::lock_guard lock(impl_->mutex);
    impl_->wakeup = std::move(wakeup);
}

Json Host::list() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->list_locked();
}

}  // namespace eu::mods
