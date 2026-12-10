#include "web_setup.hpp"

#include <charconv>

#include "europa/base/path.hpp"
#include "europa/process/process.hpp"

namespace eu::webmod {

NodeArchive node_archive(std::string_view platform, std::string_view version) {
    const auto dash = platform.find('-');
    const std::string os(platform.substr(0, dash));
    const std::string arch(dash == std::string_view::npos ? "x64" : platform.substr(dash + 1));
    std::string node_os = os == "windows" ? "win" : os == "macos" ? "darwin" : "linux";
    std::string ext = os == "windows" ? "zip" : os == "macos" ? "tar.gz" : "tar.xz";
    const std::string folder = "node-v" + std::string(version) + "-" + node_os + "-" + arch;
    const std::string file = folder + "." + ext;
    return {"https://nodejs.org/dist/v" + std::string(version) + "/" + file, file, folder};
}

std::filesystem::path node_in(const std::filesystem::path& dist, bool windows) {
    return windows ? dist / "node.exe" : dist / "bin" / "node";
}

std::filesystem::path npm_cli_for(const std::filesystem::path& node, bool windows) {
    // Windows : <dist>/node.exe et <dist>/node_modules/npm ;
    // ailleurs : <prefix>/bin/node et <prefix>/lib/node_modules/npm.
    if (windows) return node.parent_path() / "node_modules" / "npm" / "bin" / "npm-cli.js";
    return node.parent_path().parent_path() / "lib" / "node_modules" / "npm" / "bin" / "npm-cli.js";
}

int node_major(std::string_view v) {
    while (!v.empty() && (v.front() == 'v' || v.front() == ' ')) v.remove_prefix(1);
    int major = 0;
    const auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), major);
    return ec == std::errc{} ? major : 0;
}

std::filesystem::path default_components_dir() {
#if defined(_WIN32)
    if (auto d = process::get_env("LOCALAPPDATA")) return path_from_utf8(*d) / "EuropaIDE" / "components";
#elif defined(__APPLE__)
    if (auto h = process::get_env("HOME")) return path_from_utf8(*h) / "Library" / "Application Support" / "EuropaIDE" / "components";
#else
    if (auto x = process::get_env("XDG_DATA_HOME"); x && !x->empty()) return path_from_utf8(*x) / "europaide" / "components";
    if (auto h = process::get_env("HOME")) return path_from_utf8(*h) / ".local" / "share" / "europaide" / "components";
#endif
    return std::filesystem::temp_directory_path() / "europaide-components";
}

Json language_servers(const std::filesystem::path& node, const std::filesystem::path& package_dir,
                      const std::filesystem::path& schemas_dir) {
    const auto bin = package_dir / "bin";
    const std::string node_path = path_to_utf8(node);
    auto server = [&](std::string id, Json languages, const char* script, Json init, Json settings) {
        return Json{{"id", std::move(id)},
                    {"languages", std::move(languages)},
                    {"command", node_path},
                    {"args", {path_to_utf8(bin / script), "--stdio"}},
                    {"initializationOptions", std::move(init)},
                    {"settings", std::move(settings)}};
    };
    const Json format{{"enable", true}};
    const Json css_settings{{"validate", true}, {"format", format}, {"completion", {{"triggerPropertyValueCompletion", true}}}};

    // Schemas des fichiers d'EuropaIDE (servis en file://, lus par le serveur).
    Json schemas = Json::array();
    if (!schemas_dir.empty()) {
        const auto uri = [&](const char* name) {
            const auto g = (schemas_dir / name).generic_u8string();
            std::string p(reinterpret_cast<const char*>(g.data()), g.size());
            return std::string(p.starts_with("/") ? "file://" : "file:///") + p;
        };
        schemas.push_back({{"fileMatch", {"mod.json"}}, {"url", uri("mod.schema.json")}});
        schemas.push_back({{"fileMatch", {"*.edition.json"}}, {"url", uri("edition.schema.json")}});
    }

    Json out = Json::array();
    out.push_back(server("html", {"html"}, "vscode-html-language-server",
                         {{"provideFormatter", true}, {"embeddedLanguages", {{"css", true}, {"javascript", true}}}},
                         {{"html", {{"format", {{"enable", true}, {"wrapLineLength", 120}}}, {"suggest", {{"html5", true}}},
                                    {"validate", {{"scripts", true}, {"styles", true}}}, {"autoClosingTags", true}}},
                          {"css", css_settings},
                          {"javascript", {{"validate", {{"enable", true}}}}}}));
    out.push_back(server("css", {"css", "scss", "less"}, "vscode-css-language-server", {{"provideFormatter", true}},
                         {{"css", css_settings}, {"scss", css_settings}, {"less", css_settings}}));
    out.push_back(server("json", {"json", "jsonc"}, "vscode-json-language-server",
                         {{"provideFormatter", true}, {"handledSchemaProtocols", {"file"}}},
                         {{"json", {{"validate", {{"enable", true}}}, {"format", format}, {"schemas", schemas}}}}));
    return out;
}

}  // namespace eu::webmod
