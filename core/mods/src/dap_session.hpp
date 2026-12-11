#pragma once

// Session avec un adaptateur de debogage (Debug Adapter Protocol), lance
// comme processus enfant et joint par stdin/stdout. Meme cadrage que LSP
// (Content-Length), mais messages DAP : {seq, type: request|response|event}.
// Usage interne de l'hote des Mods.

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "europa/base/error.hpp"
#include "europa/base/json.hpp"
#include "europa/process/process.hpp"

namespace eu::mods {

class DapSession : public std::enable_shared_from_this<DapSession> {
public:
    struct Callbacks {
        // Evenement de l'adaptateur (stopped, output, terminated…).
        std::function<void(const std::string& event, const Json& body)> on_event;
        // Requete inverse de l'adaptateur (runInTerminal, startDebugging) :
        // renvoie le corps de la reponse, ou leve une exception pour refuser.
        std::function<Json(const std::string& command, const Json& arguments)> on_reverse_request;
        std::function<void(std::string_view line)> on_stderr;
        std::function<void(int code)> on_exit;
    };
    // Reponse : succes, corps, message d'erreur.
    using ResponseCallback = std::function<void(bool ok, const Json& body, const std::string& message)>;

    static Expected<std::shared_ptr<DapSession>> start(const process::Spec& spec, Callbacks callbacks);
    ~DapSession();

    void request(const std::string& command, Json arguments, ResponseCallback callback = {});
    // Ferme stdin puis tue l'adaptateur apres `grace` ms.
    void stop(int grace_ms = 1500);
    [[nodiscard]] bool running() const { return !exited_; }

private:
    explicit DapSession(std::unique_ptr<process::Child> child) : child_(std::move(child)) {}
    void receive(const std::string& message, const Callbacks& callbacks);
    void send(Json message);

    std::unique_ptr<process::Child> child_;
    std::mutex mutex_;
    std::mutex write_mutex_;
    int next_seq_ = 1;
    std::map<int, ResponseCallback> pending_;
    std::thread out_thread_;
    std::thread err_thread_;
    std::atomic<bool> exited_{false};
};

}  // namespace eu::mods
