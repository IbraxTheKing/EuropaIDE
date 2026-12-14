#include <catch2/catch_test_macros.hpp>

#include <fstream>

#include "europa/mods/manifest.hpp"

using eu::Json;
using namespace eu::mods;

namespace {
std::filesystem::path temp_dir(const char* name) {
    auto d = std::filesystem::temp_directory_path() / name;
    std::filesystem::remove_all(d);
    std::filesystem::create_directories(d);
    return d;
}
void write(const std::filesystem::path& p, const std::string& text) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}
Json minimal(const std::string& id) { return Json{{"manifestVersion", 1}, {"id", id}, {"name", "Test"}, {"version", "1.0.0"}}; }
}  // namespace

TEST_CASE("parse_manifest lit les champs utiles", "[mods]") {
    Json j = minimal("com.europaide.git");
    j["activation"] = {"onStartup", "workspaceContains:.git"};
    j["entryPoints"] = {{"process", {{"executable", "bin/europa-git${exe}"}, {"args", {"--stdio"}}}},
                        {"languageServers", {{{"id", "html"}, {"command", "node"}, {"languages", {"html"}}}}}};
    j["contributes"] = {{"commands", {{{"id", "git.commit"}, {"title", "Commit"}}}}};
    j["runtime"] = {{"restartPolicy", "never"}};
    auto m = parse_manifest(j, "/mods/git");
    REQUIRE(m);
    CHECK(m->id == "com.europaide.git");
    CHECK(m->activation.size() == 2);
    REQUIRE(m->process);
    CHECK(m->process->args == std::vector<std::string>{"--stdio"});
    REQUIRE(m->language_servers.size() == 1);
    CHECK(m->language_servers[0].languages[0] == "html");
    CHECK(m->restart_policy == "never");
    CHECK(m->contributes["commands"][0]["id"] == "git.commit");
#ifdef _WIN32
    CHECK(expand_variables(m->process->executable, *m) == "bin/europa-git.exe");
#else
    CHECK(expand_variables(m->process->executable, *m) == "bin/europa-git");
#endif
    CHECK(expand_variables("${platform}/${inconnu}", *m) == std::string(current_platform()) + "/${inconnu}");
}

TEST_CASE("parse_manifest refuse les manifestes invalides", "[mods]") {
    CHECK_FALSE(parse_manifest(Json::array(), "."));
    Json j = minimal("Pas Un Id");
    CHECK_FALSE(parse_manifest(j, "."));
    j = minimal("com.europaide.x");
    j["manifestVersion"] = 2;
    CHECK_FALSE(parse_manifest(j, "."));
    j = minimal("com.europaide.x");
    j.erase("version");
    CHECK_FALSE(parse_manifest(j, "."));
}

TEST_CASE("discover trouve les Mods et ignore doublons et erreurs", "[mods]") {
    const auto a = temp_dir("europa-mods-a");
    const auto b = temp_dir("europa-mods-b");
    write(a / "git" / "mod.json", minimal("com.europaide.git").dump());
    write(a / "casse" / "mod.json", "{ pas du json");
    write(b / "git" / "mod.json", minimal("com.europaide.git").dump());
    write(b / "docker" / "mod.json", "// commentaire accepte\n" + minimal("com.europaide.docker").dump());
    auto d = discover({a, b, a / "absent"});
    REQUIRE(d.mods.size() == 2);
    CHECK(d.mods[0].dir == a / "git");
    CHECK(d.mods[1].id == "com.europaide.docker");
    CHECK(d.errors.size() == 1);
}

TEST_CASE("glob_match et workspace_contains", "[mods]") {
    CHECK(glob_match("*.json", "package.json"));
    CHECK(glob_match("Dockerfile*", "Dockerfile"));
    CHECK(glob_match("Dockerfile*", "Dockerfile.dev"));
    CHECK(glob_match("docker-compose.y?ml", "docker-compose.yaml"));
    CHECK_FALSE(glob_match("*.json", "package.jsonc"));

    const auto root = temp_dir("europa-mods-ws");
    write(root / "src" / "web" / "index.html", "");
    write(root / "node_modules" / "x" / "Dockerfile", "");
    std::filesystem::create_directories(root / ".git");
    CHECK(workspace_contains(root, ".git"));
    CHECK(workspace_contains(root, "**/*.html"));
    CHECK_FALSE(workspace_contains(root, "**/Dockerfile"));  // node_modules ignore
    CHECK(workspace_contains(root, "src/*"));
    CHECK_FALSE(workspace_contains(root, "*.css"));

    // Plusieurs dossiers, un seul parcours ; chemin trouve rendu pour
    // expliquer l'activation.
    const auto other = temp_dir("europa-mods-ws2");
    write(other / "app" / "pom.xml", "");
    const auto index = WorkspaceIndex::scan({root, other});
    CHECK(index.find("**/pom.xml") == "app/pom.xml");
    CHECK(index.find("src/web/*.html") == "src/web/index.html");
    CHECK(index.find(".git") == ".git");
    CHECK(index.find("**/Dockerfile").empty());
    CHECK(index.find("pom.xml").empty());
    CHECK_FALSE(index.truncated());
}
