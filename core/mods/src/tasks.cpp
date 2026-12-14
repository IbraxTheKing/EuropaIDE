#include "europa/mods/tasks.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <regex>
#include <set>
#include <thread>

#include "europa/base/path.hpp"
#include "europa/process/process.hpp"

namespace eu::mods {

namespace {

constexpr std::size_t kCaptureLimit = 1u << 20;  // 1 Mio par flux

int lsp_severity(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (s.starts_with("err") || s == "fatal" || s == "fatal error") return 1;
    if (s.starts_with("warn")) return 2;
    if (s.starts_with("info") || s == "note") return 3;
    if (s == "hint") return 4;
    return 0;
}

}  // namespace

Expected<ProblemMatcher> ProblemMatcher::from_json(const Json& j) {
    if (!j.is_object()) return make_error(ErrorCode::Parse, "analyseur : objet attendu");
    ProblemMatcher m;
    m.name = j.value("name", std::string());
    m.regexp = j.value("regexp", std::string());
    if (m.regexp.empty()) return make_error(ErrorCode::Parse, "analyseur " + m.name + " : regexp manquante");
    try {
        (void)std::regex(m.regexp, std::regex::ECMAScript);
        if (auto p = j.value("progress", std::string()); !p.empty()) {
            (void)std::regex(p, std::regex::ECMAScript);
            m.progress_regexp = p;
        }
    } catch (const std::regex_error& e) {
        return make_error(ErrorCode::Parse, "analyseur " + m.name + " : expression invalide (" + e.what() + ")");
    }
    m.file = j.value("file", 1);
    m.line = j.value("line", 2);
    m.column = j.value("column", 3);
    m.severity = j.value("severity", 4);
    m.message = j.value("message", 5);
    m.code = j.value("code", 0);
    m.source = j.value("source", m.name);
    m.default_severity = j.value("defaultSeverity", std::string("error"));
    return m;
}

Json TaskDefinition::to_json() const {
    Json env_json = Json::object();
    for (const auto& [k, v] : env) env_json[k] = v;
    return Json{{"name", name},
                {"label", label},
                {"owner", owner},
                {"group", group},
                {"command", path_to_utf8(program)},
                {"args", args},
                {"cwd", path_to_utf8(cwd)},
                {"env", std::move(env_json)},
                {"background", background},
                {"dependsOn", depends_on},
                {"dependsOrder", parallel_dependencies ? "parallel" : "sequence"},
                {"problemMatchers", matcher_names}};
}

namespace {

struct Run {
    std::string id;
    std::string group;  // execution racine (annulation en cascade)
    TaskDefinition def;
    std::vector<std::string> prereqs;
    enum class Phase { Queued, Running, Done } phase = Phase::Queued;
    bool cancelled = false;
    std::string error;
    int exit_code = -1;
    std::unique_ptr<process::Child> child;
    std::thread thread;
    std::atomic<bool> thread_done{false};
    std::chrono::steady_clock::time_point started_at;

    // Sortie (fil de lecture de chaque flux).
    std::string partial_out, partial_err;
    std::mutex data_mutex;  // diagnostics et captures, partages par les deux flux
    std::map<std::string, Json> diagnostics;  // chemin -> [diagnostic LSP]
    std::string captured_out, captured_err;
    std::vector<std::regex> regexes;  // un par analyseur
    std::vector<std::regex> progress;
    std::vector<std::size_t> progress_owner;

    [[nodiscard]] bool ok() const { return phase == Phase::Done && !cancelled && error.empty() && exit_code == 0; }

    Json base(std::string_view event) const {
        return Json{{"event", event}, {"runId", id}, {"task", def.name}, {"label", def.label}, {"owner", def.owner}, {"group", def.group}};
    }
};

}  // namespace

struct TaskManager::State : std::enable_shared_from_this<TaskManager::State> {
    Listener listener;
    int max_parallel = 4;
    mutable std::mutex mutex;
    std::map<std::string, ProblemMatcher> matchers;
    std::map<std::string, TaskDefinition> defs;
    std::vector<std::shared_ptr<Run>> runs;  // ordre de soumission
    std::uint64_t next_id = 1;
    bool closing = false;
    // Fil d'ordonnancement : seul a lancer les processus. Sous Linux, un
    // enfant recoit PR_SET_PDEATHSIG a la fin du *fil* qui l'a cree : lancer
    // depuis le fil d'une tache terminee tuerait la suivante.
    std::thread scheduler;
    std::condition_variable wake_cv;
    bool wake = false;

    void run_scheduler() {
        for (;;) {
            {
                std::unique_lock lock(mutex);
                wake_cv.wait(lock, [&] { return wake || closing; });
                if (closing) return;
                wake = false;
            }
            schedule_now();
        }
    }

    // Demande un passage du fil d'ordonnancement.
    void pump() {
        {
            std::lock_guard lock(mutex);
            wake = true;
        }
        wake_cv.notify_all();
    }

    void emit(const Json& e) {
        {
            std::lock_guard lock(mutex);
            if (closing) return;
        }
        if (listener) listener(e);
    }

    std::shared_ptr<Run> find_locked(const std::string& id) const {
        for (const auto& r : runs) {
            if (r->id == id) return r;
        }
        return nullptr;
    }

    // Cree les executions de `def` et de ses dependances ; renvoie l'id de `def`.
    Expected<std::string> plan(TaskDefinition def, std::vector<std::string>& stack, const std::string& group,
                               std::vector<std::shared_ptr<Run>>& created) {
        for (const auto& n : def.matcher_names) {
            auto it = matchers.find(n);
            if (it == matchers.end()) return make_error(ErrorCode::NotFound, "analyseur inconnu : " + n);
            def.matchers.push_back(it->second);
        }
        if (def.label.empty()) def.label = def.name.empty() ? path_to_utf8(def.program.filename()) : def.name;
        auto run = std::make_shared<Run>();
        run->id = "t" + std::to_string(next_id++);
        run->group = group.empty() ? run->id : group;
        if (!def.name.empty()) stack.push_back(def.name);
        std::string previous;
        for (const auto& dep : def.depends_on) {
            if (std::find(stack.begin(), stack.end(), dep) != stack.end()) {
                return make_error(ErrorCode::InvalidArgument, "dependance circulaire : " + dep);
            }
            auto it = defs.find(dep);
            if (it == defs.end()) return make_error(ErrorCode::NotFound, "tache inconnue : " + dep);
            auto id = plan(it->second, stack, run->group, created);
            if (!id) return id;
            if (!def.parallel_dependencies && !previous.empty()) {
                for (auto& c : created) {
                    if (c->id == *id) c->prereqs.push_back(previous);
                }
            }
            run->prereqs.push_back(*id);
            previous = *id;
        }
        if (!def.name.empty()) stack.pop_back();
        for (const auto& m : def.matchers) {
            run->regexes.emplace_back(m.regexp, std::regex::ECMAScript);
            if (!m.progress_regexp.empty()) {
                run->progress.emplace_back(m.progress_regexp, std::regex::ECMAScript);
                run->progress_owner.push_back(run->regexes.size() - 1);
            }
        }
        run->def = std::move(def);
        created.push_back(run);
        return run->id;
    }

    Expected<std::string> submit(TaskDefinition def) {
        std::vector<std::shared_ptr<Run>> created;
        std::string root;
        {
            std::lock_guard lock(mutex);
            if (closing) return make_error(ErrorCode::Cancelled, "gestionnaire de taches arrete");
            std::vector<std::string> stack;
            auto id = plan(std::move(def), stack, {}, created);
            if (!id) return std::unexpected(id.error());
            root = *id;
            // Toutes les executions du plan partagent le groupe de la racine.
            for (auto& c : created) c->group = root;
            for (auto& c : created) runs.push_back(c);
        }
        for (auto& c : created) {
            Json e = c->base("queued");
            e["prereqs"] = c->prereqs;
            emit(e);
        }
        pump();
        return root;
    }

    // Demarre ce qui peut l'etre ; termine ce dont une dependance a echoue.
    void schedule_now() {
        std::vector<Json> events;
        std::vector<std::shared_ptr<Run>> to_start;
        std::vector<std::thread> reap;
        {
            std::lock_guard lock(mutex);
            if (closing) return;
            for (bool changed = true; changed;) {
                changed = false;
                for (auto& r : runs) {
                    if (r->phase != Run::Phase::Queued) continue;
                    std::shared_ptr<Run> failed;
                    bool ready = true;
                    for (const auto& p : r->prereqs) {
                        auto pr = find_locked(p);
                        if (!pr) continue;
                        if (pr->phase != Run::Phase::Done) {
                            ready = false;
                        } else if (!pr->ok()) {
                            failed = pr;
                        }
                    }
                    if (failed) {
                        r->phase = Run::Phase::Done;
                        r->error = "dependance en echec : " + failed->def.label;
                        Json e = r->base("ended");
                        e["ok"] = false;
                        e["error"] = r->error;
                        e["cancelled"] = r->cancelled;
                        events.push_back(std::move(e));
                        changed = true;
                    } else if (ready) {
                        int running = 0;
                        for (const auto& o : runs) {
                            if (o->phase == Run::Phase::Running && !o->def.background) ++running;
                        }
                        if (r->def.background || running < max_parallel) {
                            r->phase = Run::Phase::Running;
                            r->started_at = std::chrono::steady_clock::now();
                            to_start.push_back(r);
                        }
                    }
                }
            }
            // Executions terminees dont le fil est fini : retirees (sauf si
            // une execution en attente en depend encore).
            std::set<std::string> needed;
            for (const auto& o : runs) {
                if (o->phase != Run::Phase::Done) needed.insert(o->prereqs.begin(), o->prereqs.end());
            }
            std::vector<std::shared_ptr<Run>> kept;
            for (auto& r : runs) {
                bool remove = r->phase == Run::Phase::Done && !needed.contains(r->id);
                if (remove && r->thread.joinable() && !r->thread_done) remove = false;
                if (!remove) {
                    kept.push_back(r);
                } else if (r->thread.joinable()) {
                    reap.push_back(std::move(r->thread));
                }
            }
            runs = std::move(kept);
        }
        for (auto& t : reap) t.join();
        for (auto& e : events) emit(e);
        for (auto& r : to_start) start(r);
        // Un echec de lancement ou une cascade peut debloquer d'autres taches.
        if (!events.empty() || !to_start.empty()) {
            std::lock_guard lock(mutex);
            wake = true;
        }
    }

    void start(const std::shared_ptr<Run>& r) {
        process::Spec spec;
        spec.program = r->def.program;
        spec.args = r->def.args;
        spec.cwd = r->def.cwd;
        spec.env = r->def.env;
        spec.kill_tree = true;
        auto child = process::Child::spawn(spec);
        if (!child) {
            finish(r, -1, "lancement impossible : " + child.error().message());
            return;
        }
        {
            std::lock_guard lock(mutex);
            r->child = std::move(*child);
            if (r->cancelled) r->child->kill();  // annulee pendant le lancement
        }
        Json e = r->base("started");
        e["pid"] = r->child->pid();
        e["command"] = path_to_utf8(r->def.program);
        e["args"] = r->def.args;
        e["cwd"] = path_to_utf8(r->def.cwd);
        e["background"] = r->def.background;
        emit(e);
        std::weak_ptr<State> weak = weak_from_this();
        std::lock_guard lock(mutex);
        r->thread = std::thread([weak, r] {
            process::Child& c = *r->child;
            if (!r->def.input.empty()) (void)c.write(r->def.input);
            c.close_stdin();
            std::thread err([weak, r, &c] {
                char buf[4096];
                for (std::size_t n; (n = c.read_stderr(buf, sizeof buf)) > 0;) {
                    if (auto self = weak.lock()) self->chunk(*r, false, std::string_view(buf, n));
                }
            });
            char buf[4096];
            for (std::size_t n; (n = c.read_stdout(buf, sizeof buf)) > 0;) {
                if (auto self = weak.lock()) self->chunk(*r, true, std::string_view(buf, n));
            }
            err.join();
            const int code = c.wait();
            if (auto self = weak.lock()) {
                self->flush(*r);
                self->finish(r, code, {});
            }
            r->thread_done = true;
            if (auto self = weak.lock()) self->pump();
        });
    }

    // Morceau de sortie : lignes completes diffusees, analysees.
    void chunk(Run& r, bool out, std::string_view data) {
        std::string& partial = out ? r.partial_out : r.partial_err;
        partial.append(data);
        const auto last = partial.rfind('\n');
        if (last == std::string::npos) {
            if (partial.size() < 64 * 1024) return;  // ligne geante : diffusee telle quelle
            lines(r, out, std::exchange(partial, {}));
            return;
        }
        std::string complete = partial.substr(0, last + 1);
        partial.erase(0, last + 1);
        lines(r, out, std::move(complete));
    }

    void flush(Run& r) {
        if (!r.partial_out.empty()) lines(r, true, std::exchange(r.partial_out, {}));
        if (!r.partial_err.empty()) lines(r, false, std::exchange(r.partial_err, {}));
    }

    void lines(Run& r, bool out, std::string text) {
        bool new_diagnostics = false;
        std::optional<double> percent;
        if (!r.regexes.empty()) {
            std::size_t start = 0;
            while (start < text.size()) {
                auto end = text.find('\n', start);
                if (end == std::string::npos) end = text.size();
                std::string line = text.substr(start, end - start);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                start = end + 1;
                for (std::size_t k = 0; k < r.regexes.size(); ++k) {
                    std::smatch m;
                    if (!std::regex_search(line, m, r.regexes[k])) continue;
                    if (add_diagnostic(r, r.def.matchers[k], m)) new_diagnostics = true;
                    break;
                }
                for (std::size_t k = 0; k < r.progress.size(); ++k) {
                    std::smatch m;
                    if (std::regex_search(line, m, r.progress[k]) && m.size() > 1) {
                        try {
                            percent = std::stod(m[1].str());
                        } catch (...) {
                        }
                    }
                }
            }
        }
        {
            std::lock_guard lock(r.data_mutex);
            if (r.def.capture) {
                std::string& cap = out ? r.captured_out : r.captured_err;
                if (cap.size() < kCaptureLimit) cap.append(text, 0, kCaptureLimit - cap.size());
            }
        }
        Json e = r.base("output");
        e["stream"] = out ? "stdout" : "stderr";
        e["text"] = std::move(text);
        emit(e);
        if (percent) {
            Json p = r.base("progress");
            p["percent"] = *percent;
            emit(p);
        }
        // Taches de fond : diagnostics a chaque nouveaute (pas de fin a attendre).
        if (new_diagnostics && r.def.background) emit_diagnostics(r);
    }

    bool add_diagnostic(Run& r, const ProblemMatcher& pm, const std::smatch& m) {
        auto group = [&](int i) -> std::string { return i > 0 && static_cast<std::size_t>(i) < m.size() ? m[static_cast<std::size_t>(i)].str() : std::string(); };
        const std::string file = group(pm.file);
        if (file.empty()) return false;
        auto path = path_from_utf8(file);
        if (path.is_relative() && !r.def.cwd.empty()) path = r.def.cwd / path;
        path = path.lexically_normal();
        auto number = [&](int i) {
            try {
                return std::max(0, std::stoi(group(i)) - 1);
            } catch (...) {
                return 0;
            }
        };
        const int line = number(pm.line), column = number(pm.column);
        int severity = lsp_severity(group(pm.severity));
        if (severity == 0) severity = lsp_severity(pm.default_severity);
        if (severity == 0) severity = 1;
        Json d{{"range", {{"start", {{"line", line}, {"character", column}}}, {"end", {{"line", line}, {"character", column}}}}},
               {"severity", severity},
               {"message", group(pm.message)},
               {"source", pm.source}};
        if (auto code = group(pm.code); !code.empty()) d["code"] = code;
        std::lock_guard lock(r.data_mutex);
        auto& list = r.diagnostics[path_to_utf8(path)];
        if (!list.is_array()) list = Json::array();
        list.push_back(std::move(d));
        return true;
    }

    void emit_diagnostics(Run& r) {
        Json files = Json::object();
        {
            std::lock_guard lock(r.data_mutex);
            for (const auto& [p, list] : r.diagnostics) files[p] = list;
        }
        if (files.empty() && r.def.matchers.empty()) return;
        Json e = r.base("diagnostics");
        e["files"] = std::move(files);
        emit(e);
    }

    void finish(const std::shared_ptr<Run>& r, int code, std::string error) {
        bool cancelled = false, ok = false;
        std::string err;
        {
            std::lock_guard lock(mutex);
            r->phase = Run::Phase::Done;
            r->exit_code = code;
            if (!error.empty()) r->error = std::move(error);
            cancelled = r->cancelled;
            ok = r->ok();
            err = r->error;
        }
        emit_diagnostics(*r);
        Json e = r->base("ended");
        e["exitCode"] = code;
        e["cancelled"] = cancelled;
        e["ok"] = ok;
        if (!err.empty()) e["error"] = err;
        e["durationMs"] = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - r->started_at).count();
        if (r->def.capture) {
            std::lock_guard lock(r->data_mutex);
            e["stdout"] = r->captured_out;
            e["stderr"] = r->captured_err;
        }
        emit(e);
        bool has_thread = false;
        {
            std::lock_guard lock(mutex);
            has_thread = r->thread.joinable();
        }
        if (!has_thread) pump();  // echec de lancement : pas de fil
    }

    bool cancel_where(const std::function<bool(const Run&)>& pred) {
        std::vector<Json> events;
        bool any = false;
        {
            std::lock_guard lock(mutex);
            for (auto& r : runs) {
                if (r->phase == Run::Phase::Done || !pred(*r)) continue;
                any = true;
                r->cancelled = true;
                if (r->phase == Run::Phase::Running) {
                    if (r->child) r->child->kill();
                } else {
                    r->phase = Run::Phase::Done;
                    r->error = "annulee";
                    Json e = r->base("ended");
                    e["ok"] = false;
                    e["cancelled"] = true;
                    e["error"] = r->error;
                    events.push_back(std::move(e));
                }
            }
        }
        for (auto& e : events) emit(e);
        pump();
        return any;
    }
};

TaskManager::TaskManager(Listener listener, int max_parallel) : state_(std::make_shared<State>()) {
    state_->listener = std::move(listener);
    state_->max_parallel = std::max(1, max_parallel);
    state_->scheduler = std::thread([s = state_.get()] { s->run_scheduler(); });
}

TaskManager::~TaskManager() {
    {
        std::lock_guard lock(state_->mutex);
        state_->closing = true;
    }
    // Plus aucun lancement apres l'arret du fil d'ordonnancement.
    state_->wake_cv.notify_all();
    if (state_->scheduler.joinable()) state_->scheduler.join();
    std::vector<std::thread> threads;
    {
        std::lock_guard lock(state_->mutex);
        for (auto& r : state_->runs) {
            r->cancelled = true;
            if (r->child && r->phase == Run::Phase::Running) r->child->kill();
            if (r->thread.joinable()) threads.push_back(std::move(r->thread));
        }
    }
    for (auto& t : threads) t.join();
}

void TaskManager::define_matcher(ProblemMatcher matcher) {
    std::lock_guard lock(state_->mutex);
    state_->matchers[matcher.name] = std::move(matcher);
}

void TaskManager::define(TaskDefinition task) {
    std::lock_guard lock(state_->mutex);
    state_->defs[task.name] = std::move(task);
}

bool TaskManager::undefine(const std::string& name) {
    std::lock_guard lock(state_->mutex);
    return state_->defs.erase(name) > 0;
}

std::vector<TaskDefinition> TaskManager::definitions() const {
    std::lock_guard lock(state_->mutex);
    std::vector<TaskDefinition> out;
    for (const auto& [n, d] : state_->defs) out.push_back(d);
    return out;
}

Expected<std::string> TaskManager::run(const std::string& name) {
    TaskDefinition def;
    {
        std::lock_guard lock(state_->mutex);
        auto it = state_->defs.find(name);
        if (it == state_->defs.end()) return make_error(ErrorCode::NotFound, "tache inconnue : " + name);
        def = it->second;
    }
    return state_->submit(std::move(def));
}

Expected<std::string> TaskManager::run(TaskDefinition task) {
    if (task.program.empty()) return make_error(ErrorCode::InvalidArgument, "programme manquant");
    return state_->submit(std::move(task));
}

bool TaskManager::cancel(const std::string& run_id) {
    std::string group;
    {
        std::lock_guard lock(state_->mutex);
        auto r = state_->find_locked(run_id);
        if (!r) return false;
        group = r->group;
    }
    return state_->cancel_where([&](const Run& r) { return r.group == group; });
}

void TaskManager::cancel_owner(const std::string& owner) {
    (void)state_->cancel_where([&](const Run& r) { return r.def.owner == owner; });
}

Json TaskManager::list() const {
    std::lock_guard lock(state_->mutex);
    Json arr = Json::array();
    for (const auto& r : state_->runs) {
        if (r->phase == Run::Phase::Done) continue;
        Json j = r->base(r->phase == Run::Phase::Running ? "running" : "queued");
        j.erase("event");
        j["state"] = r->phase == Run::Phase::Running ? "running" : "queued";
        j["background"] = r->def.background;
        arr.push_back(std::move(j));
    }
    return arr;
}

}  // namespace eu::mods
