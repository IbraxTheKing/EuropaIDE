#include "ts_setup.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>

#include "europa/base/path.hpp"

namespace fs = std::filesystem;

namespace eu::tsmod {

std::string typescript_platform_package(std::string_view platform) {
    const auto dash = platform.find('-');
    const std::string os(platform.substr(0, dash));
    const std::string arch(dash == std::string_view::npos ? "x64" : platform.substr(dash + 1));
    const std::string npm_os = os == "windows" ? "win32" : os == "macos" ? "darwin" : "linux";
    return "@typescript/typescript-" + npm_os + "-" + arch;
}

Download typescript_download(std::string_view platform, std::string_view version) {
    const std::string package = typescript_platform_package(platform);
    const std::string base = package.substr(package.find('/') + 1);  // typescript-linux-x64
    const std::string file = base + "-" + std::string(version) + ".tgz";
    return {"https://registry.npmjs.org/" + package + "/-/" + file, file};
}

fs::path tsc_in(const fs::path& extracted, bool windows) {
    return extracted / "package" / "lib" / (windows ? "tsc.exe" : "tsc");
}

Download js_debug_download(std::string_view version) {
    const std::string file = "js-debug-dap-v" + std::string(version) + ".tar.gz";
    return {"https://github.com/microsoft/vscode-js-debug/releases/download/v" + std::string(version) + "/" + file, file};
}

fs::path js_debug_server_in(const fs::path& extracted) { return extracted / "js-debug" / "src" / "dapDebugServer.js"; }

Json language_server(const fs::path& tsc) {
    // Preferences lues par le serveur (workspace/configuration).
    const Json prefs{{"preferences", {{"importModuleSpecifier", "shortest"}, {"quoteStyle", "auto"}, {"includeCompletionsForModuleExports", true},
                                      {"includeCompletionsWithInsertText", true}}},
                     {"format", {{"enable", true}, {"semicolons", "ignore"}}},
                     {"inlayHints", Json::object()}};
    return Json{{"id", "typescript"},
                {"languages", {"javascript", "javascriptreact", "typescript", "typescriptreact"}},
                {"command", path_to_utf8(tsc)},
                {"args", {"--lsp", "--stdio"}},
                {"initializationOptions", Json::object()},
                {"settings", {{"typescript", prefs}, {"javascript", prefs}, {"js/ts", prefs}}}};
}

std::optional<std::string> runnable_kind(const fs::path& file) {
    std::string ext = path_to_utf8(file.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == ".js" || ext == ".mjs" || ext == ".cjs") return "javascript";
    if (ext == ".ts" || ext == ".mts" || ext == ".cts") return "typescript";
    if (ext == ".html" || ext == ".htm") return "html";
    return std::nullopt;
}

std::vector<std::string> node_runtime_args(const fs::path& file, int node_major) {
    // Node.js 22 efface les types derriere une option ; 23.6 et suivants
    // par defaut.
    if (runnable_kind(file) == "typescript" && node_major == 22) return {"--experimental-strip-types"};
    return {};
}

Json launch_config(const LaunchInput& in) {
    const std::string name = path_to_utf8(in.program.filename());
    Json runtime_args = Json::array();
    for (const auto& a : in.runtime_args) runtime_args.push_back(a);
    const Json adapter{{"command", path_to_utf8(in.node)},
                       {"args", in.js_debug_server.empty()
                                    ? Json::array({path_to_utf8(in.adapter_script)})
                                    : Json::array({path_to_utf8(in.adapter_script), path_to_utf8(in.js_debug_server)})},
                       {"cwd", path_to_utf8(in.cwd)}};
    if (in.open_in_browser || in.js_debug_server.empty()) {
        return Json{{"adapter", adapter},
                    {"request", "launch"},
                    {"name", (in.open_in_browser ? "Navigateur : " : "Exécution : ") + name},
                    {"noDebug", true},
                    {"arguments",
                     {{"program", path_to_utf8(in.program)},
                      {"cwd", path_to_utf8(in.cwd)},
                      {"runtimeExecutable", path_to_utf8(in.node)},
                      {"runtimeArgs", runtime_args},
                      {"openInBrowser", in.open_in_browser}}}};
    }
    return Json{{"adapter", adapter},
                {"request", "launch"},
                {"name", "Débogage : " + name},
                {"arguments",
                 {{"type", "pwa-node"},
                  {"request", "launch"},
                  {"name", name},
                  {"program", path_to_utf8(in.program)},
                  {"cwd", path_to_utf8(in.cwd)},
                  {"runtimeExecutable", path_to_utf8(in.node)},
                  {"runtimeArgs", runtime_args},
                  {"console", "internalConsole"},
                  {"outputCapture", "std"},
                  {"sourceMaps", true},
                  {"skipFiles", {"<node_internals>/**"}}}}};
}

std::optional<NpmPackage> read_npm_package(const fs::path& package_json) {
    std::ifstream in(package_json, std::ios::binary);
    if (!in) return std::nullopt;
    std::stringstream ss;
    ss << in.rdbuf();
    const Json j = Json::parse(ss.str(), nullptr, false);
    if (!j.is_object()) return std::nullopt;
    NpmPackage p;
    p.dir = package_json.parent_path();
    p.name = j.value("name", std::string());
    if (p.name.empty()) p.name = path_to_utf8(p.dir.filename());
    if (auto s = j.find("scripts"); s != j.end() && s->is_object()) {
        for (const auto& [k, v] : s->items()) {
            if (v.is_string()) p.scripts.emplace_back(k, v.get<std::string>());
        }
    }
    return p;
}

namespace {
void walk(const fs::path& dir, int depth, int max_depth, std::vector<NpmPackage>& out) {
    if (auto p = read_npm_package(dir / "package.json")) out.push_back(std::move(*p));
    if (depth >= max_depth) return;
    std::error_code ec;
    std::vector<fs::path> subdirs;
    for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (!it->is_directory(e2) || it->is_symlink(e2)) continue;
        const std::string n = path_to_utf8(it->path().filename());
        if (n.empty() || n[0] == '.' || n == "node_modules" || n == "dist" || n == "build" || n == "out" || n == "target") continue;
        subdirs.push_back(it->path());
    }
    std::sort(subdirs.begin(), subdirs.end());
    for (const auto& d : subdirs) walk(d, depth + 1, max_depth, out);
}
}  // namespace

std::vector<NpmPackage> find_npm_packages(const fs::path& workspace, int max_depth) {
    std::vector<NpmPackage> out;
    if (!workspace.empty()) walk(workspace, 0, max_depth, out);
    return out;
}

std::string script_item_id(const fs::path& workspace, const fs::path& dir, std::string_view script) {
    std::error_code ec;
    auto rel = fs::relative(dir, workspace, ec);
    std::string r;
    if (!ec && rel != ".") {
        const auto g = rel.generic_u8string();
        r.assign(reinterpret_cast<const char*>(g.data()), g.size());
    }
    return r + "|" + std::string(script);
}

std::optional<std::pair<fs::path, std::string>> parse_script_item(const fs::path& workspace, std::string_view item) {
    const auto bar = item.rfind('|');
    if (bar == std::string_view::npos) return std::nullopt;
    const std::string rel(item.substr(0, bar));
    const std::string script(item.substr(bar + 1));
    if (rel.find("..") != std::string::npos) return std::nullopt;
    fs::path dir = rel.empty() ? workspace : workspace / path_from_utf8(rel);
    return std::pair{dir.make_preferred(), script};
}

Json npm_view(const fs::path& workspace, const std::vector<NpmPackage>& packages, const std::vector<std::string>& running) {
    Json sections = Json::array();
    for (const auto& p : packages) {
        Json items = Json::array();
        for (const auto& [script, cmd] : p.scripts) {
            const std::string id = script_item_id(workspace, p.dir, script);
            const bool on = std::find(running.begin(), running.end(), id) != running.end();
            items.push_back({{"id", id},
                             {"label", script},
                             {"description", cmd},
                             {"icon", on ? "activity" : "play"},
                             {"decoration", on ? "▶" : ""},
                             {"actions", on ? Json::array({{{"id", "stop"}, {"title", "Arrêter"}, {"icon", "stop"}}})
                                            : Json::array({{{"id", "run"}, {"title", "Lancer"}, {"icon", "play"}}})}});
        }
        const std::string install_id = script_item_id(workspace, p.dir, "");
        const bool installing = std::find(running.begin(), running.end(), install_id) != running.end();
        items.push_back({{"id", install_id},
                         {"label", installing ? "npm install…" : "npm install"},
                         {"description", "Installer les dépendances"},
                         {"icon", "extensions"},
                         {"actions", Json::array({{{"id", "install"}, {"title", "Installer"}, {"icon", "build"}}})}});
        std::error_code ec;
        auto rel = fs::relative(p.dir, workspace, ec);
        const std::string where = ec || rel == "." ? std::string() : " · " + path_to_utf8(rel);
        sections.push_back({{"title", p.name + where}, {"items", items}});
    }
    return Json{{"view", "npm.scripts"},
                {"actions", Json::array({{{"id", "refresh"}, {"title", "Actualiser"}, {"icon", "refresh"}}})},
                {"empty", "Aucun package.json dans le projet."},
                {"sections", sections}};
}

}  // namespace eu::tsmod
