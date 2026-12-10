// Mod de test de l'hote : protocole minimal ecrit directement avec europa::rpc.
#include <cstdio>
#include <cstdlib>

#include "europa/rpc/stdio.hpp"

int main() {
    auto peer = eu::rpc::stdio_peer();
    auto& p = *peer;
    eu::Json init;
    p.on_request("initialize", [&](const eu::Json& params) -> eu::rpc::Result {
        init = params;
        return eu::Json::object();
    });
    p.on_notification("initialized", [&](const eu::Json&) {
        p.notify("view/update", {{"view", "test.view"}, {"items", {{{"id", "a"}, {"label", "A"}}}}});
        std::fprintf(stderr, "pret %s\n", init["workspace"]["root"].get<std::string>().c_str());
        std::fflush(stderr);
    });
    p.on_request("command/execute", [&](const eu::Json& params) -> eu::rpc::Result {
        const auto cmd = params.value("command", std::string());
        if (cmd == "test.echo") return params["args"];
        if (cmd == "test.settings") return init["settings"];
        if (cmd == "test.crash") std::exit(3);
        throw eu::rpc::RpcException(1, "commande non geree : " + cmd);
    });
    // Debogueur de test : l'adaptateur est donne par les parametres du Mod.
    p.on_request("debug/resolve", [&](const eu::Json& params) -> eu::rpc::Result {
        return eu::Json{{"adapter", {{"command", init["settings"].value("dap", std::string())}}},
                        {"request", "launch"},
                        {"name", "test"},
                        {"arguments", {{"program", params.value("path", std::string())}}}};
    });
    p.on_notification("view/action", [&](const eu::Json& params) { p.notify("output/append", {{"text", params.dump()}}); });
    p.on_notification("workspace/didSave", [&](const eu::Json& params) {
        p.notify("status/set", {{"id", "saved"}, {"text", params.value("path", std::string())}});
    });
    p.on_request("shutdown", [](const eu::Json&) -> eu::rpc::Result { return nullptr; });
    p.on_notification("exit", [](const eu::Json&) { std::exit(0); });
    return eu::rpc::run_stdio(p);
}
