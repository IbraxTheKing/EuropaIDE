#include "europa/modsdk/mod.hpp"

#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <stdexcept>
#include <chrono>
#include <thread>
#include <vector>

#include "europa/base/path.hpp"
#include "europa/rpc/stdio.hpp"

namespace eu::modsdk {

struct Mod::Impl {
    std::shared_ptr<rpc::Peer> peer = rpc::stdio_peer();
    Json init = Json::object();
    mutable std::mutex init_mutex;

    std::map<std::string, std::function<Json(const Json&)>> commands;
    std::map<std::string, Mod::ServiceHandler> services;
    std::map<std::string, std::function<void(const Json&, Mod::Reply)>> async_commands;
    std::map<std::string, std::function<void(const Json&)>> notifications;
    std::map<std::string, std::function<Json(const Json&)>> requests;
    std::function<void()> initialized;
    std::function<void(const std::string&)> view_opened;
    std::function<void(const ViewAction&)> view_action;
    std::function<void(const std::filesystem::path&)> did_save;
    std::function<void(const std::filesystem::path&, const std::string&)> did_open;
    std::function<void()> focus;
    std::function<void()> shutdown;
    std::function<void(const Json&)> settings_changed;
    std::function<void(const Json&)> task_event;
    Mod::WillSaveHandler will_save;
    std::map<std::string, std::function<void(const Json&)>> file_watches;  // sous dyn_mutex

    // Mod API 1.1 : commandes dynamiques et abonnements (modifiables apres run()).
    std::mutex dyn_mutex;
    std::map<std::string, std::function<Json(const Json&)>> dynamic_commands;
    std::vector<std::pair<std::string, Mod::EventHandler>> subscriptions;
    bool initialized_done = false;

    std::mutex task_mutex;
    std::condition_variable task_cv;
    std::deque<std::function<void()>> tasks;
    bool quitting = false;
    std::thread worker;

    struct Periodic {
        std::function<int()> interval;
        std::function<void()> task;
    };
    std::vector<Periodic> periodic;
    std::condition_variable tick_cv;  // distinct de task_cv : post() reveille le fil de travail
    std::vector<std::thread> tickers;

    void start_tickers() {
        for (auto& p : periodic) {
            tickers.emplace_back([this, p] {
                int elapsed = 0;
                std::unique_lock lock(task_mutex);
                while (!quitting) {
                    tick_cv.wait_for(lock, std::chrono::seconds(1));
                    if (quitting) break;
                    lock.unlock();
                    int every = 0;
                    try {
                        every = p.interval();
                    } catch (...) {
                    }
                    if (every > 0 && ++elapsed >= every) {
                        elapsed = 0;
                        post(p.task);
                    }
                    lock.lock();
                }
            });
        }
    }

    void post(std::function<void()> task) {
        {
            std::lock_guard lock(task_mutex);
            if (quitting) return;
            tasks.push_back(std::move(task));
        }
        task_cv.notify_one();
    }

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
                std::fprintf(stderr, "erreur : %s\n", e.what());
                std::fflush(stderr);
            }
        }
    }

    void stop_worker() {
        {
            std::lock_guard lock(task_mutex);
            quitting = true;
        }
        task_cv.notify_all();
        tick_cv.notify_all();
        for (auto& t : tickers) {
            if (t.joinable() && t.get_id() != std::this_thread::get_id()) t.join();
        }
        if (worker.joinable() && worker.get_id() != std::this_thread::get_id()) worker.join();
    }
};

Mod::Mod() : impl_(std::make_unique<Impl>()) {}

Mod::~Mod() { impl_->stop_worker(); }

void Mod::command(std::string id, std::function<Json(const Json&)> handler) { impl_->commands[std::move(id)] = std::move(handler); }
void Mod::command_async(std::string id, std::function<void(const Json&, Reply)> handler) {
    impl_->async_commands[std::move(id)] = std::move(handler);
}
void Mod::on_initialized(std::function<void()> h) { impl_->initialized = std::move(h); }
void Mod::on_view_opened(std::function<void(const std::string&)> h) { impl_->view_opened = std::move(h); }
void Mod::on_view_action(std::function<void(const ViewAction&)> h) { impl_->view_action = std::move(h); }
void Mod::on_did_save(std::function<void(const std::filesystem::path&)> h) { impl_->did_save = std::move(h); }
void Mod::on_did_open(std::function<void(const std::filesystem::path&, const std::string&)> h) { impl_->did_open = std::move(h); }
void Mod::on_focus(std::function<void()> h) { impl_->focus = std::move(h); }
void Mod::on_shutdown(std::function<void()> h) { impl_->shutdown = std::move(h); }
void Mod::on_notification(std::string method, std::function<void(const Json&)> h) {
    impl_->notifications[std::move(method)] = std::move(h);
}
void Mod::on_request(std::string method, std::function<Json(const Json&)> h) { impl_->requests[std::move(method)] = std::move(h); }

int Mod::run() {
    Impl& d = *impl_;
    rpc::Peer& p = *d.peer;
    d.worker = std::thread([&d] { d.run_worker(); });
    d.start_tickers();

    p.on_request("initialize", [&d](const Json& params) -> rpc::Result {
        std::lock_guard lock(d.init_mutex);
        d.init = params;
        return Json{{"modApi", "1.2"}};
    });
    p.on_notification("initialized", [&d](const Json&) {
        // Abonnements declares avant run() : envoyes avant on_initialized.
        d.post([&d] {
            std::vector<std::string> patterns;
            {
                std::lock_guard lock(d.dyn_mutex);
                d.initialized_done = true;
                for (const auto& [pattern, h] : d.subscriptions) patterns.push_back(pattern);
            }
            if (!patterns.empty()) (void)d.peer->call("events/subscribe", Json{{"events", patterns}});
        });
        if (d.initialized) d.post(d.initialized);
    });
    p.on_notification("events/notify", [&d](const Json& params) {
        d.post([&d, params] {
            const auto event = params.value("event", std::string());
            const auto source = params.value("source", std::string());
            const Json data = params.value("data", Json());
            std::vector<Mod::EventHandler> handlers;
            {
                std::lock_guard lock(d.dyn_mutex);
                for (const auto& [pattern, h] : d.subscriptions) {
                    const bool match = pattern == "*" || pattern == event ||
                                       (pattern.ends_with(".*") && event.starts_with(std::string_view(pattern).substr(0, pattern.size() - 1)));
                    if (match) handlers.push_back(h);
                }
            }
            for (auto& h : handlers) h(event, source, data);
        });
    });
    p.on_notification("tasks/didChange", [&d](const Json& params) {
        if (d.task_event) d.post([&d, params] { d.task_event(params); });
    });
    p.on_notification("fs/didChange", [&d](const Json& params) {
        std::function<void(const Json&)> h;
        {
            std::lock_guard lock(d.dyn_mutex);
            if (auto it = d.file_watches.find(params.value("id", std::string())); it != d.file_watches.end()) h = it->second;
        }
        if (h) d.post([h, changes = params.value("changes", Json::array())] { h(changes); });
    });
    if (d.will_save) {
        p.on_request_async("documents/willSave", [&d](const Json& params, rpc::Responder respond) {
            d.post([&d, params, respond] {
                try {
                    Json edits = d.will_save(path_from_utf8(params.value("path", std::string())), params.value("language", std::string()),
                                             params.value("text", std::string()));
                    respond(edits.is_array() ? std::move(edits) : Json::array());
                } catch (const std::exception& e) {
                    respond(std::unexpected(rpc::ResponseError{rpc::codes::InternalError, e.what(), nullptr}));
                }
            });
        });
    }
    p.on_notification("settings/didChange", [&d](const Json& params) {
        {
            std::lock_guard lock(d.init_mutex);
            d.init["settings"] = params.value("settings", Json::object());
        }
        if (d.settings_changed) d.post([&d, s = params.value("settings", Json::object())] { d.settings_changed(s); });
    });
    p.on_request_async("command/execute", [&d](const Json& params, rpc::Responder respond) {
        const auto id = params.value("command", std::string());
        if (auto a = d.async_commands.find(id); a != d.async_commands.end()) {
            try {
                a->second(params.value("args", Json::array()), [respond](Json result, std::string error) {
                    if (error.empty()) respond(std::move(result));
                    else respond(std::unexpected(rpc::ResponseError{rpc::codes::InternalError, std::move(error), nullptr}));
                });
            } catch (const std::exception& e) {
                respond(std::unexpected(rpc::ResponseError{rpc::codes::InternalError, e.what(), nullptr}));
            }
            return;
        }
        std::function<Json(const Json&)> handler;
        if (auto it = d.commands.find(id); it != d.commands.end()) {
            handler = it->second;
        } else {
            std::lock_guard lock(d.dyn_mutex);
            if (auto dyn = d.dynamic_commands.find(id); dyn != d.dynamic_commands.end()) handler = dyn->second;
        }
        if (!handler) {
            respond(std::unexpected(rpc::ResponseError{rpc::codes::MethodNotFound, "commande inconnue : " + id, nullptr}));
            return;
        }
        d.post([handler, args = params.value("args", Json::array()), respond] {
            try {
                respond(handler(args));
            } catch (const rpc::RpcException& e) {
                respond(std::unexpected(e.error));
            } catch (const std::exception& e) {
                respond(std::unexpected(rpc::ResponseError{rpc::codes::InternalError, e.what(), nullptr}));
            }
        });
    });
    p.on_notification("view/opened", [&d](const Json& params) {
        if (d.view_opened) d.post([&d, v = params.value("view", std::string())] { d.view_opened(v); });
    });
    p.on_notification("view/action", [&d](const Json& params) {
        if (!d.view_action) return;
        ViewAction a{params.value("view", std::string()), params.value("item", std::string()),
                     params.value("action", std::string()), params.value("value", std::string())};
        d.post([&d, a] { d.view_action(a); });
    });
    p.on_notification("workspace/didSave", [&d](const Json& params) {
        if (d.did_save) d.post([&d, path = path_from_utf8(params.value("path", std::string()))] { d.did_save(path); });
    });
    p.on_notification("workspace/didOpen", [&d](const Json& params) {
        if (d.did_open) {
            d.post([&d, path = path_from_utf8(params.value("path", std::string())), lang = params.value("language", std::string())] {
                d.did_open(path, lang);
            });
        }
    });
    p.on_notification("window/focus", [&d](const Json&) {
        if (d.focus) d.post(d.focus);
    });
    for (auto& [method, handler] : d.requests) {
        p.on_request_async(method, [&d, h = handler](const Json& params, rpc::Responder respond) {
            d.post([h, params, respond] {
                try {
                    respond(h(params));
                } catch (const rpc::RpcException& e) {
                    respond(std::unexpected(e.error));
                } catch (const std::exception& e) {
                    respond(std::unexpected(rpc::ResponseError{rpc::codes::InternalError, e.what(), nullptr}));
                }
            });
        });
    }
    for (auto& [method, handler] : d.notifications) {
        p.on_notification(method, [&d, h = handler](const Json& params) { d.post([h, params] { h(params); }); });
    }
    p.on_request_async("shutdown", [&d](const Json&, rpc::Responder respond) {
        d.post([&d, respond] {
            if (d.shutdown) d.shutdown();
            respond(Json());
        });
    });
    p.on_notification("exit", [&d](const Json&) {
        d.stop_worker();
        std::fflush(stdout);
        std::_Exit(0);
    });

    const int code = rpc::run_stdio(p);
    d.stop_worker();
    return code;
}

const Json& Mod::init() const { return impl_->init; }

std::filesystem::path Mod::workspace() const {
    std::lock_guard lock(impl_->init_mutex);
    return path_from_utf8(impl_->init.value("workspace", Json::object()).value("root", std::string()));
}

std::filesystem::path Mod::mod_dir() const {
    std::lock_guard lock(impl_->init_mutex);
    return path_from_utf8(impl_->init.value("mod", Json::object()).value("dir", std::string()));
}

Json Mod::settings() const {
    std::lock_guard lock(impl_->init_mutex);
    return impl_->init.value("settings", Json::object());
}

std::string Mod::setting(std::string_view key, std::string fallback) const {
    const Json s = settings();
    auto it = s.find(key);
    if (it == s.end()) return fallback;
    if (it->is_string()) return it->get<std::string>();
    return it->dump();
}

void Mod::set_view(std::string_view view, Json values) {
    impl_->peer->notify("view/set", Json{{"view", view}, {"values", std::move(values)}});
}

void Mod::update_view(std::string_view view, Json content) {
    content["view"] = view;
    impl_->peer->notify("view/update", std::move(content));
}

void Mod::set_status(Json item) { impl_->peer->notify("status/set", std::move(item)); }

void Mod::output(std::string_view text) { impl_->peer->notify("output/append", Json{{"text", text}}); }

void Mod::show_message(std::string_view level, std::string_view text) {
    impl_->peer->notify("window/showMessage", Json{{"level", level}, {"text", text}});
}

void Mod::open_file(const std::filesystem::path& path, int line) {
    impl_->peer->notify("editor/open", Json{{"path", path_to_utf8(path)}, {"line", line}});
}

void Mod::progress(std::string_view id, std::string_view title, bool done) {
    impl_->peer->notify("progress/report", Json{{"id", id}, {"title", title}, {"done", done}});
}

void Mod::log(std::string_view text) {
    std::fwrite(text.data(), 1, text.size(), stderr);
    std::fputc('\n', stderr);
    std::fflush(stderr);
}

void Mod::post(std::function<void()> task) { impl_->post(std::move(task)); }

Json Mod::request(std::string_view method, Json params) {
    auto r = impl_->peer->call(method, std::move(params));
    if (!r) throw std::runtime_error(std::string(method) + " : " + r.error().message);
    return *r;
}

void Mod::register_language_server(Json server) { request("languageServers/register", std::move(server)); }

Json Mod::lsp_request(std::string_view server, std::string_view method, Json params) {
    // Un serveur peut d'abord importer le projet (Maven, Gradle) : delai long.
    auto r = impl_->peer->call("languageServers/request", Json{{"server", server}, {"method", method}, {"params", std::move(params)}},
                               std::chrono::minutes(5));
    if (!r) throw std::runtime_error(std::string(method) + " : " + r.error().message);
    return *r;
}

bool Mod::host_supports(std::string_view capability) const {
    std::lock_guard lock(impl_->init_mutex);
    const Json caps = impl_->init.value("host", Json::object()).value("capabilities", Json::array());
    for (const auto& c : caps) {
        if (c.is_string() && c.get<std::string>() == capability) return true;
    }
    return false;
}

Json Mod::execute_command(std::string_view id, Json args) {
    return request("commands/execute", Json{{"command", id}, {"args", std::move(args)}});
}

void Mod::register_command(Json meta, std::function<Json(const Json&)> handler) {
    const std::string id = meta.value("id", std::string());
    {
        std::lock_guard lock(impl_->dyn_mutex);
        impl_->dynamic_commands[id] = std::move(handler);
    }
    try {
        request("commands/register", std::move(meta));
    } catch (...) {
        std::lock_guard lock(impl_->dyn_mutex);
        impl_->dynamic_commands.erase(id);
        throw;
    }
}

void Mod::unregister_command(std::string_view id) {
    request("commands/unregister", Json{{"id", id}});
    std::lock_guard lock(impl_->dyn_mutex);
    impl_->dynamic_commands.erase(std::string(id));
}

void Mod::set_context(std::string_view key, Json value) {
    impl_->peer->notify("context/set", Json{{"key", key}, {"value", std::move(value)}});
}

void Mod::subscribe(std::string pattern, EventHandler handler) {
    bool send = false;
    {
        std::lock_guard lock(impl_->dyn_mutex);
        impl_->subscriptions.emplace_back(pattern, std::move(handler));
        send = impl_->initialized_done;
    }
    if (send) request("events/subscribe", Json{{"events", {pattern}}});
}

void Mod::publish(std::string_view event, Json data) {
    impl_->peer->notify("events/publish", Json{{"event", event}, {"data", std::move(data)}});
}

Json Mod::update_setting(std::string_view key, Json value, std::string_view target) {
    Json r = request("settings/update", Json{{"key", key}, {"value", std::move(value)}, {"target", target}});
    if (r.contains("settings")) {
        std::lock_guard lock(impl_->init_mutex);
        impl_->init["settings"] = r["settings"];
    }
    return r.value("settings", Json::object());
}

void Mod::on_settings_changed(std::function<void(const Json&)> handler) { impl_->settings_changed = std::move(handler); }

Json Mod::run_task(Json task) {
    task["wait"] = true;
    auto r = impl_->peer->call("tasks/run", std::move(task), std::chrono::hours(24));
    if (!r) throw std::runtime_error("tasks/run : " + r.error().message);
    return *r;
}

std::string Mod::start_task(Json task) {
    task.erase("wait");
    return request("tasks/run", std::move(task)).value("runId", std::string());
}

bool Mod::cancel_task(std::string_view run_id) { return request("tasks/cancel", Json{{"runId", run_id}}).get<bool>(); }

void Mod::define_task(Json task) { request("tasks/define", std::move(task)); }

void Mod::define_problem_matcher(Json matcher) { request("tasks/defineMatcher", std::move(matcher)); }

void Mod::on_task(std::function<void(const Json&)> handler) { impl_->task_event = std::move(handler); }

Json Mod::detect_tool(Json query) { return request("tools/detect", std::move(query)); }

std::string Mod::read_file(const std::filesystem::path& path) {
    return request("fs/read", Json{{"path", path_to_utf8(path)}}).value("text", std::string());
}

void Mod::write_file(const std::filesystem::path& path, std::string_view text) {
    request("fs/write", Json{{"path", path_to_utf8(path)}, {"text", text}});
}

Json Mod::stat(const std::filesystem::path& path) { return request("fs/stat", Json{{"path", path_to_utf8(path)}}); }

Json Mod::list_dir(const std::filesystem::path& path) { return request("fs/list", Json{{"path", path_to_utf8(path)}}); }

void Mod::make_dir(const std::filesystem::path& path) { request("fs/mkdir", Json{{"path", path_to_utf8(path)}}); }

void Mod::remove_path(const std::filesystem::path& path, bool recursive) {
    request("fs/delete", Json{{"path", path_to_utf8(path)}, {"recursive", recursive}});
}

void Mod::rename_path(const std::filesystem::path& from, const std::filesystem::path& to) {
    request("fs/rename", Json{{"path", path_to_utf8(from)}, {"to", path_to_utf8(to)}});
}

void Mod::watch_files(std::string id, std::vector<std::string> patterns, std::function<void(const Json&)> handler) {
    {
        std::lock_guard lock(impl_->dyn_mutex);
        impl_->file_watches[id] = std::move(handler);
    }
    request("fs/watch", Json{{"id", id}, {"patterns", std::move(patterns)}});
}

void Mod::unwatch_files(std::string_view id) {
    request("fs/unwatch", Json{{"id", id}});
    std::lock_guard lock(impl_->dyn_mutex);
    impl_->file_watches.erase(std::string(id));
}

Json Mod::document_type(const std::filesystem::path& path) { return request("documents/typeOf", Json{{"path", path_to_utf8(path)}}); }

Json Mod::open_documents() { return request("documents/list", Json::object()); }

Json Mod::document(const std::filesystem::path& path) { return request("documents/get", Json{{"path", path_to_utf8(path)}}); }

void Mod::apply_edit(Json workspace_edit, std::string_view label) {
    request("documents/applyEdit", Json{{"edit", std::move(workspace_edit)}, {"label", label}});
}

namespace {
// Requete a l'hote sur un fil a soi, reponse postee sur le fil de travail.
void ask_host(Mod& mod, const std::shared_ptr<rpc::Peer>& peer, std::string method, Json params, std::function<void(const Json&)> then) {
    std::thread([&mod, peer, method = std::move(method), params = std::move(params), then = std::move(then)]() mutable {
        auto r = peer->call(method, std::move(params));
        Json result = r ? *r : Json();
        mod.post([then = std::move(then), result = std::move(result)] { then(result); });
    }).detach();
}
}  // namespace

void Mod::show_quick_pick(Json params, std::function<void(const Json&)> then) {
    ask_host(*this, impl_->peer, "window/showQuickPick", std::move(params), std::move(then));
}

void Mod::show_input_box(Json params, std::function<void(const Json&)> then) {
    ask_host(*this, impl_->peer, "window/showInputBox", std::move(params), std::move(then));
}

void Mod::show_open_dialog(Json params, std::function<void(const Json&)> then) {
    ask_host(*this, impl_->peer, "window/showOpenDialog", std::move(params), std::move(then));
}

void Mod::open_view(std::string_view view, std::string_view title) {
    Json p{{"view", view}};
    if (!title.empty()) p["title"] = title;
    impl_->peer->notify("view/open", std::move(p));
}

void Mod::open_folder(const std::filesystem::path& folder, const std::filesystem::path& file) {
    Json p{{"path", path_to_utf8(folder)}};
    if (!file.empty()) p["file"] = path_to_utf8(file);
    impl_->peer->notify("workspace/openFolder", std::move(p));
}

void Mod::on_will_rename(std::function<Json(const Json&)> handler) {
    on_request("files/willRename", [handler = std::move(handler)](const Json& params) { return handler(params.value("files", Json::array())); });
}

void Mod::provide_service(std::string service, ServiceHandler handler) {
    const bool first = impl_->services.empty();
    impl_->services[std::move(service)] = std::move(handler);
    if (!first) return;
    on_request("services/handle", [this](const Json& params) -> Json {
        const std::string name = params.value("service", std::string());
        auto it = impl_->services.find(name);
        if (it == impl_->services.end()) throw std::runtime_error("service inconnu : " + name);
        return it->second(params.value("method", std::string()), params.value("params", Json()), params.value("caller", std::string()));
    });
}

Json Mod::call_service(std::string_view service, std::string_view method, Json params, std::string_view version) {
    return request("services/call", Json{{"service", service}, {"method", method}, {"params", std::move(params)}, {"version", version}});
}

void Mod::call_service_async(std::string service, std::string method, Json params, std::function<void(Json, std::string)> then,
                             std::string version) {
    auto peer = impl_->peer;
    std::thread([this, peer, p = Json{{"service", service}, {"method", method}, {"params", std::move(params)}, {"version", version}},
                 then = std::move(then)]() mutable {
        auto r = peer->call("services/call", std::move(p), std::chrono::minutes(5));
        Json result = r ? *r : Json();
        std::string error = r ? std::string() : r.error().message;
        post([then = std::move(then), result = std::move(result), error = std::move(error)]() mutable { then(std::move(result), std::move(error)); });
    }).detach();
}

Json Mod::list_services() { return request("services/list", Json::object()); }

void Mod::on_will_save(WillSaveHandler handler) { impl_->will_save = std::move(handler); }

void Mod::register_save_participant(std::vector<std::string> languages, std::vector<std::string> patterns) {
    request("documents/registerSaveParticipant", Json{{"languages", std::move(languages)}, {"patterns", std::move(patterns)}});
}

void Mod::every(std::function<int()> interval_seconds, std::function<void()> task) {
    impl_->periodic.push_back({std::move(interval_seconds), std::move(task)});
}

std::string file_uri(const std::filesystem::path& path) {
    std::string p = path_to_utf8(path);
    for (auto& c : p) {
        if (c == '\\') c = '/';
    }
    if (!p.starts_with("/")) p = "/" + p;  // C:/… sous Windows
    std::string out = "file://";
    static const char* hex = "0123456789ABCDEF";
    for (unsigned char c : p) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                           std::string_view("/-._~:").find(static_cast<char>(c)) != std::string_view::npos;
        if (plain) {
            out.push_back(static_cast<char>(c));
        } else {
            out += '%';
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 15]);
        }
    }
    return out;
}

}  // namespace eu::modsdk
