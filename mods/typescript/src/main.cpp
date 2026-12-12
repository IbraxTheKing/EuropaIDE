// Mod JavaScript et TypeScript d'EuropaIDE (com.europaide.typescript).
//
//  - Serveur de langage : compilateur natif TypeScript 7 (`tsc --lsp
//    --stdio`), telecharge depuis le registre npm au premier document JS/TS
//    (pas besoin de Node.js). Il sert JavaScript, TypeScript, JSX et TSX :
//    completion, diagnostics, survol, definition, references, renommage,
//    corrections rapides, imports et formatage.
//  - Execution (Ctrl+F5) : Node.js et resources/debug/run-adapter.js ; une
//    page HTML s'ouvre dans le navigateur.
//  - Debogage (F5) : js-debug de VS Code, telecharge au premier debogage,
//    derriere resources/debug/js-debug-proxy.js.
//  - Vue « Scripts npm » : scripts des package.json du projet, lances en
//    arriere-plan, sortie dans le panneau Sortie.

#include <atomic>
#include <fstream>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include "europa/base/path.hpp"
#include "europa/modsdk/mod.hpp"
#include "europa/process/process.hpp"
#include "node_tools.hpp"
#include "ts_setup.hpp"

namespace fs = std::filesystem;
using eu::Json;
using namespace eu::tsmod;
namespace nt = eu::nodetools;

namespace {

class TsMod {
public:
    explicit TsMod(eu::modsdk::Mod& mod) : mod_(mod) {}

    // ── Serveur de langage ──

    void ensure_server() {
        if (server_ready_ || server_failed_) return;
        const std::string title = "TypeScript : préparation du serveur de langage";
        bool shown = false;
        try {
            fs::path tsc;
            if (auto p = mod_.setting("tscPath"); !p.empty()) {
                tsc = eu::path_from_utf8(p);
                if (!fs::exists(tsc)) throw std::runtime_error("tscPath introuvable : " + p);
            } else {
                const std::string version = mod_.setting("typescriptVersion", std::string(kTypeScriptVersion));
                const fs::path dir = components() / "typescript" / version;
                tsc = tsc_in(dir, nt::kWindows);
                if (!fs::exists(tsc)) {
                    require_auto_install("TypeScript");
                    mod_.progress("typescript", title, false);
                    mod_.set_status(Json{{"id", "typescript.setup"}, {"text", "TypeScript : installation…"}, {"icon", "build"}});
                    shown = true;
                    download_extract(typescript_download(platform(), version), dir, "TypeScript " + version);
                    if (!fs::exists(tsc)) throw std::runtime_error("tsc absent de l'archive de TypeScript " + version);
#ifndef _WIN32
                    fs::permissions(tsc, fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec, fs::perm_options::add);
#endif
                }
            }
            mod_.register_language_server(language_server(tsc));
            server_ready_ = true;
            mod_.log("Serveur TypeScript prêt : " + eu::path_to_utf8(tsc));
        } catch (const std::exception& e) {
            server_failed_ = true;
            mod_.show_message("error", std::string("TypeScript : ") + e.what());
        }
        if (shown) {
            mod_.progress("typescript", title, true);
            mod_.set_status(Json{{"id", "typescript.setup"}, {"text", ""}});
        }
    }

    void retry() {
        server_ready_ = false;
        server_failed_ = false;
        ensure_server();
    }

    // ── Execution et debogage ──

    Json resolve_debug(const Json& p) {
        const fs::path program = eu::path_from_utf8(p.value("path", std::string()));
        if (program.empty()) throw std::runtime_error("Ouvrez le fichier JavaScript, TypeScript ou HTML à lancer.");
        const auto kind = runnable_kind(program);
        if (!kind) {
            throw std::runtime_error(eu::path_to_utf8(program.filename()) +
                                     " ne peut pas être lancé directement par Node.js (JSX/TSX : passez par un script npm, par exemple « dev »).");
        }
        const bool no_debug = p.value("noDebug", false) || *kind == "html";
        const fs::path node = ensure_node();
        LaunchInput in;
        in.node = node;
        in.program = program;
        in.cwd = project_dir_for(program);
        in.runtime_args = node_runtime_args(program, nt::node_major_of(node));
        in.open_in_browser = *kind == "html";
        if (no_debug) {
            in.adapter_script = mod_.mod_dir() / "resources" / "debug" / "run-adapter.js";
        } else {
            in.adapter_script = mod_.mod_dir() / "resources" / "debug" / "js-debug-proxy.js";
            in.js_debug_server = ensure_js_debug();
        }
        return launch_config(in);
    }

    // ── Scripts npm ──

    void refresh_scripts() {
        packages_ = find_npm_packages(mod_.workspace());
        publish();
    }

    void publish() {
        std::vector<std::string> running;
        {
            std::lock_guard lock(tasks_mutex_);
            for (const auto& [id, t] : tasks_) running.push_back(id);
        }
        mod_.update_view("npm.scripts", npm_view(mod_.workspace(), packages_, running));
    }

    void on_view_action(const eu::modsdk::ViewAction& a) {
        try {
            if (a.action == "refresh") return refresh_scripts();
            auto target = parse_script_item(mod_.workspace(), a.item);
            if (!target) return;
            const auto& [dir, script] = *target;
            if (a.action == "open") return mod_.open_file(dir / "package.json", script_line(dir / "package.json", script));
            if (a.action == "stop") return stop_task(a.item);
            if (a.action == "run") return start_task(a.item, dir, {"run", script}, "npm run " + script);
            if (a.action == "install") return start_task(a.item, dir, {"install"}, "npm install");
        } catch (const std::exception& e) {
            mod_.show_message("error", std::string("npm : ") + e.what());
        }
    }

    void install_root() {
        start_task(script_item_id(mod_.workspace(), mod_.workspace(), ""), mod_.workspace(), {"install"}, "npm install");
    }

    void stop_all() {
        std::lock_guard lock(tasks_mutex_);
        for (auto& [id, t] : tasks_) {
            if (t->child) t->child->kill();
        }
    }

    void shutdown() {
        stop_all();
        std::vector<std::thread> threads;
        {
            std::lock_guard lock(tasks_mutex_);
            threads.swap(threads_);
        }
        for (auto& t : threads) {
            if (t.joinable()) t.join();
        }
    }

private:
    struct Task {
        std::unique_ptr<eu::process::Child> child;
        std::atomic<bool> stopped{false};
    };

    std::string platform() const { return mod_.init().value("platform", std::string("linux-x64")); }

    fs::path components() const {
        const auto dir_setting = mod_.setting("componentsDir");
        return dir_setting.empty() ? nt::default_components_dir() : eu::path_from_utf8(dir_setting);
    }

    void require_auto_install(const std::string& what) const {
        if (mod_.setting("autoInstall", "true") == "false") {
            throw std::runtime_error(what + " est absent et l'installation automatique est désactivée.");
        }
    }

    nt::Output out() {
        return [this](const std::string& t) { mod_.output(t); };
    }

    // Telecharge `d` et l'extrait dans `dir` (remplace).
    void download_extract(const Download& d, const fs::path& dir, const std::string& what) {
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir);
        const fs::path file = dir / d.file;
        mod_.output("Téléchargement de " + what + " : " + d.url);
        nt::run_checked("curl", {"-fsSL", "--retry", "3", "-o", eu::path_to_utf8(file), d.url}, dir, "téléchargement de " + what, out());
        nt::run_checked("tar", {"-xzf", eu::path_to_utf8(file), "-C", eu::path_to_utf8(dir)}, dir, "extraction de " + what, out());
        fs::remove(file, ec);
    }

    fs::path ensure_node() {
        std::lock_guard lock(setup_mutex_);
        fs::path node = nt::find_node(components(), mod_.setting("nodePath"), kMinNodeMajor);
        if (!node.empty()) return node;
        require_auto_install("Node.js 22 ou plus");
        const std::string title = "Node.js : installation";
        mod_.progress("typescript.node", title, false);
        try {
            node = nt::install_node(components(), platform(), out());
        } catch (...) {
            mod_.progress("typescript.node", title, true);
            throw;
        }
        mod_.progress("typescript.node", title, true);
        return node;
    }

    fs::path ensure_js_debug() {
        std::lock_guard lock(setup_mutex_);
        if (auto p = mod_.setting("jsDebugPath"); !p.empty()) {
            const auto path = eu::path_from_utf8(p);
            if (!fs::exists(path)) throw std::runtime_error("jsDebugPath introuvable : " + p);
            return path;
        }
        const std::string version = mod_.setting("jsDebugVersion", std::string(kJsDebugVersion));
        const fs::path dir = components() / "js-debug" / version;
        const fs::path server = js_debug_server_in(dir);
        if (fs::exists(server)) return server;
        require_auto_install("js-debug");
        const std::string title = "js-debug : installation du débogueur JavaScript";
        mod_.progress("typescript.jsdebug", title, false);
        try {
            download_extract(js_debug_download(version), dir, "js-debug " + version);
        } catch (...) {
            mod_.progress("typescript.jsdebug", title, true);
            throw;
        }
        mod_.progress("typescript.jsdebug", title, true);
        if (!fs::exists(server)) throw std::runtime_error("dapDebugServer.js absent de l'archive de js-debug " + version);
        return server;
    }

    // Dossier du package.json le plus proche (dans le projet), sinon celui
    // du fichier.
    fs::path project_dir_for(const fs::path& file) const {
        const fs::path ws = mod_.workspace();
        for (fs::path d = file.parent_path(); !d.empty(); d = d.parent_path()) {
            if (fs::exists(d / "package.json")) return d;
            if (d == ws || d == d.parent_path()) break;
        }
        return file.parent_path();
    }

    static int script_line(const fs::path& package_json, const std::string& script) {
        if (script.empty()) return 0;
        std::ifstream in(package_json);
        std::string line;
        const std::string needle = "\"" + script + "\"";
        for (int n = 1; std::getline(in, line); ++n) {
            if (line.find(needle) != std::string::npos) return n;
        }
        return 0;
    }

    void start_task(const std::string& id, const fs::path& dir, std::vector<std::string> npm_args, const std::string& title) {
        {
            std::lock_guard lock(tasks_mutex_);
            if (tasks_.contains(id)) {
                mod_.show_message("warning", title + " est déjà en cours.");
                return;
            }
        }
        const fs::path node = ensure_node();
        auto [program, args] = nt::npm_command(node);
        args.insert(args.end(), npm_args.begin(), npm_args.end());
        eu::process::Spec spec{program, args, dir, {{"PATH", nt::path_with_node(node)}, {"FORCE_COLOR", "0"}}};
        if (nt::kWindows && (program.extension() == ".cmd" || program.extension() == ".bat")) {
            spec.args.insert(spec.args.begin(), eu::path_to_utf8(program));
            spec.args.insert(spec.args.begin(), "/c");
            spec.program = "cmd.exe";
        }
        auto child = eu::process::Child::spawn(spec);
        if (!child) throw std::runtime_error(title + " : lancement impossible (" + child.error().message() + ")");
        (*child)->close_stdin();
        auto task = std::make_shared<Task>();
        task->child = std::move(*child);
        {
            std::lock_guard lock(tasks_mutex_);
            tasks_[id] = task;
        }
        std::error_code ec;
        auto rel = fs::relative(dir, mod_.workspace(), ec);
        const std::string where = ec || rel == "." ? std::string() : " (" + eu::path_to_utf8(rel) + ")";
        mod_.output("> " + title + where);
        publish();
        std::lock_guard lock(tasks_mutex_);
        threads_.emplace_back([this, id, task, title, where] {
            auto* c = task->child.get();
            std::thread err([this, c] { pump(c, false); });
            pump(c, true);
            err.join();
            const int code = c->wait();
            {
                std::lock_guard lock2(tasks_mutex_);
                tasks_.erase(id);
            }
            if (code == 0) {
                mod_.output(title + where + " : terminé.");
            } else {
                mod_.show_message("warning", title + where + " : arrêté (code " + std::to_string(code) + ").");
            }
            mod_.post([this] { refresh_scripts(); });
        });
    }

    void stop_task(const std::string& id) {
        std::lock_guard lock(tasks_mutex_);
        if (auto it = tasks_.find(id); it != tasks_.end() && it->second->child) {
            it->second->stopped = true;
            it->second->child->kill();
        }
    }

    void pump(eu::process::Child* c, bool out) {
        std::string pending;
        char buf[4096];
        for (;;) {
            const auto n = out ? c->read_stdout(buf, sizeof buf) : c->read_stderr(buf, sizeof buf);
            if (n == 0) break;
            pending.append(buf, n);
            std::size_t eol;
            while ((eol = pending.find('\n')) != std::string::npos) {
                std::string line = pending.substr(0, eol);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                mod_.output(line);
                pending.erase(0, eol + 1);
            }
        }
        if (!pending.empty()) mod_.output(pending);
    }

    eu::modsdk::Mod& mod_;
    bool server_ready_ = false;
    bool server_failed_ = false;
    std::mutex setup_mutex_;
    std::vector<NpmPackage> packages_;
    std::mutex tasks_mutex_;
    std::map<std::string, std::shared_ptr<Task>> tasks_;
    std::vector<std::thread> threads_;
};

bool is_js_ts(const std::string& language) {
    return language == "javascript" || language == "javascriptreact" || language == "typescript" || language == "typescriptreact";
}

}  // namespace

int main() {
    eu::modsdk::Mod mod;
    TsMod ts(mod);
    mod.on_initialized([&] {
        ts.ensure_server();
        ts.refresh_scripts();
    });
    mod.on_did_open([&](const fs::path&, const std::string& language) {
        if (is_js_ts(language)) ts.ensure_server();
    });
    mod.on_did_save([&](const fs::path& path) {
        if (path.filename() == "package.json") ts.refresh_scripts();
    });
    mod.on_view_opened([&](const std::string&) { ts.refresh_scripts(); });
    mod.on_view_action([&](const eu::modsdk::ViewAction& a) { ts.on_view_action(a); });
    mod.on_request("debug/resolve", [&](const Json& p) { return ts.resolve_debug(p); });
    mod.on_shutdown([&] { ts.shutdown(); });
    mod.command("typescript.setup", [&](const Json&) {
        ts.retry();
        return Json();
    });
    mod.command("npm.refresh", [&](const Json&) {
        ts.refresh_scripts();
        return Json();
    });
    mod.command("npm.install", [&](const Json&) {
        ts.install_root();
        return Json();
    });
    mod.command("npm.stopAll", [&](const Json&) {
        ts.stop_all();
        return Json();
    });
    return mod.run();
}
