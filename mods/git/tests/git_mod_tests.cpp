// Le Mod Git compile, lance par l'hote des Mods sur un vrai depot.
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <fstream>
#include <thread>

#include "europa/mods/host.hpp"
#include "europa/process/process.hpp"

namespace fs = std::filesystem;
using eu::Json;

namespace {

bool git(const fs::path& dir, std::vector<std::string> args) {
    auto r = eu::process::run({"git", std::move(args), dir, {}});
    return r && r->exit_code == 0;
}

// Prochain contenu de la vue git.changes qui satisfait `pred`.
template <class Pred>
std::optional<Json> wait_view(eu::mods::Host& h, Pred pred) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < deadline) {
        while (auto e = h.poll()) {
            if (e->value("type", "") == "view" && e->value("view", "") == "git.changes" && pred(*e)) return e;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return std::nullopt;
}

std::size_t section_size(const Json& v, const std::string& title) {
    for (const auto& s : v.value("sections", Json::array())) {
        if (s.value("title", "") == title) return s["items"].size();
    }
    return 0;
}

}  // namespace

TEST_CASE("le Mod Git indexe, valide et cree une branche", "[git][integration]") {
    if (!eu::process::find_executable("git")) {
        SKIP("git absent du PATH");
    }
    const auto repo = fs::temp_directory_path() / "europa-git-mod-test";
    fs::remove_all(repo);
    fs::create_directories(repo);
    REQUIRE(git(repo, {"init", "-q", "-b", "main"}));
    REQUIRE(git(repo, {"config", "user.email", "test@example.org"}));
    REQUIRE(git(repo, {"config", "user.name", "Test"}));
    std::ofstream(repo / "a.txt") << "bonjour\n";

    eu::mods::HostConfig c;
    c.mod_dirs = {EUROPA_MODS_BUILD_DIR};
    c.workspace = repo;
    eu::mods::Host h(c);
    h.start();

    auto v = wait_view(h, [](const Json& x) { return section_size(x, "Modifications") == 1; });
    REQUIRE(v);
    CHECK((*v)["message"].get<std::string>().starts_with("Branche main"));

    h.post(Json{{"type", "viewAction"}, {"view", "git.changes"}, {"item", "W:a.txt"}, {"action", "stage"}});
    REQUIRE(wait_view(h, [](const Json& x) { return section_size(x, "Modifications indexées") == 1; }));

    h.post(Json{{"type", "viewAction"}, {"view", "git.changes"}, {"action", "commit"}, {"value", "Premier commit"}});
    v = wait_view(h, [](const Json& x) { return x.contains("empty"); });
    REQUIRE(v);
    auto log = eu::process::run({"git", {"log", "--format=%s"}, repo, {}});
    REQUIRE(log);
    CHECK(log->out == "Premier commit\n");

    // Nouvelle branche par commande, puis retour sur main par la vue.
    h.post(Json{{"type", "command"}, {"command", "git.createBranch"}, {"args", {"fonction"}}, {"requestId", 1}});
    REQUIRE(wait_view(h, [](const Json& x) { return x["message"].get<std::string>().starts_with("Branche fonction"); }));
    h.post(Json{{"type", "viewAction"}, {"view", "git.changes"}, {"item", "B:main"}, {"action", "checkout"}});
    REQUIRE(wait_view(h, [](const Json& x) { return x["message"].get<std::string>().starts_with("Branche main"); }));

    // Annuler une modification demande une confirmation.
    std::ofstream(repo / "a.txt") << "modifié\n";
    h.post(Json{{"type", "command"}, {"command", "git.refresh"}});
    REQUIRE(wait_view(h, [](const Json& x) { return section_size(x, "Modifications") == 1; }));
    h.post(Json{{"type", "viewAction"}, {"view", "git.changes"}, {"item", "W:a.txt"}, {"action", "discard"}});
    REQUIRE(wait_view(h, [](const Json& x) { return x.dump().find("Confirmer") != std::string::npos; }));
    h.post(Json{{"type", "viewAction"}, {"view", "git.changes"}, {"item", "W:a.txt"}, {"action", "discard"}});
    REQUIRE(wait_view(h, [](const Json& x) { return x.contains("empty"); }));
    std::ifstream in(repo / "a.txt");
    std::string content((std::istreambuf_iterator<char>(in)), {});
    CHECK(content == "bonjour\n");
}

TEST_CASE("hors d'un depot, le Mod Git propose de l'initialiser", "[git][integration]") {
    if (!eu::process::find_executable("git")) {
        SKIP("git absent du PATH");
    }
    const auto dir = fs::temp_directory_path() / "europa-git-mod-norepo";
    fs::remove_all(dir);
    fs::create_directories(dir);
    eu::mods::HostConfig c;
    c.mod_dirs = {EUROPA_MODS_BUILD_DIR};
    c.workspace = dir;
    eu::mods::Host h(c);
    h.start();
    // Pas de .git : le Mod ne demarre pas tout seul (dossier vide = aucun Mod).
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    for (const auto& m : h.list()) {
        if (m["id"] == "com.europaide.git") CHECK(m["state"] == "inactive");
    }
    // La vue Controle de code source affichee l'active.
    h.post(Json{{"type", "viewOpened"}, {"view", "git.changes"}});
    REQUIRE(wait_view(h, [](const Json& x) { return x["actions"][0]["id"] == "init"; }));
    h.post(Json{{"type", "viewAction"}, {"view", "git.changes"}, {"action", "init"}});
    REQUIRE(wait_view(h, [](const Json& x) { return x.contains("input"); }));
    CHECK(fs::exists(dir / ".git"));
}
