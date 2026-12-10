#include "europa/mods/host.hpp"

#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

#include "europa/base/log.hpp"
#include "europa/base/path.hpp"
#include "europa/mods/manifest.hpp"
#include "europa/rpc/child_connection.hpp"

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

    std::thread worker;
    std::mutex task_mutex;
    std::condition_variable task_cv;
    std::deque<std::function<void()>> tasks;
    bool quitting = false;

    explicit Impl(HostConfig c) : config(std::move(c)) {}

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

    // Active le Mod i (sur le fil de travail).
    void activate(std::size_t i) {
        process::Spec spec;
        std::uint64_t generation = 0;
        std::string id;
        {
            std::lock_guard lock(mutex);
            auto& m = mods[i];
            if (m.state == State::Starting || m.state == State::Running || m.state == State::Disabled) return;
            id = m.manifest.id;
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
                  {"workspace", {{"root", path_to_utf8(config.workspace)}}},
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

    void install_handlers(rpc::ChildConnection& c, std::size_t /*i*/, const std::string& id) {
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
        c.peer().on_request("host/info", [weak](const Json&) -> rpc::Result {
            auto self = weak.lock();
            if (!self) return Json::object();
            return Json{{"modApi", kModApi},
                        {"core", {{"version", self->config.core_version}}},
                        {"workspace", {{"root", path_to_utf8(self->config.workspace)}}}};
        });
    }

    void on_ready(std::size_t i, std::uint64_t generation) {
        std::shared_ptr<rpc::ChildConnection> c;
        std::vector<Outgoing> queued;
        {
            std::lock_guard lock(mutex);
            auto& m = mods[i];
            if (m.generation != generation || m.state != State::Starting) return;
            m.state = State::Running;
            c = m.conn;
            queued.swap(m.queued);
        }
        emit_list();
        c->peer().notify("initialized", Json::object());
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
        c->peer().request(o.method, std::move(o.params), [weak, id, ui = o.ui_request_id, method = o.method](rpc::Result r) {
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
            if (!o.ui_request_id.is_null()) {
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
        for (auto i : matching) activate(i);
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
            if (msg.contains("language")) activate_matching("onLanguage:" + msg.value("language", std::string()));
            broadcast("workspace/didOpen", msg);
        } else if (type == "didSave") {
            broadcast("workspace/didSave", msg);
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

    // Active le Mod i si un de ses evenements de demarrage correspond.
    void activate_for_workspace(std::size_t i) {
        std::vector<std::string> activation;
        {
            std::lock_guard lock(mutex);
            activation = mods[i].manifest.activation;
        }
        for (const auto& a : activation) {
            if (a == "onStartup" ||
                (a.starts_with("workspaceContains:") &&
                 workspace_contains(config.workspace, std::string_view(a).substr(std::string_view("workspaceContains:").size())))) {
                activate(i);
                return;
            }
        }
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
        emit_list();
        std::size_t n;
        {
            std::lock_guard lock(mutex);
            n = mods.size();
        }
        for (std::size_t i = 0; i < n; ++i) activate_for_workspace(i);
    }

    void shutdown() {
        {
            std::lock_guard lock(task_mutex);
            quitting = true;
        }
        task_cv.notify_all();
        if (worker.joinable()) worker.join();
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
        for (auto& t : stoppers) t.join();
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
