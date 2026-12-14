// Le Modele de Mod demarre, repond a ses commandes, sert son service et met
// sa vue a jour : il reste un point de depart qui marche.
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <optional>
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

Json run(eu::mods::Host& h, int id, const std::string& command) {
    h.post(Json{{"type", "command"}, {"command", command}, {"args", Json::array()}, {"requestId", id}});
    auto r = wait_event(h, [id](const Json& e) { return e.value("type", "") == "result" && e.value("requestId", 0) == id; });
    REQUIRE(r);
    return *r;
}

}  // namespace

TEST_CASE("le Modele de Mod : commande, parametre, service, vue", "[sdk][modele]") {
    // Seulement le Modele (copie du Mod construit).
    const auto dir = fs::temp_directory_path() / "europa-sdk-modele";
    fs::remove_all(dir);
    fs::create_directories(dir);
    fs::copy(fs::path(EUROPA_MODS_BUILD_DIR) / "com.europaide.modele", dir / "com.europaide.modele", fs::copy_options::recursive);
    eu::mods::HostConfig c;
    c.mod_dirs = {dir};
    c.settings = Json{{"com.europaide.modele", {{"salutation", "Salut"}}}};
    eu::mods::Host h(c);
    h.start();

    auto views = wait_event(h, [](const Json& e) { return e.value("type", "") == "views"; });
    REQUIRE(views);
    REQUIRE((*views)["views"].size() == 1);
    CHECK((*views)["views"][0]["markupPath"].get<std::string>().ends_with("modele.nuiv"));

    auto hello = run(h, 1, "modele.bonjour");
    CHECK(hello["result"] == "Salut depuis le Modèle !");

    CHECK(run(h, 2, "modele.compter")["result"]["valeur"] == 1);
    auto second = run(h, 3, "modele.compter");
    CHECK(second["result"]["valeur"] == 2);
    CHECK(second["result"]["appelant"] == "com.europaide.modele");

    // Bouton de la vue : view/action, puis view/set.
    h.post(Json{{"type", "viewAction"}, {"view", "modele.vue"}, {"item", ""}, {"action", "compter"}});
    auto set = wait_event(h, [](const Json& e) {
        return e.value("type", "") == "viewSet" && e["values"]["etat"]["text"].get<std::string>().find(": 3") != std::string::npos;
    });
    REQUIRE(set);
}
