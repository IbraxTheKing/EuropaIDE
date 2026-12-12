// Mod HTML, CSS et JSON d'EuropaIDE (com.europaide.web).
//
// Les serveurs de langage sont ceux de VS Code (paquet npm
// vscode-langservers-extracted), executes par Node.js. Au premier usage, le
// Mod les installe dans le dossier des composants de l'utilisateur, avec
// Node.js s'il n'est pas deja installe sur le systeme, puis les declare a
// l'hote, qui les lance a l'ouverture d'un document HTML, CSS ou JSON.
// La coloration syntaxique vient des grammaires du Mod (resources/grammars),
// lues directement par l'interface.

#include <filesystem>
#include <stdexcept>

#include "europa/base/path.hpp"
#include "europa/modsdk/mod.hpp"
#include "node_tools.hpp"
#include "web_setup.hpp"

namespace fs = std::filesystem;
using eu::Json;
using namespace eu::webmod;
using namespace eu::nodetools;

namespace {

class WebMod {
public:
    explicit WebMod(eu::modsdk::Mod& mod) : mod_(mod) {}

    // Prepare Node.js et les serveurs, puis les declare a l'hote (une fois ;
    // nouvelle tentative au prochain document apres un echec).
    void ensure_ready() {
        if (ready_ || failed_) return;
        const std::string title = "HTML/CSS/JSON : préparation des serveurs de langage";
        bool shown = false;
        try {
            const auto dir_setting = mod_.setting("componentsDir");
            const fs::path components = dir_setting.empty() ? default_components_dir() : eu::path_from_utf8(dir_setting);
            fs::path node = find_node(components, mod_.setting("nodePath"), kMinNodeMajor);
            fs::path package = servers_dir(components);
            if (node.empty() || !fs::exists(package / "bin" / "vscode-html-language-server")) {
                if (mod_.setting("autoInstall", "true") == "false") {
                    throw std::runtime_error(node.empty() ? "Node.js est introuvable et l'installation automatique est désactivée."
                                                          : "Serveurs de langage absents et installation automatique désactivée.");
                }
                mod_.progress("web", title, false);
                mod_.set_status(Json{{"id", "web.setup"}, {"text", "HTML/CSS/JSON : installation…"}, {"icon", "build"}});
                shown = true;
                const Output out = [this](const std::string& t) { mod_.output(t); };
                if (node.empty()) node = install_node(components, mod_.init().value("platform", std::string("linux-x64")), out);
                npm_install(node, components / std::string(kServersPackage) / std::string(kServersVersion),
                            {std::string(kServersPackage) + "@" + std::string(kServersVersion)}, out);
            }
            const fs::path schemas = mod_.mod_dir() / "resources" / "schemas";
            for (auto& server : language_servers(node, package, fs::exists(schemas) ? schemas : fs::path())) {
                mod_.register_language_server(std::move(server));
            }
            ready_ = true;
            mod_.log("Serveurs HTML, CSS et JSON prêts (node : " + eu::path_to_utf8(node) + ").");
        } catch (const std::exception& e) {
            failed_ = true;
            mod_.show_message("error", std::string("HTML/CSS/JSON : ") + e.what());
        }
        if (shown) {
            mod_.progress("web", title, true);
            mod_.set_status(Json{{"id", "web.setup"}, {"text", ""}});
        }
    }

    void retry() {
        failed_ = false;
        ready_ = false;
        ensure_ready();
    }

private:
    fs::path servers_dir(const fs::path& components) const {
        return components / std::string(kServersPackage) / std::string(kServersVersion) / "node_modules" / std::string(kServersPackage);
    }

    eu::modsdk::Mod& mod_;
    bool ready_ = false;
    bool failed_ = false;
};

}  // namespace

int main() {
    eu::modsdk::Mod mod;
    WebMod web(mod);
    // Active par un document HTML, CSS ou JSON (onLanguage:…).
    mod.on_initialized([&] { web.ensure_ready(); });
    mod.on_did_open([&](const fs::path&, const std::string&) { web.ensure_ready(); });
    mod.command("web.setup", [&](const Json&) {
        web.retry();
        return Json();
    });
    return mod.run();
}
