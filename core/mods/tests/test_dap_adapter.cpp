// Adaptateur DAP de test : repond a initialize, launch, setBreakpoints,
// configurationDone (puis s'arrete sur le premier point d'arret), stackTrace
// et continue (puis termine le programme).
#include <cstdio>
#include <iostream>
#include <string>

#include "europa/base/json.hpp"
#include "europa/rpc/framing.hpp"

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

using eu::Json;

namespace {

int seq = 1;
int first_line = 0;

void send(Json m) {
    m["seq"] = seq++;
    const auto framed = eu::rpc::frame(m.dump());
    std::fwrite(framed.data(), 1, framed.size(), stdout);
    std::fflush(stdout);
}

void respond(const Json& req, Json body = Json::object()) {
    send(Json{{"type", "response"}, {"request_seq", req["seq"]}, {"command", req["command"]}, {"success", true}, {"body", std::move(body)}});
}

void event(const std::string& name, Json body = Json::object()) { send(Json{{"type", "event"}, {"event", name}, {"body", std::move(body)}}); }

}  // namespace

int main() {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    eu::rpc::FrameReader reader;
    char buf[4096];
    for (;;) {
        const auto n = std::fread(buf, 1, 1, stdin);  // octet par octet : simple et suffisant ici
        if (n == 0) return 0;
        reader.feed(std::string_view(buf, n));
        while (auto msg = reader.next()) {
            const Json req = Json::parse(*msg);
            const std::string cmd = req.value("command", std::string());
            if (cmd == "initialize") {
                respond(req, Json{{"supportsConfigurationDoneRequest", true}});
            } else if (cmd == "launch") {
                respond(req);
                event("output", Json{{"category", "stdout"}, {"output", "programme " + req["arguments"].value("program", std::string()) + "\n"}});
                event("initialized");
            } else if (cmd == "setBreakpoints") {
                Json bps = Json::array();
                for (const auto& b : req["arguments"]["breakpoints"]) {
                    bps.push_back({{"verified", true}, {"line", b["line"]}});
                    if (!first_line) first_line = b["line"];
                }
                respond(req, Json{{"breakpoints", bps}});
            } else if (cmd == "configurationDone") {
                respond(req);
                event("stopped", Json{{"reason", "breakpoint"}, {"threadId", 1}});
            } else if (cmd == "stackTrace") {
                respond(req, Json{{"stackFrames", {{{"id", 1}, {"name", "main"}, {"line", first_line}, {"column", 1}}}}});
            } else if (cmd == "continue") {
                respond(req, Json{{"allThreadsContinued", true}});
                event("exited", Json{{"exitCode", 0}});
                event("terminated");
            } else if (cmd == "disconnect") {
                respond(req);
                return 0;
            } else {
                send(Json{{"type", "response"}, {"request_seq", req["seq"]}, {"command", cmd}, {"success", false}, {"message", "non gere"}});
            }
        }
    }
}
