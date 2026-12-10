// Serveur JSON-RPC des tests : echo, erreur, requete inverse vers le client,
// notification, journal sur stderr, arret.
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "europa/rpc/stdio.hpp"

int main() {
    auto peer = eu::rpc::stdio_peer();
    eu::rpc::Peer& p = *peer;
    p.on_request("echo", [](const eu::Json& params) -> eu::rpc::Result { return params; });
    p.on_request("fail", [](const eu::Json&) -> eu::rpc::Result {
        throw eu::rpc::RpcException(42, "echec voulu");
    });
    // Demande au client « double » puis renvoie sa reponse (depuis un autre
    // thread : le thread lecteur doit rester libre pour recevoir la reponse).
    p.on_request_async("ask", [&p](const eu::Json& params, eu::rpc::Responder respond) {
        std::thread([&p, params, respond] {
            auto r = p.call("double", params);
            respond(r ? eu::rpc::Result(*r) : eu::rpc::Result(std::unexpected(r.error())));
        }).detach();
    });
    p.on_notification("ping", [&p](const eu::Json& params) { p.notify("pong", params); });
    p.on_notification("log", [](const eu::Json& params) {
        std::fprintf(stderr, "%s\n", params.value("text", std::string()).c_str());
        std::fflush(stderr);
    });
    p.on_notification("exit", [](const eu::Json& params) { std::exit(params.value("code", 0)); });
    return eu::rpc::run_stdio(p);
}
