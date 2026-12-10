#pragma once

// Connexion JSON-RPC avec un processus enfant, sur ses stdin/stdout
// (Mods, serveurs de langage, adaptateurs de debogage).
//
// Deux threads lisent stdout (messages) et stderr (lignes de journal). A la
// fin du processus, les requetes en attente echouent (ConnectionClosed) et
// on_exit est appele avec le code de sortie, depuis le thread lecteur.

#include <functional>
#include <memory>
#include <string>
#include <thread>

#include "europa/base/error.hpp"
#include "europa/process/process.hpp"
#include "europa/rpc/peer.hpp"

namespace eu::rpc {

class ChildConnection {
public:
    struct Callbacks {
        // Une ligne ecrite sur stderr (sans fin de ligne).
        std::function<void(std::string_view line)> on_stderr;
        // Le processus est termine (code de sortie).
        std::function<void(int exit_code)> on_exit;
    };

    // Lance le processus. Les gestionnaires se declarent sur peer() avant
    // start() pour ne manquer aucun message.
    [[nodiscard]] static Expected<std::unique_ptr<ChildConnection>> spawn(const process::Spec& spec);

    ChildConnection(const ChildConnection&) = delete;
    ChildConnection& operator=(const ChildConnection&) = delete;
    // Arrete le processus (s'il tourne encore) et attend les threads.
    ~ChildConnection();

    [[nodiscard]] Peer& peer() { return *peer_; }
    [[nodiscard]] std::shared_ptr<Peer> shared_peer() { return peer_; }
    [[nodiscard]] long pid() const;

    // Demarre la lecture ; a appeler une fois.
    void start(Callbacks callbacks);

    // Ferme stdin, attend la fin du processus jusqu'a `grace`, puis le tue.
    void stop(std::chrono::milliseconds grace = std::chrono::milliseconds(2000));

private:
    explicit ChildConnection(std::unique_ptr<process::Child> child);

    std::unique_ptr<process::Child> child_;
    std::shared_ptr<Peer> peer_;
    std::thread out_thread_;
    std::thread err_thread_;
};

}  // namespace eu::rpc
