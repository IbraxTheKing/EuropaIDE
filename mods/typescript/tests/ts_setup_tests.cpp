#include <catch2/catch_test_macros.hpp>

#include <fstream>

#include "europa/base/path.hpp"
#include "ts_setup.hpp"

using namespace eu::tsmod;
namespace fs = std::filesystem;

TEST_CASE("TypeScript natif par plateforme", "[typescript]") {
    CHECK(typescript_platform_package("windows-x64") == "@typescript/typescript-win32-x64");
    CHECK(typescript_platform_package("macos-arm64") == "@typescript/typescript-darwin-arm64");
    const auto d = typescript_download("linux-x64", "7.0.2");
    CHECK(d.url == "https://registry.npmjs.org/@typescript/typescript-linux-x64/-/typescript-linux-x64-7.0.2.tgz");
    CHECK(d.file == "typescript-linux-x64-7.0.2.tgz");
    CHECK(tsc_in("/c/ts", true) == fs::path("/c/ts/package/lib/tsc.exe"));
    CHECK(tsc_in("/c/ts", false) == fs::path("/c/ts/package/lib/tsc"));
    CHECK(js_debug_download("1.140.1").url ==
          "https://github.com/microsoft/vscode-js-debug/releases/download/v1.140.1/js-debug-dap-v1.140.1.tar.gz");
    CHECK(js_debug_server_in("/c/jd") == fs::path("/c/jd/js-debug/src/dapDebugServer.js"));
}

TEST_CASE("serveur de langage declare", "[typescript]") {
    const auto s = language_server("/c/ts/tsc");
    CHECK(s["id"] == "typescript");
    CHECK(s["args"] == eu::Json{"--lsp", "--stdio"});
    CHECK(s["languages"].size() == 4);
}

TEST_CASE("fichiers lancables et options de node", "[typescript]") {
    CHECK(runnable_kind("a/app.js") == "javascript");
    CHECK(runnable_kind("a/app.MTS") == "typescript");
    CHECK(runnable_kind("index.html") == "html");
    CHECK_FALSE(runnable_kind("App.tsx"));
    CHECK(node_runtime_args("a.ts", 22) == std::vector<std::string>{"--experimental-strip-types"});
    CHECK(node_runtime_args("a.ts", 26).empty());
    CHECK(node_runtime_args("a.js", 22).empty());
}

TEST_CASE("configurations de lancement", "[typescript]") {
    LaunchInput in{"/n/node", "/p/src/main.ts", "/p", {}, "/m/run-adapter.js", {}, false};
    auto run = launch_config(in);
    CHECK(run["noDebug"] == true);
    CHECK(run["adapter"]["args"] == eu::Json{"/m/run-adapter.js"});
    CHECK(run["arguments"]["program"] == "/p/src/main.ts");

    in.adapter_script = "/m/js-debug-proxy.js";
    in.js_debug_server = "/jd/dapDebugServer.js";
    auto dbg = launch_config(in);
    CHECK(dbg["adapter"]["args"][1] == "/jd/dapDebugServer.js");
    CHECK(dbg["arguments"]["type"] == "pwa-node");
    CHECK(dbg["arguments"]["console"] == "internalConsole");
    CHECK_FALSE(dbg.contains("noDebug"));
}

TEST_CASE("scripts npm du projet", "[typescript]") {
    const auto ws = fs::temp_directory_path() / "europa-ts-npm";
    fs::remove_all(ws);
    fs::create_directories(ws / "web" / "node_modules" / "x");
    fs::create_directories(ws / ".cache");
    std::ofstream(ws / "package.json") << R"({"name":"racine","scripts":{"build":"tsc -b","test":"node --test"}})";
    std::ofstream(ws / "web" / "package.json") << R"({"scripts":{"dev":"vite"}})";
    std::ofstream(ws / "web" / "node_modules" / "x" / "package.json") << R"({"scripts":{"no":"x"}})";
    std::ofstream(ws / ".cache" / "package.json") << R"({"scripts":{"no":"x"}})";

    const auto pkgs = find_npm_packages(ws);
    REQUIRE(pkgs.size() == 2);
    CHECK(pkgs[0].name == "racine");
    CHECK(pkgs[0].scripts.size() == 2);
    CHECK(pkgs[1].name == "web");
    CHECK(pkgs[1].scripts[0].first == "dev");

    const auto id = script_item_id(ws, ws / "web", "dev");
    CHECK(id == "web|dev");
    CHECK(script_item_id(ws, ws, "build") == "|build");
    auto back = parse_script_item(ws, id);
    REQUIRE(back);
    CHECK(back->first == (ws / "web").make_preferred());
    CHECK(back->second == "dev");
    CHECK_FALSE(parse_script_item(ws, "../x|dev"));

    const auto view = npm_view(ws, pkgs, {"web|dev"});
    CHECK(view["view"] == "npm.scripts");
    REQUIRE(view["sections"].size() == 2);
    CHECK(view["sections"][1]["title"] == "web · web");
    CHECK(view["sections"][1]["items"][0]["actions"][0]["id"] == "stop");
    CHECK(view["sections"][0]["items"][0]["actions"][0]["id"] == "run");
    CHECK(view["sections"][0]["items"].back()["actions"][0]["id"] == "install");
    fs::remove_all(ws);
}
