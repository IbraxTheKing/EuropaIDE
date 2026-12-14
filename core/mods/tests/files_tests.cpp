// Surveillance des fichiers et portees de chemins des permissions fs.*.
#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <mutex>

#include "europa/base/path.hpp"
#include "europa/mods/files.hpp"

using eu::Json;
using namespace eu::mods;

TEST_CASE("surveillance des fichiers : creation, modification, suppression", "[mods][files]") {
    const auto root = std::filesystem::temp_directory_path() / "europa-files-watch";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "src");
    std::filesystem::create_directories(root / "node_modules");
    std::ofstream(root / "src" / "a.txt") << "a";

    std::mutex m;
    std::vector<std::pair<std::string, FileWatcher::Change>> seen;
    // Intervalle long : les releves sont declenches par le test.
    FileWatcher w([&](const std::string& id, const std::vector<FileWatcher::Change>& changes) {
        std::lock_guard lock(m);
        for (const auto& c : changes) seen.emplace_back(id, c);
    }, std::chrono::hours(1));
    w.set_roots({root});
    w.watch("txt", {"*.txt"});
    w.poll_now();  // reference
    auto take = [&] {
        std::lock_guard lock(m);
        auto out = seen;
        seen.clear();
        return out;
    };
    // Le releve de reference demande par watch() peut encore tourner : rien a signaler.
    w.poll_now();
    CHECK(take().empty());

    std::ofstream(root / "src" / "b.txt") << "b";
    std::ofstream(root / "src" / "c.md") << "c";             // hors motif
    std::ofstream(root / "node_modules" / "d.txt") << "d";   // dossier ignore
    w.poll_now();
    auto got = take();
    REQUIRE(got.size() == 1);
    CHECK(got[0].first == "txt");
    CHECK(got[0].second.type == "created");
    CHECK(got[0].second.path == eu::path_to_utf8(root / "src" / "b.txt"));

    std::ofstream(root / "src" / "a.txt") << "plus long";
    std::filesystem::last_write_time(root / "src" / "a.txt", std::filesystem::file_time_type::clock::now() + std::chrono::seconds(5));
    std::filesystem::remove(root / "src" / "b.txt");
    w.poll_now();
    got = take();
    REQUIRE(got.size() == 2);
    CHECK(got[0].second.type == "changed");
    CHECK(got[1].second.type == "deleted");

    w.unwatch("txt");
    std::ofstream(root / "src" / "e.txt") << "e";
    w.poll_now();
    CHECK(take().empty());
    std::filesystem::remove_all(root);
}

TEST_CASE("portee des chemins des permissions", "[mods][files]") {
    const auto tmp = std::filesystem::temp_directory_path();
    PathScope vars{tmp / "ws", {tmp / "autre"}, tmp / "mods" / "m"};
    const Json ws = Json::array({"${workspace}"});
    CHECK(path_in_scope(tmp / "ws" / "src" / "a.java", ws, vars));
    CHECK(path_in_scope(tmp / "autre" / "b.java", ws, vars));  // chaque dossier de l'espace de travail
    CHECK_FALSE(path_in_scope(tmp / "ailleurs" / "c", ws, vars));
    CHECK_FALSE(path_in_scope(tmp / "ws" / ".." / "ailleurs", ws, vars));  // pas d'evasion par « .. »
    CHECK_FALSE(path_in_scope(tmp / "wsx" / "a", ws, vars));               // prefixe de nom n'est pas un dossier parent
    CHECK(path_in_scope(tmp / "mods" / "m" / "x.json", Json::array({"${modDir}"}), vars));
    CHECK(path_in_scope(tmp / "ws" / "pom.xml", Json::array({"${workspace}/*.xml"}), vars));
    CHECK_FALSE(path_in_scope(tmp / "ws" / "pom.json", Json::array({"${workspace}/*.xml"}), vars));
    CHECK_FALSE(path_in_scope(tmp / "ws" / "a", Json::array({"${inconnue}"}), vars));
    CHECK(path_in_scope(tmp / "n-importe-ou", Json::array(), vars));
}
