// Faux serveur de langage des tests : diagnostics a l'ouverture et a chaque
// modification (une erreur par ligne contenant « erreur »), completion, et
// lecture de sa configuration aupres du client. Avec l'argument --pull, les
// diagnostics ne sont pas publies mais rendus a textDocument/diagnostic
// (comme TypeScript 7).
#include <map>
#include <string>
#include <string_view>
#include <thread>

#include "europa/rpc/stdio.hpp"

int main(int argc, char** argv) {
    const bool pull = argc > 1 && std::string_view(argv[1]) == "--pull";
    std::map<std::string, std::string> texts;
    auto peer = eu::rpc::stdio_peer();
    auto& p = *peer;
    eu::Json init;
    p.on_request("initialize", [&](const eu::Json& params) -> eu::rpc::Result {
        init = params;
        eu::Json caps{{"textDocumentSync", 1}, {"completionProvider", eu::Json::object()}};
        if (pull) caps["diagnosticProvider"] = {{"interFileDependencies", true}, {"workspaceDiagnostics", false}};
        return eu::Json{{"capabilities", caps}};
    });
    auto compute = [](const std::string& text) {
        eu::Json diags = eu::Json::array();
        int line = 0;
        std::size_t start = 0;
        while (start <= text.size()) {
            const auto eol = text.find('\n', start);
            const auto l = text.substr(start, eol == std::string::npos ? std::string::npos : eol - start);
            if (l.find("erreur") != std::string::npos) {
                diags.push_back({{"range", {{"start", {{"line", line}, {"character", 0}}}, {"end", {{"line", line}, {"character", 6}}}}},
                                 {"severity", 1},
                                 {"message", "erreur trouvee"}});
            }
            if (eol == std::string::npos) break;
            start = eol + 1;
            ++line;
        }
        return diags;
    };
    auto diagnose = [&](const std::string& uri, const std::string& text) {
        texts[uri] = text;
        if (!pull) p.notify("textDocument/publishDiagnostics", {{"uri", uri}, {"diagnostics", compute(text)}});
    };
    p.on_request("textDocument/diagnostic", [&](const eu::Json& params) -> eu::rpc::Result {
        const std::string uri = params["textDocument"]["uri"];
        return eu::Json{{"kind", "full"}, {"items", compute(texts[uri])}};
    });
    p.on_notification("textDocument/didOpen", [&](const eu::Json& params) {
        diagnose(params["textDocument"]["uri"], params["textDocument"]["text"]);
    });
    p.on_notification("textDocument/didChange", [&](const eu::Json& params) {
        diagnose(params["textDocument"]["uri"], params["contentChanges"][0]["text"]);
    });
    p.on_request_async("textDocument/completion", [&](const eu::Json& params, eu::rpc::Responder respond) {
        // Demande sa configuration au client avant de repondre.
        std::thread([&p, params, respond] {
            auto cfg = p.call("workspace/configuration", {{"items", {{{"section", "test.option"}}}}});
            const std::string option = cfg && cfg->is_array() && !cfg->empty() && (*cfg)[0].is_string() ? (*cfg)[0].get<std::string>() : "?";
            respond(eu::Json{{"isIncomplete", false},
                             {"items", {{{"label", "bonjour"}, {"detail", option}},
                                        {{"label", params["textDocument"]["uri"].get<std::string>()}}}}});
        }).detach();
    });
    p.on_request("shutdown", [](const eu::Json&) -> eu::rpc::Result { return nullptr; });
    p.on_notification("exit", [](const eu::Json&) { std::exit(0); });
    return eu::rpc::run_stdio(p);
}
