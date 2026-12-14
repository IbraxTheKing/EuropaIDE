#include "europa/mods/host.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

#include "europa/base/log.hpp"
#include "europa/base/path.hpp"
#include "europa/mods/manifest.hpp"
#include "europa/rpc/child_connection.hpp"
#include "dap_session.hpp"
#include "lsp_session.hpp"

namespace eu::mods {

namespace {

constexpr std::string_view kModApi = "1.0";

enum class State { Inactive, Starting, Running, Stopped, Failed, Disabled };

std::string_view to_string(State s) {
    switch (s) {
        case State::Inactive: return "inactive";
        case State::Starting: return "starting";
        case State::Running: return "running";
        case State::Stopped: return "stopped";
        case State::Failed: return "failed";
        case State::Disabled: return "disabled";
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

struct ModRuntime {
    Manifest manifest;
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
};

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
    std::map<std::string, std::size_t> command_owner;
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
    std::mutex task_mutex;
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
        return j;
    }

    Json list_locked() const {
        Json arr = Json::array();
        for (const auto& m : mods) arr.push_back(describe(m));
        return arr;
    }

    void emit_list() {
        Json list;
        {
            std::lock_guard lock(mutex);
            list = list_locked();
        }
        emit(Json{{"type", "mods"}, {"mods", std::move(list)}});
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
        process::Spec spec;
        std::uint64_t generation = 0;
        std::string id;
        {
            std::lock_guard lock(mutex);
            auto& m = mods[i];
            if (m.state == State::Starting || m.state == State::Running || m.state == State::Disabled) return;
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
        install_handlers(*c, i, id);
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
                  {"core", {{"version", config.core_version}}},
                  {"mod", {{"id", id}, {"dir", spec.env[1].second}}},
                  {"workspace", workspace_json()},
                  {"platform", current_platform()},
                  {"settings", config.settings.value(id, Json::object())}};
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
                        {"core", {{"version", self->config.core_version}}},
                        {"workspace", self->workspace_json()}};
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
                    if (a == event) matching.push_back(i);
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
            const std::string command = msg.value("command", std::string());
            const auto i = owner(command_owner, command);
            const Json request_id = msg.value("requestId", Json());
            if (!i) {
                if (!request_id.is_null()) emit(Json{{"type", "result"}, {"requestId", request_id}, {"error", "commande inconnue : " + command}});
                return;
            }
            deliver(*i, Outgoing{"command/execute",
                                 Json{{"command", command}, {"args", msg.value("args", Json::array())}}, true, request_id});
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
            broadcast("workspace/didOpen", notice);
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
        emit(Json{{"type", "workspaceScanned"}, {"files", fresh.size()}, {"truncated", fresh.truncated()}, {"folders", r.size()}, {"ms", ms}});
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
                if (auto cmds = r.manifest.contributes.find("commands"); cmds != r.manifest.contributes.end() && cmds->is_array()) {
                    for (const auto& c : *cmds) command_owner.emplace(c.value("id", std::string()), index);
                }
                if (auto views = r.manifest.contributes.find("views"); views != r.manifest.contributes.end() && views->is_array()) {
                    for (const auto& v : *views) view_owner.emplace(v.value("id", std::string()), index);
                }
                mods.push_back(std::move(r));
            }
        }
        for (const auto& e : found.errors) message("warning", "Mod ignore : " + e);
        // Serveurs de langage declares dans les manifestes.
        std::vector<std::pair<std::size_t, LspServerSpec>> declared;
        {
            std::lock_guard lock(mutex);
            for (std::size_t i = 0; i < mods.size(); ++i) {
                if (mods[i].state == State::Disabled) continue;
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
                    declared.emplace_back(i, std::move(spec));
                }
            }
        }
        for (auto& [i, spec] : declared) register_server(i, std::move(spec));
        emit_list();
        scan_workspace();
    }

    void shutdown() {
        {
            std::lock_guard lock(task_mutex);
            quitting = true;
        }
        task_cv.notify_all();
        if (worker.joinable()) worker.join();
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
