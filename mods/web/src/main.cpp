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
#include "europa/process/process.hpp"
#include "web_setup.hpp"

namespace fs = std::filesystem;
using eu::Json;
using namespace eu::webmod;

namespace {

#ifdef _WIN32
constexpr bool kWindows = true;
#else
constexpr bool kWindows = false;
#endif

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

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
            fs::path node = find_node(components);
            fs::path package = servers_dir(components);
            if (node.empty() || !fs::exists(package / "bin" / "vscode-html-language-server")) {
                if (mod_.setting("autoInstall", "true") == "false") {
                    throw std::runtime_error(node.empty() ? "Node.js est introuvable et l'installation automatique est désactivée."
                                                          : "Serveurs de langage absents et installation automatique désactivée.");
                }
                mod_.progress("web", title, false);
                mod_.set_status(Json{{"id", "web.setup"}, {"text", "HTML/CSS/JSON : installation…"}, {"icon", "build"}});
                shown = true;
                if (node.empty()) node = install_node(components);
                install_servers(node, components);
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

    // node : parametre « nodePath », copie installee par le Mod, puis celle
    // du systeme si elle est assez recente.
    fs::path find_node(const fs::path& components) {
        if (auto p = mod_.setting("nodePath"); !p.empty()) {
            const auto path = eu::path_from_utf8(p);
            if (!fs::exists(path)) throw std::runtime_error("nodePath introuvable : " + p);
            return path;
        }
        const auto local = node_in(components / "node" / std::string(kNodeVersion), kWindows);
        if (fs::exists(local)) return local;
        if (auto system = eu::process::find_executable("node")) {
            auto v = eu::process::run({*system, {"--version"}, {}, {}});
            if (v && v->exit_code == 0 && node_major(v->out) >= kMinNodeMajor) return *system;
        }
        return {};
    }

    fs::path install_node(const fs::path& components) {
        const auto archive = node_archive(mod_.init().value("platform", std::string("linux-x64")), kNodeVersion);
        const fs::path dir = components / "node";
        fs::create_directories(dir);
        const fs::path file = dir / archive.file;
        mod_.output("Téléchargement de Node.js " + std::string(kNodeVersion) + " : " + archive.url);
        run_checked({"curl", {"-fsSL", "--retry", "3", "-o", eu::path_to_utf8(file), archive.url}, dir, {}}, "téléchargement de Node.js");
        mod_.output("Extraction de " + archive.file);
        // tar sait lire .zip sous Windows (bsdtar, Windows 10 et suivants).
        run_checked({"tar", {"-xf", eu::path_to_utf8(file), "-C", eu::path_to_utf8(dir)}, dir, {}}, "extraction de Node.js");
        std::error_code ec;
        fs::remove(file, ec);
        const fs::path target = dir / std::string(kNodeVersion);
        fs::remove_all(target, ec);
        fs::rename(dir / archive.folder, target, ec);
        if (ec) throw std::runtime_error("installation de Node.js : " + ec.message());
        return node_in(target, kWindows);
    }

    void install_servers(const fs::path& node, const fs::path& components) {
        const fs::path prefix = components / std::string(kServersPackage) / std::string(kServersVersion);
        fs::create_directories(prefix);
        const std::string spec = std::string(kServersPackage) + "@" + std::string(kServersVersion);
        mod_.output("Installation de " + spec + " avec npm");
        std::vector<std::string> npm_args{"install", "--no-audit", "--no-fund", "--omit=dev", "--prefix", eu::path_to_utf8(prefix), spec};
        eu::process::Spec s;
        const fs::path cli = npm_cli_for(node, kWindows);
        if (fs::exists(cli)) {
            s.program = node;
            s.args = {eu::path_to_utf8(cli)};
            s.args.insert(s.args.end(), npm_args.begin(), npm_args.end());
        } else if (auto npm = eu::process::find_executable("npm")) {
            s.program = *npm;
            s.args = npm_args;
        } else {
            throw std::runtime_error("npm est introuvable à côté de " + eu::path_to_utf8(node));
        }
        s.cwd = prefix;
        // npm lance node pour les scripts : il doit etre dans le PATH.
        auto path = eu::process::get_env("PATH").value_or("");
        s.env = {{"PATH", eu::path_to_utf8(node.parent_path()) + (kWindows ? ";" : ":") + path}};
        run_checked(s, "installation des serveurs de langage");
    }

    void run_checked(const eu::process::Spec& spec, const std::string& what) {
        auto r = eu::process::run(spec);
        if (!r) {
            throw std::runtime_error(what + " : " + r.error().message() +
                                     (r.error().code() == eu::ErrorCode::NotFound ? " (installez-le ou installez Node.js vous-même)" : ""));
        }
        const auto text = trim(r->out + r->err);
        if (!text.empty()) mod_.output(text);
        if (r->exit_code != 0) throw std::runtime_error(what + " en échec (code " + std::to_string(r->exit_code) + ")");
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
