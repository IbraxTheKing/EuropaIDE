#include "dap_session.hpp"

#include <chrono>

#include "europa/base/log.hpp"
#include "europa/rpc/framing.hpp"

namespace eu::mods {

Expected<std::shared_ptr<DapSession>> DapSession::start(const process::Spec& spec, Callbacks callbacks) {
    auto child = process::Child::spawn(spec);
    if (!child) return std::unexpected(child.error());
    std::shared_ptr<DapSession> s(new DapSession(std::move(*child)));
    DapSession* raw = s.get();
    auto on_stderr = callbacks.on_stderr;
    s->err_thread_ = std::thread([raw, on_stderr] {
        std::string pending;
        char buf[4096];
        while (const auto n = raw->child_->read_stderr(buf, sizeof buf)) {
            pending.append(buf, n);
            std::size_t eol;
            while ((eol = pending.find('\n')) != std::string::npos) {
                std::string line = pending.substr(0, eol);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                pending.erase(0, eol + 1);
                if (on_stderr) on_stderr(line);
            }
        }
        if (!pending.empty() && on_stderr) on_stderr(pending);
    });
    s->out_thread_ = std::thread([raw, callbacks] {
        rpc::FrameReader reader;
        char buf[16384];
        while (const auto n = raw->child_->read_stdout(buf, sizeof buf)) {
            reader.feed(std::string_view(buf, n));
            while (auto message = reader.next()) raw->receive(*message, callbacks);
            if (reader.corrupted()) {
                raw->child_->kill();
                break;
            }
        }
        const int code = raw->child_->wait();
        raw->exited_ = true;
        std::map<int, ResponseCallback> pending;
        {
            std::lock_guard lock(raw->mutex_);
            pending.swap(raw->pending_);
        }
        for (auto& [seq, cb] : pending) {
            if (cb) cb(false, Json::object(), "l'adaptateur de debogage s'est arrete");
        }
        if (callbacks.on_exit) callbacks.on_exit(code);
    });
    return s;
}

DapSession::~DapSession() {
    stop(0);
    if (out_thread_.joinable()) {
        if (out_thread_.get_id() == std::this_thread::get_id()) {
            out_thread_.detach();
        } else {
            out_thread_.join();
        }
    }
    if (err_thread_.joinable()) err_thread_.join();
}

void DapSession::receive(const std::string& message, const Callbacks& callbacks) {
    Json m;
    try {
        m = Json::parse(message);
    } catch (const std::exception& e) {
        log::warning("dap", std::string("message illisible : ") + e.what());
        return;
    }
    const std::string type = m.value("type", std::string());
    if (type == "response") {
        ResponseCallback cb;
        {
            std::lock_guard lock(mutex_);
            auto it = pending_.find(m.value("request_seq", 0));
            if (it == pending_.end()) return;
            cb = std::move(it->second);
            pending_.erase(it);
        }
        if (cb) cb(m.value("success", false), m.value("body", Json::object()), m.value("message", std::string()));
    } else if (type == "event") {
        if (callbacks.on_event) callbacks.on_event(m.value("event", std::string()), m.value("body", Json::object()));
    } else if (type == "request") {
        const std::string command = m.value("command", std::string());
        Json response{{"type", "response"}, {"request_seq", m.value("seq", 0)}, {"command", command}};
        try {
            if (!callbacks.on_reverse_request) throw std::runtime_error("requete non prise en charge : " + command);
            response["body"] = callbacks.on_reverse_request(command, m.value("arguments", Json::object()));
            response["success"] = true;
        } catch (const std::exception& e) {
            response["success"] = false;
            response["message"] = e.what();
        }
        send(std::move(response));
    }
}

void DapSession::send(Json message) {
    std::lock_guard lock(write_mutex_);
    {
        std::lock_guard l(mutex_);
        message["seq"] = next_seq_++;
    }
    (void)child_->write(rpc::frame(message.dump()));
}

void DapSession::request(const std::string& command, Json arguments, ResponseCallback callback) {
    if (exited_) {
        if (callback) callback(false, Json::object(), "l'adaptateur de debogage est arrete");
        return;
    }
    std::lock_guard lock(write_mutex_);
    int seq;
    {
        std::lock_guard l(mutex_);
        seq = next_seq_++;
        pending_[seq] = std::move(callback);
    }
    Json m{{"seq", seq}, {"type", "request"}, {"command", command}};
    if (!arguments.is_null()) m["arguments"] = std::move(arguments);
    (void)child_->write(rpc::frame(m.dump()));
}

void DapSession::stop(int grace_ms) {
    child_->close_stdin();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(grace_ms);
    while (!child_->try_wait()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            child_->kill();
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

}  // namespace eu::mods
