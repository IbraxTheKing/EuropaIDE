// Mod de test de l'hote : protocole minimal ecrit directement avec europa::rpc.
// Les commandes sont reconnues par leur suffixe (« test.echo », « other.echo »)
// pour que plusieurs Mods de test partagent cet executable.
#include <cstdio>
#include <map>
#include <cstdlib>
#include <thread>
#include <vector>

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
    // Requete a l'hote depuis un autre fil (le fil de lecture doit rester libre).
    auto ask = [&](std::string method, eu::Json params, eu::rpc::Responder respond) {
        std::thread([&p, method = std::move(method), params = std::move(params), respond] {
            auto r = p.call(method, params);
            if (r) {
                respond(*r);
            } else {
                respond(eu::Json{{"error", r.error().message}, {"code", r.error().code}});
            }
        }).detach();
    };
    // Service « <prefixe>.calcul » : add, qui (appelant), echec.
    p.on_request("services/handle", [&](const eu::Json& params) -> eu::rpc::Result {
        const auto method = params.value("method", std::string());
        const eu::Json args = params.value("params", eu::Json::object());
        if (method == "add") return args.value("a", 0) + args.value("b", 0);
        if (method == "who") return eu::Json{{"caller", params.value("caller", std::string())}, {"service", params.value("service", std::string())}};
        return std::unexpected(eu::rpc::ResponseError{-32601, "methode inconnue : " + method, nullptr});
    });
    p.on_request_async("command/execute", [&](const eu::Json& params, eu::rpc::Responder respond) {
        const auto full = params.value("command", std::string());
        const auto cmd = full.substr(full.find('.') + 1);
        const eu::Json args = params.value("args", eu::Json::array());
        auto arg = [&](std::size_t i) { return args.size() > i ? args[i] : eu::Json(); };
        if (cmd == "echo" || cmd == "gated") return respond(args);
        if (cmd == "settings") return respond(init["settings"]);
        if (cmd == "init") return respond(init);
        if (cmd == "crash") std::exit(3);
        if (cmd == "allocate") {
            // Memoire residente reelle : chaque page est ecrite.
            static std::vector<std::vector<char>> held;
            held.emplace_back(static_cast<std::size_t>(arg(0).get<int>()) * 1024 * 1024, 'x');
            return respond(eu::Json(held.size()));
        }
        if (cmd == "dyn") return respond(eu::Json("dynamique"));
        if (cmd == "run") return ask("commands/execute", {{"command", arg(0)}, {"args", arg(1).is_null() ? eu::Json::array() : arg(1)}}, respond);
        if (cmd == "subscribe") return ask("events/subscribe", {{"events", args}}, respond);
        if (cmd == "register") return ask("commands/register", arg(0), respond);
        if (cmd == "setting") return ask("settings/update", {{"key", arg(0)}, {"value", arg(1)}, {"target", arg(2).is_null() ? eu::Json("user") : arg(2)}}, respond);
        if (cmd == "server") return ask("languageServers/register", {{"id", "srv"}, {"languages", {"txt"}}, {"command", arg(0)}}, respond);
        if (cmd == "task") return ask("tasks/run", arg(0), respond);
        if (cmd == "define") return ask("tasks/define", arg(0), respond);
        if (cmd == "detect") return ask("tools/detect", arg(0), respond);
        if (cmd == "call") return ask(arg(0).get<std::string>(), arg(1).is_null() ? eu::Json::object() : arg(1), respond);
        if (cmd == "publish") {
            p.notify("events/publish", {{"event", arg(0)}, {"data", arg(1)}});
            return respond(eu::Json::object());
        }
        if (cmd == "viewopen") {
            p.notify("view/open", {{"view", arg(0)}});
            return respond(eu::Json::object());
        }
        if (cmd == "viewset") {
            p.notify("view/set", {{"view", arg(0)}, {"values", arg(1)}});
            return respond(eu::Json::object());
        }
        if (cmd == "context") {
            p.notify("context/set", {{"key", arg(0)}, {"value", arg(1)}});
            return respond(eu::Json::object());
        }
        respond(std::unexpected(eu::rpc::ResponseError{1, "commande non geree : " + full, nullptr}));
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
    p.on_notification("events/notify", [&](const eu::Json& params) {
        p.notify("output/append", {{"text", "evenement " + params.value("event", std::string()) + " de " + params.value("source", std::string()) +
                                                " " + params.value("data", eu::Json()).dump()}});
    });
    p.on_notification("tasks/didChange", [&](const eu::Json& params) {
        p.notify("output/append", {{"text", "tache " + params.value("event", std::string()) + " " + params.value("runId", std::string())}});
    });
    p.on_notification("settings/didChange", [&](const eu::Json& params) {
        p.notify("output/append", {{"text", "parametres " + params.value("settings", eu::Json()).dump()}});
    });
    p.on_notification("fs/didChange", [&](const eu::Json& params) {
        p.notify("output/append", {{"text", "fichiers " + params.dump()}});
    });
    // Participant a l'enregistrement : ajoute un en-tete s'il manque.
    p.on_request("documents/willSave", [&](const eu::Json& params) -> eu::rpc::Result {
        if (params.value("text", std::string()).starts_with("// en-tete")) return eu::Json::array();
        return eu::Json::array({{{"range", {{"start", {{"line", 0}, {"character", 0}}}, {"end", {{"line", 0}, {"character", 0}}}}}, {"newText", "// en-tete\n"}}});
    });
    // Editeur specialise de test : le document est la liste des lignes.
    std::map<std::string, std::string> editor_texts;
    auto lines_of = [](const std::string& t) {
        eu::Json out = eu::Json::array();
        std::size_t start = 0;
        while (start < t.size()) {
            auto end = t.find('\n', start);
            if (end == std::string::npos) end = t.size();
            out.push_back(t.substr(start, end - start));
            start = end + 1;
        }
        return out;
    };
    p.on_request("editor/open", [&](const eu::Json& params) -> eu::rpc::Result {
        const auto session = params.value("session", std::string());
        editor_texts[session] = params.value("text", std::string());
        return eu::Json{{"document", {{"lines", lines_of(editor_texts[session])}}}};
    });
    p.on_request("editor/edit", [&](const eu::Json& params) -> eu::rpc::Result {
        const auto session = params.value("session", std::string());
        editor_texts[session] += params["edit"].value("append", std::string()) + "\n";
        // Aussi pousse par notification, comme un changement venu du Mod.
        p.notify("editor/update", {{"session", session}, {"document", {{"lines", lines_of(editor_texts[session])}}}});
        return eu::Json{{"modified", true}};
    });
    p.on_request("editor/save", [&](const eu::Json& params) -> eu::rpc::Result {
        return eu::Json{{"text", editor_texts[params.value("session", std::string())]}};
    });
    p.on_notification("editor/close", [&](const eu::Json& params) {
        editor_texts.erase(params.value("session", std::string()));
        p.notify("output/append", {{"text", "editeur ferme " + params.value("session", std::string())}});
    });
    // Participant au renommage : renomme « ancien » en « nouveau » dans le fichier deplace.
    p.on_request("files/willRename", [&](const eu::Json& params) -> eu::rpc::Result {
        const auto& f = params["files"][0];
        return eu::Json{{"changes", {{"file://" + f.value("oldPath", std::string()),
                                       eu::Json::array({{{"range", {{"start", {{"line", 0}, {"character", 0}}}, {"end", {{"line", 0}, {"character", 0}}}}}, {"newText", "// renomme\n"}}})}}}};
    });
    p.on_request("shutdown", [](const eu::Json&) -> eu::rpc::Result { return nullptr; });
    p.on_notification("exit", [](const eu::Json&) { std::exit(0); });
    return eu::rpc::run_stdio(p);
}
