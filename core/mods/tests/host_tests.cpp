#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <fstream>
#include <thread>

#include "europa/base/path.hpp"
#include "europa/mods/host.hpp"

using eu::Json;
using namespace eu::mods;

namespace {

std::filesystem::path make_mods(const char* name, const std::vector<std::string>& activation,
                                const std::string& restart = "on-failure") {
    const auto dir = std::filesystem::temp_directory_path() / name;
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir / "test");
    Json m{{"manifestVersion", 1},
           {"id", "com.europaide.test"},
           {"name", "Test"},
           {"version", "1.0.0"},
           {"activation", activation},
           {"runtime", {{"restartPolicy", restart}}},
           {"entryPoints", {{"process", {{"executable", eu::path_to_utf8(EUROPA_TEST_MOD)}}}}},
           {"contributes",
            {{"commands", {{{"id", "test.echo"}, {"title", "Echo"}}, {{"id", "test.crash"}, {"title", "Crash"}}, {{"id", "test.settings"}, {"title", "S"}}}},
             {"views", {{{"id", "test.view"}, {"title", "Vue"}, {"location", "sidebar"}}}}}}};
    std::ofstream(dir / "test" / "mod.json") << m.dump(2);
    return dir;
}

// Attend un evenement satisfaisant `pred` (les autres sont ignores).
template <class Pred>
std::optional<Json> wait_for(Host& h, Pred pred, std::chrono::seconds timeout = std::chrono::seconds(10)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        while (auto e = h.poll()) {
            if (pred(*e)) return e;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return std::nullopt;
}

auto type_is(const char* t) {
    return [t](const Json& e) { return e.value("type", std::string()) == t; };
}

auto mod_state(const char* state) {
    return [state](const Json& e) {
        return e.value("type", std::string()) == "mods" && !e["mods"].empty() && e["mods"][0]["state"] == state;
    };
}

}  // namespace

TEST_CASE("un Mod onStartup demarre, publie sa vue et repond aux commandes", "[mods]") {
    const auto dir = make_mods("europa-host-1", {"onStartup"});
    HostConfig c;
    c.mod_dirs = {dir};
    c.workspace = std::filesystem::temp_directory_path();
    c.settings = Json{{"com.europaide.test", {{"cle", "valeur"}}}};
    Host h(c);
    h.start();
    REQUIRE(wait_for(h, mod_state("running")));
    auto view = wait_for(h, type_is("view"));
    REQUIRE(view);
    CHECK((*view)["view"] == "test.view");
    CHECK((*view)["mod"] == "com.europaide.test");
    CHECK((*view)["items"][0]["label"] == "A");

    h.post(Json{{"type", "command"}, {"command", "test.echo"}, {"args", {1, "deux"}}, {"requestId", 7}});
    auto r = wait_for(h, type_is("result"));
    REQUIRE(r);
    CHECK((*r)["requestId"] == 7);
    CHECK((*r)["result"] == Json{1, "deux"});

    h.post(Json{{"type", "command"}, {"command", "test.settings"}, {"requestId", 8}});
    r = wait_for(h, type_is("result"));
    REQUIRE(r);
    CHECK((*r)["result"]["cle"] == "valeur");

    h.post(Json{{"type", "command"}, {"command", "inconnue"}, {"requestId", 9}});
    r = wait_for(h, type_is("result"));
    REQUIRE(r);
    CHECK(r->contains("error"));

    h.post(Json{{"type", "viewAction"}, {"view", "test.view"}, {"item", "a"}, {"action", "open"}});
    auto out = wait_for(h, type_is("output"));
    REQUIRE(out);
    CHECK(Json::parse((*out)["text"].get<std::string>())["item"] == "a");

    h.post(Json{{"type", "didSave"}, {"path", "/x/y.txt"}});
    auto st = wait_for(h, type_is("status"));
    REQUIRE(st);
    CHECK((*st)["text"] == "/x/y.txt");
}

TEST_CASE("un Mod sans activation demarre a sa premiere commande", "[mods]") {
    const auto dir = make_mods("europa-host-2", {});
    Host h(HostConfig{{dir}, std::filesystem::temp_directory_path(), {}, Json::object(), "0.1.0", 3});
    h.start();
    REQUIRE(wait_for(h, mod_state("inactive")));
    h.post(Json{{"type", "command"}, {"command", "test.echo"}, {"args", {"ok"}}, {"requestId", 1}});
    auto r = wait_for(h, type_is("result"));
    REQUIRE(r);
    CHECK((*r)["result"][0] == "ok");
}

TEST_CASE("un Mod qui plante est relance, puis abandonne", "[mods]") {
    const auto dir = make_mods("europa-host-3", {"onStartup"});
    Host h(HostConfig{{dir}, std::filesystem::temp_directory_path(), {}, Json::object(), "0.1.0", 1});
    h.start();
    REQUIRE(wait_for(h, mod_state("running")));
    h.post(Json{{"type", "command"}, {"command", "test.crash"}, {"requestId", 1}});
    REQUIRE(wait_for(h, type_is("result")));  // erreur : connexion fermee
    REQUIRE(wait_for(h, [](const Json& e) { return e.value("type", "") == "message" && e.value("level", "") == "warning"; }));
    REQUIRE(wait_for(h, mod_state("running")));  // relance
    h.post(Json{{"type", "command"}, {"command", "test.crash"}});
    REQUIRE(wait_for(h, mod_state("failed")));
    h.post(Json{{"type", "command"}, {"command", "test.echo"}, {"requestId", 2}});
    auto r = wait_for(h, type_is("result"));
    REQUIRE(r);
    CHECK(r->contains("error"));
    // Reactiver remet le compteur a zero.
    h.post(Json{{"type", "enable"}, {"id", "com.europaide.test"}});
    REQUIRE(wait_for(h, mod_state("running")));
}

TEST_CASE("desactiver arrete le Mod, un Mod desactive ne demarre pas", "[mods]") {
    const auto dir = make_mods("europa-host-4", {"onStartup"});
    {
        Host h(HostConfig{{dir}, std::filesystem::temp_directory_path(), {}, Json::object(), "0.1.0", 3});
        h.start();
        REQUIRE(wait_for(h, mod_state("running")));
        h.post(Json{{"type", "disable"}, {"id", "com.europaide.test"}});
        REQUIRE(wait_for(h, mod_state("disabled")));
        CHECK(h.list()[0]["state"] == "disabled");
    }
    Host h(HostConfig{{dir}, std::filesystem::temp_directory_path(), {"com.europaide.test"}, Json::object(), "0.1.0", 3});
    h.start();
    REQUIRE(wait_for(h, mod_state("disabled")));
    h.post(Json{{"type", "command"}, {"command", "test.echo"}, {"requestId", 1}});
    auto r = wait_for(h, type_is("result"));
    REQUIRE(r);
    CHECK(r->contains("error"));
}
