#include <catch2/catch_test_macros.hpp>

#include "node_tools.hpp"

using namespace eu::nodetools;

TEST_CASE("archives Node.js par plateforme", "[node]") {
    auto a = node_archive("windows-x64", "26.15.0");
    CHECK(a.url == "https://nodejs.org/dist/v26.15.0/node-v26.15.0-win-x64.zip");
    CHECK(a.folder == "node-v26.15.0-win-x64");
    CHECK(node_archive("macos-arm64", "26.15.0").file == "node-v26.15.0-darwin-arm64.tar.gz");
    CHECK(node_archive("linux-arm64", "26.15.0").file == "node-v26.15.0-linux-arm64.tar.xz");
}

TEST_CASE("chemins de node et npm", "[node]") {
    CHECK(node_in("/c/node", false) == std::filesystem::path("/c/node/bin/node"));
    CHECK(node_in("C:/node", true) == std::filesystem::path("C:/node/node.exe"));
    CHECK(npm_cli_for("/c/node/bin/node", false) == std::filesystem::path("/c/node/lib/node_modules/npm/bin/npm-cli.js"));
    CHECK(npm_cli_for("C:/node/node.exe", true) == std::filesystem::path("C:/node/node_modules/npm/bin/npm-cli.js"));
    CHECK(node_major("v22.3.1\n") == 22);
    CHECK(node_major("rien") == 0);
}
