#include "europa/rpc/child_connection.hpp"

#include <chrono>

#include "europa/rpc/framing.hpp"

namespace eu::rpc {

Expected<std::unique_ptr<ChildConnection>> ChildConnection::spawn(const process::Spec& spec) {
    auto child = process::Child::spawn(spec);
    if (!child) return std::unexpected(child.error());
    return std::unique_ptr<ChildConnection>(new ChildConnection(std::move(*child)));
}

ChildConnection::ChildConnection(std::unique_ptr<process::Child> child) : child_(std::move(child)) {
    process::Child* c = child_.get();
    peer_ = Peer::create([c](std::string_view message) { return c->write(frame(message)).has_value(); });
}

ChildConnection::~ChildConnection() {
    stop(std::chrono::milliseconds(0));
    if (out_thread_.joinable()) out_thread_.join();
    if (err_thread_.joinable()) err_thread_.join();
}

long ChildConnection::pid() const { return child_->pid(); }

void ChildConnection::start(Callbacks callbacks) {
    auto on_stderr = callbacks.on_stderr;
    err_thread_ = std::thread([this, on_stderr] {
        std::string pending;
        char buf[4096];
        while (const auto n = child_->read_stderr(buf, sizeof buf)) {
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
    auto on_exit = callbacks.on_exit;
    out_thread_ = std::thread([this, on_exit] {
        FrameReader reader;
        char buf[16384];
        while (const auto n = child_->read_stdout(buf, sizeof buf)) {
            reader.feed(std::string_view(buf, n));
            while (auto message = reader.next()) peer_->receive(*message);
            if (reader.corrupted()) {
                child_->kill();
                break;
            }
        }
        peer_->close("le processus s'est arrete");
        const int code = child_->wait();
        if (on_exit) on_exit(code);
    });
}

void ChildConnection::stop(std::chrono::milliseconds grace) {
    child_->close_stdin();
    const auto deadline = std::chrono::steady_clock::now() + grace;
    while (!child_->try_wait()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            child_->kill();
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    peer_->close("connexion arretee");
}

}  // namespace eu::rpc
