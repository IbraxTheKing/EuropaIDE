#pragma once

// Extremite JSON-RPC 2.0 symetrique : envoie et recoit requetes, reponses et
// notifications. Independante du transport : le message a envoyer passe par
// un Writer, les messages recus arrivent par receive().
//
// Utilisee par l'hote des Mods, le SDK des Mods et le client LSP. Les
// gestionnaires et les rappels de reponse sont appeles sur le thread qui
// appelle receive() (le thread lecteur du transport).

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

#include "europa/base/json.hpp"

namespace eu::rpc {

namespace codes {
inline constexpr int ParseError = -32700;
inline constexpr int InvalidRequest = -32600;
inline constexpr int MethodNotFound = -32601;
inline constexpr int InvalidParams = -32602;
inline constexpr int InternalError = -32603;
// Connexion fermee avant la reponse, ou delai depasse (plage serveur).
inline constexpr int ConnectionClosed = -32099;
inline constexpr int Timeout = -32098;
// LSP
inline constexpr int RequestCancelled = -32800;
}  // namespace codes

struct ResponseError {
    int code = codes::InternalError;
    std::string message;
    Json data;
};

using Result = std::expected<Json, ResponseError>;

// Erreur a lever dans un gestionnaire de requete pour repondre une erreur.
struct RpcException : std::exception {
    RpcException(int c, std::string m) : error{c, std::move(m), nullptr} {}
    explicit RpcException(ResponseError e) : error(std::move(e)) {}
    const char* what() const noexcept override { return error.message.c_str(); }
    ResponseError error;
};

class Peer;

// Envoie la reponse d'une requete, une seule fois, depuis n'importe quel
// thread. Une requete restee sans reponse en recoit une a la destruction du
// dernier Responder (InternalError).
class Responder {
public:
    void operator()(Result result) const;

private:
    friend class Peer;
    struct State;
    std::shared_ptr<State> state_;
};

class Peer : public std::enable_shared_from_this<Peer> {
public:
    // Envoie un message JSON complet (le transport ajoute son cadrage).
    // Renvoie false si le transport est ferme.
    using Writer = std::function<bool(std::string_view message)>;
    using RequestHandler = std::function<Result(const Json& params)>;
    using AsyncRequestHandler = std::function<void(const Json& params, Responder respond)>;
    using NotificationHandler = std::function<void(const Json& params)>;
    using ResponseCallback = std::function<void(Result)>;

    [[nodiscard]] static std::shared_ptr<Peer> create(Writer writer);

    void on_request(std::string method, RequestHandler handler);
    void on_request_async(std::string method, AsyncRequestHandler handler);
    void on_notification(std::string method, NotificationHandler handler);
    // Notifications sans gestionnaire (sauf « $/… », ignorees).
    void on_other_notification(std::function<void(std::string_view method, const Json& params)> handler);

    // Envoie une requete ; `callback` recoit le resultat (ou ConnectionClosed).
    // Renvoie l'identifiant de la requete.
    std::int64_t request(std::string_view method, Json params, ResponseCallback callback);
    // Requete bloquante : a ne pas appeler depuis le thread lecteur.
    [[nodiscard]] Result call(std::string_view method, Json params,
                              std::chrono::milliseconds timeout = std::chrono::seconds(30));
    void notify(std::string_view method, Json params);

    // Traite un message recu (objet ou lot JSON-RPC).
    void receive(std::string_view message);

    // Observe chaque message envoye (`outgoing`) ou recu, tel quel (trace du
    // protocole). Vide : plus d'observation.
    using Tap = std::function<void(bool outgoing, std::string_view message)>;
    void set_tap(Tap tap);

    // Validation stricte des messages recus (hote des mods) : les `params`
    // d'une requete ou d'une notification doivent etre un objet (ou absents),
    // sinon -32602 ; une notification invalide est ignoree.
    void set_strict_params(bool strict);

    // Echoue toutes les requetes en attente ; plus rien n'est envoye ensuite.
    void close(std::string reason = "connexion fermee");
    [[nodiscard]] bool closed() const;

    // Utilise par Responder.
    void send_response(const Json& id, const Result& result);

private:
    explicit Peer(Writer writer);
    void dispatch(const Json& message);
    bool send(const Json& message);

    Writer writer_;
    mutable std::mutex mutex_;
    std::mutex write_mutex_;
    bool closed_ = false;
    std::int64_t next_id_ = 1;
    std::unordered_map<std::string, AsyncRequestHandler> requests_;
    std::unordered_map<std::string, NotificationHandler> notifications_;
    std::function<void(std::string_view, const Json&)> other_;
    std::unordered_map<std::int64_t, ResponseCallback> pending_;
    std::shared_ptr<const Tap> tap_;  // sous mutex_
    bool strict_params_ = false;      // sous mutex_
    [[nodiscard]] std::shared_ptr<const Tap> tap() const;
};

}  // namespace eu::rpc
