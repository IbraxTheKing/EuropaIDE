#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <fstream>
#include <thread>

#include "../src/lsp_session.hpp"
#include "europa/base/path.hpp"
#include "europa/mods/host.hpp"

using eu::Json;
using namespace eu::mods;
namespace fs = std::filesystem;

TEST_CASE("URI de fichiers", "[lsp]") {
#ifdef _WIN32
    CHECK(path_to_uri(fs::path(L"C:\\Users\\\u00e9 t\\a.css")) == "file:///C:/Users/%C3%A9%20t/a.css");
    CHECK(uri_to_path("file:///C:/Users/%C3%A9%20t/a.css") == fs::path(L"C:\\Users\\\u00e9 t\\a.css"));
#else
    CHECK(path_to_uri("/home/é t/a.css") == "file:///home/%C3%A9%20t/a.css");
    CHECK(eu::path_to_utf8(uri_to_path("file:///home/%C3%A9%20t/a.css")) == "/home/é t/a.css");
#endif
    const Json settings{{"css", {{"validate", true}, {"lint", {{"zeroUnits", "warning"}}}}}};
    CHECK(configuration_section(settings, "css.lint.zeroUnits") == "warning");
    CHECK(configuration_section(settings, "html") == Json::object());
}

namespace {
template <class Pred>
std::optional<Json> wait_for(Host& h, Pred pred) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (std::chrono::steady_clock::now() < deadline) {
        while (auto e = h.poll()) {
            if (pred(*e)) return e;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return std::nullopt;
}
}  // namespace

TEST_CASE("l'hote lance le serveur de langage d'un Mod et relaie diagnostics et requetes", "[lsp]") {
    const auto dir = fs::temp_directory_path() / "europa-host-lsp";
    fs::remove_all(dir);
    fs::create_directories(dir / "web");
    Json m{{"manifestVersion", 1},
           {"id", "com.europaide.testweb"},
           {"name", "Web de test"},
           {"version", "1.0.0"},
           {"permissions", Json::array({{{"id", "process.spawn"}, {"reason", "Serveur de langage de test."}}})},
           {"entryPoints",
            {{"languageServers",
              {{{"id", "test-ls"},
                {"command", eu::path_to_utf8(EUROPA_TEST_LSP)},
                {"languages", {"css"}},
                {"settings", {{"test", {{"option", "valeur"}}}}}}}}}}};
    std::ofstream(dir / "web" / "mod.json") << m.dump();
    const auto ws = dir / "ws";
    fs::create_directories(ws);
    Host h(HostConfig{{dir}, ws, {}, Json::object(), "0.1.0", 3, {}, {}, {}});
    h.start();
    const std::string path = eu::path_to_utf8(ws / "style.css");

    h.post(Json{{"type", "didOpen"}, {"path", path}, {"language", "css"}, {"text", "a {}\nerreur\n"}});
    auto d = wait_for(h, [](const Json& e) { return e.value("type", "") == "diagnostics"; });
    REQUIRE(d);
    CHECK((*d)["path"] == path);
    REQUIRE((*d)["diagnostics"].size() == 1);
    CHECK((*d)["diagnostics"][0]["range"]["start"]["line"] == 1);

    h.post(Json{{"type", "didChange"}, {"path", path}, {"text", "a {}\n"}});
    d = wait_for(h, [](const Json& e) { return e.value("type", "") == "diagnostics"; });
    REQUIRE(d);
    CHECK((*d)["diagnostics"].empty());

    h.post(Json{{"type", "lsp"}, {"requestId", 3}, {"path", path}, {"method", "textDocument/completion"},
                {"params", {{"position", {{"line", 0}, {"character", 1}}}}}});
    auto r = wait_for(h, [](const Json& e) { return e.value("type", "") == "result"; });
    REQUIRE(r);
    REQUIRE(r->contains("result"));
    CHECK((*r)["result"]["items"][0]["detail"] == "valeur");
    CHECK((*r)["result"]["items"][1]["label"].get<std::string>().starts_with("file://"));

    // Langage sans serveur : erreur immediate.
    h.post(Json{{"type", "didOpen"}, {"path", eu::path_to_utf8(ws / "a.txt")}, {"language", "plaintext"}, {"text", ""}});
    h.post(Json{{"type", "lsp"}, {"requestId", 4}, {"path", eu::path_to_utf8(ws / "a.txt")}, {"method", "textDocument/hover"}});
    r = wait_for(h, [](const Json& e) { return e.value("type", "") == "result"; });
    REQUIRE(r);
    CHECK(r->contains("error"));
}

TEST_CASE("diagnostics tires (textDocument/diagnostic) pour un serveur qui ne les publie pas", "[lsp]") {
    const auto dir = fs::temp_directory_path() / "europa-host-lsp-pull";
    fs::remove_all(dir);
    fs::create_directories(dir / "ts");
    Json m{{"manifestVersion", 1},
           {"id", "com.europaide.testts"},
           {"name", "TS de test"},
           {"version", "1.0.0"},
           {"permissions", Json::array({{{"id", "process.spawn"}, {"reason", "Serveur de langage de test."}}})},
           {"entryPoints",
            {{"languageServers",
              {{{"id", "test-pull"}, {"command", eu::path_to_utf8(EUROPA_TEST_LSP)}, {"args", {"--pull"}}, {"languages", {"typescript"}}}}}}}};
    std::ofstream(dir / "ts" / "mod.json") << m.dump();
    const auto ws = dir / "ws";
    fs::create_directories(ws);
    Host h(HostConfig{{dir}, ws, {}, Json::object(), "0.1.0", 3, {}, {}, {}});
    h.start();
    const std::string a = eu::path_to_utf8(ws / "a.ts");
    const std::string b = eu::path_to_utf8(ws / "b.ts");
    auto diags_for = [&](const std::string& path) {
        return wait_for(h, [&](const Json& e) { return e.value("type", "") == "diagnostics" && e.value("path", "") == path; });
    };

    h.post(Json{{"type", "didOpen"}, {"path", a}, {"language", "typescript"}, {"text", "let x = 1;\nerreur\n"}});
    auto d = diags_for(a);
    REQUIRE(d);
    REQUIRE((*d)["diagnostics"].size() == 1);
    CHECK((*d)["diagnostics"][0]["range"]["start"]["line"] == 1);

    h.post(Json{{"type", "didOpen"}, {"path", b}, {"language", "typescript"}, {"text", "erreur\n"}});
    REQUIRE(diags_for(b));

    // Une modification de a.ts redemande aussi ceux de b.ts (dependances).
    h.post(Json{{"type", "didChange"}, {"path", a}, {"text", "let x = 1;\n"}});
    d = diags_for(a);
    REQUIRE(d);
    CHECK((*d)["diagnostics"].empty());
    d = diags_for(b);
    REQUIRE(d);
    CHECK((*d)["diagnostics"].size() == 1);

}
