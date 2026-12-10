#include <catch2/catch_test_macros.hpp>

#include "web_setup.hpp"

using namespace eu::webmod;

TEST_CASE("archives Node.js par plateforme", "[web]") {
    auto a = node_archive("windows-x64", "26.15.0");
    CHECK(a.url == "https://nodejs.org/dist/v26.15.0/node-v26.15.0-win-x64.zip");
    CHECK(a.folder == "node-v26.15.0-win-x64");
    CHECK(node_archive("macos-arm64", "26.15.0").file == "node-v26.15.0-darwin-arm64.tar.gz");
    CHECK(node_archive("linux-arm64", "26.15.0").file == "node-v26.15.0-linux-arm64.tar.xz");
}

TEST_CASE("chemins de node et npm", "[web]") {
    CHECK(node_in("/c/node", false) == std::filesystem::path("/c/node/bin/node"));
    CHECK(node_in("C:/node", true) == std::filesystem::path("C:/node/node.exe"));
    CHECK(npm_cli_for("/c/node/bin/node", false) == std::filesystem::path("/c/node/lib/node_modules/npm/bin/npm-cli.js"));
    CHECK(npm_cli_for("C:/node/node.exe", true) == std::filesystem::path("C:/node/node_modules/npm/bin/npm-cli.js"));
    CHECK(node_major("v22.3.1\n") == 22);
    CHECK(node_major("rien") == 0);
}

TEST_CASE("serveurs declares", "[web]") {
    const auto s = language_servers("/n/node", "/p/vscode-langservers-extracted", "/m/schemas");
    REQUIRE(s.size() == 3);
    CHECK(s[0]["id"] == "html");
    CHECK(s[1]["languages"] == eu::Json{"css", "scss", "less"});
    CHECK(s[2]["args"][1] == "--stdio");
    CHECK(s[2]["settings"]["json"]["schemas"][0]["url"] == "file:///m/schemas/mod.schema.json");
    CHECK(s[1]["settings"]["css"]["validate"] == true);
}
