#include "web_setup.hpp"

#include "europa/base/path.hpp"

namespace eu::webmod {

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
