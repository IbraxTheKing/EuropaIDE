#include "europa/rpc/peer.hpp"

#include <condition_variable>
#include <optional>
#include <vector>

namespace eu::rpc {

struct Responder::State {
    std::weak_ptr<Peer> peer;
    Json id;
    std::mutex mutex;
    bool done = false;

    ~State() {
        if (!done) {
            if (auto p = peer.lock()) p->send_response(id, std::unexpected(ResponseError{codes::InternalError, "requete sans reponse", nullptr}));
        }
    }
};

void Responder::operator()(Result result) const {
    if (!state_) return;
    {
        std::lock_guard lock(state_->mutex);
        if (state_->done) return;
        state_->done = true;
    }
    if (auto p = state_->peer.lock()) p->send_response(state_->id, result);
}

std::shared_ptr<Peer> Peer::create(Writer writer) { return std::shared_ptr<Peer>(new Peer(std::move(writer))); }

Peer::Peer(Writer writer) : writer_(std::move(writer)) {}

void Peer::on_request(std::string method, RequestHandler handler) {
    on_request_async(std::move(method), [h = std::move(handler)](const Json& params, Responder respond) {
        respond(h(params));
    });
}

void Peer::on_request_async(std::string method, AsyncRequestHandler handler) {
    std::lock_guard lock(mutex_);
    requests_[std::move(method)] = std::move(handler);
}

void Peer::on_notification(std::string method, NotificationHandler handler) {
    std::lock_guard lock(mutex_);
    notifications_[std::move(method)] = std::move(handler);
}

void Peer::on_other_notification(std::function<void(std::string_view, const Json&)> handler) {
    std::lock_guard lock(mutex_);
    other_ = std::move(handler);
}

bool Peer::send(const Json& message) {
    const std::string text = message.dump(-1, ' ', false, Json::error_handler_t::replace);
    if (auto t = tap()) (*t)(true, text);
    std::lock_guard lock(write_mutex_);
    return writer_(text);
}

void Peer::set_strict_params(bool strict) {
    std::lock_guard lock(mutex_);
    strict_params_ = strict;
}

void Peer::set_tap(Tap t) {
    std::lock_guard lock(mutex_);
    tap_ = t ? std::make_shared<const Tap>(std::move(t)) : nullptr;
}

std::shared_ptr<const Peer::Tap> Peer::tap() const {
    std::lock_guard lock(mutex_);
    return tap_;
}

std::int64_t Peer::request(std::string_view method, Json params, ResponseCallback callback) {
    std::int64_t id = 0;
    {
        std::lock_guard lock(mutex_);
        if (closed_) {
            if (callback) callback(std::unexpected(ResponseError{codes::ConnectionClosed, "connexion fermee", nullptr}));
            return 0;
        }
        id = next_id_++;
        pending_[id] = std::move(callback);
    }
    Json msg{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}};
    if (!params.is_null()) msg["params"] = std::move(params);
    if (!send(msg)) {
        ResponseCallback cb;
        {
            std::lock_guard lock(mutex_);
            auto it = pending_.find(id);
            if (it != pending_.end()) {
                cb = std::move(it->second);
                pending_.erase(it);
            }
        }
        if (cb) cb(std::unexpected(ResponseError{codes::ConnectionClosed, "envoi impossible", nullptr}));
    }
    return id;
}

Result Peer::call(std::string_view method, Json params, std::chrono::milliseconds timeout) {
    struct Waiter {
        std::mutex m;
        std::condition_variable cv;
        std::optional<Result> result;
    };
    auto w = std::make_shared<Waiter>();
    request(method, std::move(params), [w](Result r) {
        std::lock_guard lock(w->m);
        w->result = std::move(r);
        w->cv.notify_all();
    });
    std::unique_lock lock(w->m);
    if (!w->cv.wait_for(lock, timeout, [&] { return w->result.has_value(); })) {
        return std::unexpected(ResponseError{codes::Timeout, "delai depasse : " + std::string(method), nullptr});
    }
    return std::move(*w->result);
}

void Peer::notify(std::string_view method, Json params) {
    {
        std::lock_guard lock(mutex_);
        if (closed_) return;
    }
    Json msg{{"jsonrpc", "2.0"}, {"method", method}};
    if (!params.is_null()) msg["params"] = std::move(params);
    send(msg);
}

void Peer::send_response(const Json& id, const Result& result) {
    {
        std::lock_guard lock(mutex_);
        if (closed_) return;
    }
    Json msg{{"jsonrpc", "2.0"}, {"id", id}};
    if (result) {
        msg["result"] = *result;
    } else {
        Json err{{"code", result.error().code}, {"message", result.error().message}};
        if (!result.error().data.is_null()) err["data"] = result.error().data;
        msg["error"] = std::move(err);
    }
    send(msg);
}

void Peer::receive(std::string_view message) {
    if (auto t = tap()) (*t)(false, message);
    Json parsed = Json::parse(message, nullptr, false);
    if (parsed.is_discarded()) {
        send(Json{{"jsonrpc", "2.0"}, {"id", nullptr}, {"error", {{"code", codes::ParseError}, {"message", "JSON invalide"}}}});
        return;
    }
    if (parsed.is_array()) {
        for (const auto& m : parsed) dispatch(m);
    } else {
        dispatch(parsed);
    }
}

void Peer::dispatch(const Json& message) {
    if (!message.is_object()) return;
    const auto method_it = message.find("method");
    const auto id_it = message.find("id");
    const Json empty = Json::object();
    const auto params_it = message.find("params");
    const Json& params = params_it != message.end() ? *params_it : empty;

    if (method_it != message.end() && method_it->is_string()) {
        const std::string method = method_it->get<std::string>();
        bool strict = false;
        {
            std::lock_guard lock(mutex_);
            strict = strict_params_;
        }
        const bool params_ok = !strict || params.is_object();
        if (id_it != message.end()) {
            // Requete.
            if (!id_it->is_string() && !id_it->is_number_integer() && !id_it->is_null()) {
                send_response(nullptr, std::unexpected(ResponseError{codes::InvalidRequest, "identifiant de requete invalide", nullptr}));
                return;
            }
            AsyncRequestHandler handler;
            {
                std::lock_guard lock(mutex_);
                auto it = requests_.find(method);
                if (it != requests_.end()) handler = it->second;
            }
            if (!params_ok) {
                send_response(*id_it, std::unexpected(ResponseError{codes::InvalidParams, "params doit etre un objet : " + method, nullptr}));
                return;
            }
            if (!handler) {
                send_response(*id_it, std::unexpected(ResponseError{codes::MethodNotFound, "methode inconnue : " + method, nullptr}));
                return;
            }
            Responder r;
            r.state_ = std::make_shared<Responder::State>();
            r.state_->peer = weak_from_this();
            r.state_->id = *id_it;
            try {
                handler(params, r);
            } catch (const RpcException& e) {
                r(std::unexpected(e.error));
            } catch (const Json::exception& e) {
                // Champ manquant ou du mauvais type dans params.
                r(std::unexpected(ResponseError{codes::InvalidParams, std::string("params invalides : ") + e.what(), nullptr}));
            } catch (const std::exception& e) {
                r(std::unexpected(ResponseError{codes::InternalError, e.what(), nullptr}));
            }
            return;
        }
        // Notification.
        if (!params_ok) return;
        NotificationHandler handler;
        std::function<void(std::string_view, const Json&)> other;
        {
            std::lock_guard lock(mutex_);
            auto it = notifications_.find(method);
            if (it != notifications_.end()) handler = it->second;
            other = other_;
        }
        try {
            if (handler) {
                handler(params);
            } else if (other && !method.starts_with("$/")) {
                other(method, params);
            }
        } catch (...) {
            // Une notification n'a pas de reponse : l'erreur est ignoree.
        }
        return;
    }

    // Reponse.
    if (id_it == message.end() || !id_it->is_number_integer()) return;
    ResponseCallback cb;
    {
        std::lock_guard lock(mutex_);
        auto it = pending_.find(id_it->get<std::int64_t>());
        if (it == pending_.end()) return;
        cb = std::move(it->second);
        pending_.erase(it);
    }
    if (!cb) return;
    if (auto err = message.find("error"); err != message.end() && err->is_object()) {
        ResponseError e;
        e.code = err->value("code", codes::InternalError);
        e.message = err->value("message", std::string());
        if (auto d = err->find("data"); d != err->end()) e.data = *d;
        cb(std::unexpected(std::move(e)));
    } else {
        auto res = message.find("result");
        cb(res != message.end() ? *res : Json());
    }
}

void Peer::close(std::string reason) {
    std::unordered_map<std::int64_t, ResponseCallback> pending;
    {
        std::lock_guard lock(mutex_);
        if (closed_) return;
        closed_ = true;
        pending.swap(pending_);
    }
    for (auto& [id, cb] : pending) {
        if (cb) cb(std::unexpected(ResponseError{codes::ConnectionClosed, reason, nullptr}));
    }
}

bool Peer::closed() const {
    std::lock_guard lock(mutex_);
    return closed_;
}

}  // namespace eu::rpc
