// Le Mod Docker lance par l'hote, avec un faux docker (tests/fake_docker.cpp).
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <fstream>
#include <sstream>
#include <thread>

#include "europa/base/path.hpp"
#include "europa/mods/host.hpp"

namespace fs = std::filesystem;
using eu::Json;

namespace {

template <class Pred>
std::optional<Json> wait_event(eu::mods::Host& h, Pred pred) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < deadline) {
        while (auto e = h.poll()) {
            if (pred(*e)) return e;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return std::nullopt;
}

std::string read(const fs::path& p) {
    std::ifstream in(p);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

}  // namespace

TEST_CASE("le Mod Docker liste et pilote les conteneurs", "[docker][integration]") {
    const auto ws = fs::temp_directory_path() / "europa-docker-mod-test";
    fs::remove_all(ws);
    fs::create_directories(ws);
    std::ofstream(ws / "compose.yaml") << "services: {}\n";
    const auto log = ws / "docker.log";
#ifdef _WIN32
    _putenv_s("FAKE_DOCKER_LOG", eu::path_to_utf8(log).c_str());
#else
    setenv("FAKE_DOCKER_LOG", eu::path_to_utf8(log).c_str(), 1);
#endif

    eu::mods::HostConfig c;
    c.mod_dirs = {EUROPA_MODS_BUILD_DIR};
    c.workspace = ws;
    c.disabled = {"com.europaide.git"};
    c.settings = Json{{"com.europaide.docker", {{"path", eu::path_to_utf8(EUROPA_FAKE_DOCKER)}, {"autoRefreshSeconds", 0}}}};
    eu::mods::Host h(c);
    h.start();  // compose.yaml : activation workspaceContains

    auto is_view = [](const Json& e) { return e.value("type", "") == "view" && e.value("view", "") == "docker.explorer"; };
    auto v = wait_event(h, [&](const Json& e) { return is_view(e) && e.contains("sections") && !e["sections"].empty(); });
    REQUIRE(v);
    CHECK((*v)["message"] == "Docker 27.1.0 · 1 conteneur(s) actif(s)");
    CHECK((*v)["sections"][1]["items"][0]["label"] == "web");
    CHECK((*v)["sections"][2]["items"][0]["label"] == "nginx:latest");

    h.post(Json{{"type", "viewAction"}, {"view", "docker.explorer"}, {"item", "c:0123456789ab"}, {"action", "stop"}});
    h.post(Json{{"type", "viewAction"}, {"view", "docker.explorer"}, {"item", "f:compose.yaml"}, {"action", "up"}});
    h.post(Json{{"type", "viewAction"}, {"view", "docker.explorer"}, {"item", "c:0123456789ab"}, {"action", "logs"}});
    REQUIRE(wait_event(h, [](const Json& e) {
        return e.value("type", "") == "output" && e.value("text", "").find("ligne de journal") != std::string::npos;
    }));
    const auto calls = read(log);
    CHECK(calls.find("stop 0123456789ab") != std::string::npos);
    CHECK(calls.find("compose -f") != std::string::npos);
    CHECK(calls.find("up -d") != std::string::npos);

    // Suppression : premiere action = confirmation, seconde = commande ;
    // une erreur du moteur devient un message.
    h.post(Json{{"type", "viewAction"}, {"view", "docker.explorer"}, {"item", "i:sha256:aaa"}, {"action", "remove"}});
    REQUIRE(wait_event(h, [&](const Json& e) { return is_view(e) && e.dump().find("Confirmer") != std::string::npos; }));
    h.post(Json{{"type", "viewAction"}, {"view", "docker.explorer"}, {"item", "i:sha256:aaa"}, {"action", "remove"}});
    auto m = wait_event(h, [](const Json& e) { return e.value("type", "") == "message" && e.value("level", "") == "error"; });
    REQUIRE(m);
    CHECK((*m)["text"] == "image utilisee");
}
