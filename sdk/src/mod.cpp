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
        return Json{{"modApi", "1.0"}};
    });
    p.on_notification("initialized", [&d](const Json&) {
        if (d.initialized) d.post(d.initialized);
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
        auto it = d.commands.find(id);
        if (it == d.commands.end()) {
            respond(std::unexpected(rpc::ResponseError{rpc::codes::MethodNotFound, "commande inconnue : " + id, nullptr}));
            return;
        }
        d.post([handler = it->second, args = params.value("args", Json::array()), respond] {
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

void Mod::every(std::function<int()> interval_seconds, std::function<void()> task) {
    impl_->periodic.push_back({std::move(interval_seconds), std::move(task)});
}

}  // namespace eu::modsdk
