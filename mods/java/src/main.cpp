// Mod Java et Kotlin d'EuropaIDE (com.europaide.java).
//
//  - Serveurs de langage : Eclipse JDT LS (Java, import Maven et Gradle) avec
//    le greffon java-debug, et le serveur Kotlin de JetBrains, telecharges
//    au premier usage avec un JDK si besoin.
//  - Vue « Projets Maven et Gradle » : modules, taches, creation de projets,
//    modules, packages et classes (package deduit du dossier).
//  - Debogage : debug/resolve demande a JDT LS la classe principale, le
//    classpath et un port java-debug, puis l'hote lance ce meme executable
//    en pont (--dap-bridge) vers ce port.
//  - UML : diagramme de classes lu depuis le code (uml.extract), code genere
//    depuis le diagramme (uml.generate), export PlantUML.

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <atomic>
#include <cstdlib>
#include <map>
#include <optional>
#include <utility>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>

#include "build_tools.hpp"
#include "codegen.hpp"
#include "dap_bridge.hpp"
#include "generate.hpp"
#include "europa/base/path.hpp"
#include "europa/modsdk/mod.hpp"
#include "europa/process/process.hpp"
#include "java_setup.hpp"
#include "uml.hpp"
#include "uml_editor.hpp"

namespace fs = std::filesystem;
using eu::Json;
using namespace eu::javamod;

namespace {

#ifdef _WIN32
constexpr bool kWindows = true;
#else
constexpr bool kWindows = false;
#endif

constexpr const char* kView = "java.projects";

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    while (!s.empty() && (s.front() == ' ' || s.front() == '\n')) s.erase(0, 1);
    return s;
}

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

void write_file(const fs::path& p, const std::string& text) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("écriture impossible : " + eu::path_to_utf8(p));
    out << text;
}

bool same_path(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    if (fs::equivalent(a, b, ec)) return true;
    auto norm = [](const fs::path& p) {
        auto s = generic_utf8(p.lexically_normal());
        if (kWindows) {
            for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return s;
    };
    return norm(a) == norm(b);
}

Language language_of_path(const std::string& path) {
    return path.ends_with(".kt") || path.ends_with(".kts") ? Language::Kotlin : Language::Java;
}

class JavaMod {
public:
    explicit JavaMod(eu::modsdk::Mod& mod) : mod_(mod) {}

    // ── Installation et serveurs ──

    fs::path components() const {
        const auto d = mod_.setting("componentsDir");
        return d.empty() ? default_components_dir() : eu::path_from_utf8(d);
    }

    bool auto_install() const { return mod_.setting("autoInstall", "true") != "false"; }

    void run_checked(const eu::process::Spec& spec, const std::string& what) {
        auto r = eu::process::run(spec);
        if (!r) throw std::runtime_error(what + " : " + r.error().message());
        const auto text = trim(r->out + r->err);
        if (!text.empty()) mod_.output(text);
        if (r->exit_code != 0) throw std::runtime_error(what + " en échec (code " + std::to_string(r->exit_code) + ")");
    }

    void download(const std::string& url, const fs::path& file, const std::string& what) {
        fs::create_directories(file.parent_path());
        mod_.output("Téléchargement de " + what + " : " + url);
        run_checked({"curl", {"-fsSL", "--retry", "3", "-o", eu::path_to_utf8(file), url}, file.parent_path(), {}}, "téléchargement de " + what);
    }

    void extract(const fs::path& archive, const fs::path& dir, const std::string& what) {
        fs::create_directories(dir);
        // tar lit aussi les .zip sous Windows 10+ et macOS (bsdtar).
        run_checked({"tar", {"-xf", eu::path_to_utf8(archive), "-C", eu::path_to_utf8(dir)}, dir, {}}, "extraction de " + what);
        std::error_code ec;
        fs::remove(archive, ec);
    }

    static int major_of(const fs::path& java) {
        auto r = eu::process::run({java, {"-version"}, {}, {}});
        if (!r || r->exit_code != 0) return 0;
        return java_major(r->err + r->out);
    }

    // Java qui executera JDT LS : le plus recent des candidats.
    std::pair<fs::path, int> find_runtime() {
        std::vector<fs::path> candidates;
        if (auto h = mod_.setting("javaHome"); !h.empty()) candidates.push_back(java_in(eu::path_from_utf8(h), kWindows));
        if (auto h = eu::process::get_env("JAVA_HOME"); h && !h->empty()) candidates.push_back(java_in(eu::path_from_utf8(*h), kWindows));
        if (auto j = eu::process::find_executable("java")) candidates.push_back(*j);
        const auto local = find_jdk_home(components() / "jdk" / std::to_string(kTemurinMajor), kWindows);
        if (!local.empty()) candidates.push_back(java_in(local, kWindows));
        std::pair<fs::path, int> best{{}, 0};
        for (const auto& c : candidates) {
            if (c.empty()) continue;
            const int m = major_of(c);
            if (m > best.second) best = {c, m};
        }
        return best;
    }

    fs::path install_jdk(int major = kTemurinMajor) {
        const auto platform = mod_.init().value("platform", std::string("linux-x64"));
        const fs::path dir = components() / "jdk";
        fs::create_directories(dir);
        const fs::path archive = dir / (kWindows ? "temurin.zip" : "temurin.tar.gz");
        const std::string url = temurin_url(platform, major);
        mod_.output("Téléchargement d'un JDK Temurin " + std::to_string(major) + " : " + url);
        run_checked({"curl", {"-fsSL", "-L", "--retry", "3", "-o", eu::path_to_utf8(archive), url}, dir, {}}, "téléchargement du JDK");
        const fs::path target = dir / std::to_string(major);
        std::error_code ec;
        fs::remove_all(target, ec);
        extract(archive, target, "JDK");
        const auto home = find_jdk_home(target, kWindows);
        if (home.empty()) throw std::runtime_error("JDK introuvable après extraction dans " + eu::path_to_utf8(target));
        return java_in(home, kWindows);
    }

    // Prepare JDT LS et java-debug puis les declare a l'hote.
    void ensure_java() {
        if (java_ready_ || java_failed_) return;
        const std::string title = "Java : préparation du serveur de langage";
        bool shown = false;
        auto show = [&] {
            if (shown) return;
            shown = true;
            mod_.progress("java", title, false);
            mod_.set_status(Json{{"id", "java.status"}, {"text", "Java : installation…"}, {"icon", "build"}});
        };
        try {
            auto [java, major] = find_runtime();
            if (major < 21) {
                if (!auto_install()) throw std::runtime_error("Java 21 ou plus est introuvable (paramètre javaHome) et l'installation automatique est désactivée.");
                show();
                java = install_jdk();
                major = major_of(java);
            }
            const auto release = jdtls_for(major);
            if (!release) throw std::runtime_error("Java " + std::to_string(major) + " est trop ancien pour JDT LS (21 minimum).");
            const fs::path jdtls = components() / "jdtls" / release->version;
            if (!fs::exists(jdtls / "plugins")) {
                if (!auto_install()) throw std::runtime_error("JDT LS absent et installation automatique désactivée.");
                show();
                const fs::path archive = components() / "jdtls" / ("jdtls-" + release->version + ".tar.gz");
                download(jdtls_url(*release), archive, "Eclipse JDT LS " + release->version);
                extract(archive, jdtls, "JDT LS");
            }
            const fs::path debug_jar = components() / "java-debug" / std::string(kJavaDebugVersion) /
                                       ("com.microsoft.java.debug.plugin-" + std::string(kJavaDebugVersion) + ".jar");
            if (!fs::exists(debug_jar) && auto_install()) {
                show();
                download(java_debug_url(), debug_jar, "java-debug " + std::string(kJavaDebugVersion));
            }
            const auto platform = mod_.init().value("platform", std::string("linux-x64"));
            const fs::path data = components() / "jdtls-data" / workspace_hash(mod_.workspace());
            fs::create_directories(data);
            Json settings = jdtls_settings(mod_.settings().value("jdtls", Json::object()));
            if (const auto jdk = project_jdk()) {
                apply_project_jdk(settings, *jdk);
                mod_.log("JDK du projet : Java " + jdk->version + " (" + eu::path_to_utf8(jdk->home) + ")");
            }
            std::vector<fs::path> bundles;
            if (fs::exists(debug_jar)) bundles.push_back(debug_jar);
            Json server{{"id", "jdtls"},
                        {"languages", {"java"}},
                        {"command", eu::path_to_utf8(java)},
                        {"args", jdtls_args(jdtls, jdtls / jdtls_config_dir(platform), data)},
                        {"initializationOptions", jdtls_initialization_options(mod_.workspace(), bundles, settings)},
                        {"settings", settings},
                        // Analyse de tout l'espace de travail sans attendre
                        // l'ouverture d'un fichier : erreurs de tous les
                        // fichiers dans « Problemes », pom.xml compris.
                        {"start", true}};
            mod_.register_language_server(std::move(server));
            java_ready_ = true;
            debug_available_ = !bundles.empty();
            mod_.log("JDT LS " + release->version + " prêt (Java " + std::to_string(major) + " : " + eu::path_to_utf8(java) + ").");
            mod_.set_status(Json{{"id", "java.status"}, {"text", "Java : démarrage…"}, {"icon", "code"}, {"command", "java.refreshProjects"}});
            update_jdk_status();
        } catch (const std::exception& e) {
            java_failed_ = true;
            mod_.show_message("error", std::string("Java : ") + e.what());
            mod_.set_status(Json{{"id", "java.status"}, {"text", ""}});
        }
        if (shown) mod_.progress("java", title, true);
    }

    // Version du serveur Kotlin : parametre kotlinServerVersion, sinon la
    // derniere publiee (les builds expirent), sinon celle deja installee la
    // plus recente, sinon la version de repli.
    std::string kotlin_version() {
        if (auto v = mod_.setting("kotlinServerVersion"); !v.empty()) return v;
        if (auto_install()) {
            auto r = eu::process::run({"curl",
                                       {"-fsSL", "-m", "10", "-H", "Accept: application/vnd.github+json",
                                        "https://api.github.com/repos/Kotlin/kotlin-lsp/releases/latest"},
                                       {},
                                       {}});
            if (r && r->exit_code == 0) {
                if (auto v = kotlin_version_from_release(r->out); !v.empty()) return v;
            }
            mod_.log("Kotlin : dernière version introuvable (réseau ?), version installée utilisée.");
        }
        std::string best;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(components() / "kotlin-lsp", ec)) {
            const auto name = e.path().filename().string();
            if (e.is_directory(ec) && !name.empty() && std::isdigit(static_cast<unsigned char>(name[0])) && name > best) best = name;
        }
        return best.empty() ? std::string(kKotlinServerVersion) : best;
    }

    void ensure_kotlin() {
        if (kotlin_ready_ || kotlin_failed_ || mod_.setting("kotlin", "true") == "false") return;
        const std::string title = "Kotlin : préparation du serveur de langage";
        bool shown = false;
        try {
            const std::string version = kotlin_version();
            const fs::path dir = components() / "kotlin-lsp" / version;
            fs::path launcher = fs::exists(dir) ? find_kotlin_launcher(dir, kWindows) : fs::path();
            if (launcher.empty()) {
                if (!auto_install()) throw std::runtime_error("serveur Kotlin absent et installation automatique désactivée.");
                shown = true;
                mod_.progress("kotlin", title, false);
                const auto platform = mod_.init().value("platform", std::string("linux-x64"));
                const std::string url = kotlin_server_url(platform, version);
                const fs::path archive = components() / "kotlin-lsp" / url.substr(url.rfind('/') + 1);
                download(url, archive, "Kotlin LSP " + version);
                std::error_code ec;
                fs::remove_all(dir, ec);
                extract(archive, dir, "Kotlin LSP");
                launcher = find_kotlin_launcher(dir, kWindows);
                if (launcher.empty()) throw std::runtime_error("lanceur du serveur Kotlin introuvable dans " + eu::path_to_utf8(dir));
                // Anciennes versions (expirees) : supprimees.
                for (const auto& e : fs::directory_iterator(components() / "kotlin-lsp", ec)) {
                    if (e.is_directory(ec) && e.path() != dir) fs::remove_all(e.path(), ec);
                }
            }
            if (!kWindows) {
                std::error_code ec;
                fs::permissions(launcher, fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec, fs::perm_options::add, ec);
            }
            Json args = Json::array();
            const Json user_args = mod_.settings().value("kotlinServerArgs", Json());
            if (user_args.is_array()) {
                args = user_args;
            } else {
                args.push_back("--stdio");
            }
            std::string command = eu::path_to_utf8(launcher);
            if (kWindows && (launcher.extension() == ".bat" || launcher.extension() == ".cmd")) {
                args.insert(args.begin(), command);
                args.insert(args.begin(), "/c");
                command = "cmd.exe";
            }
            mod_.register_language_server(Json{{"id", "kotlin"}, {"languages", {"kotlin"}}, {"command", command}, {"args", args}, {"start", true}});
            kotlin_ready_ = true;
            mod_.log("Serveur Kotlin prêt : " + eu::path_to_utf8(launcher));
        } catch (const std::exception& e) {
            kotlin_failed_ = true;
            mod_.show_message("error", std::string("Kotlin : ") + e.what());
        }
        if (shown) mod_.progress("kotlin", title, true);
    }

    void on_document(const fs::path& path, const std::string& language) {
        if (language == "java") ensure_java();
        if (language == "kotlin" && path.extension() == ".kt") ensure_kotlin();
    }

    // Un fichier d'extension `ext` dans l'espace de travail (hors build/,
    // target/, node_modules/, dossiers caches ; profondeur limitee).
    bool workspace_has(std::string_view ext) const {
        std::error_code ec;
        fs::recursive_directory_iterator it(mod_.workspace(), fs::directory_options::skip_permission_denied, ec), end;
        int seen = 0;
        for (; it != end && seen < 20000; it.increment(ec), ++seen) {
            if (ec) break;
            const auto name = it->path().filename().string();
            if (it->is_directory(ec)) {
                if (it.depth() > 8 || name.starts_with(".") || name == "build" || name == "target" || name == "node_modules" || name == "out") it.disable_recursion_pending();
                continue;
            }
            if (it->path().extension() == ext) return true;
        }
        return false;
    }

    // ── JDK du projet ──

    // JDK choisi pour ce projet (.europaide/settings.json, « projectJdk »).
    std::optional<JdkInfo> project_jdk() const {
        const std::string home = project_jdk_override_ ? *project_jdk_override_ : mod_.setting("projectJdk");
        if (home.empty()) return std::nullopt;
        return read_jdk(eu::path_from_utf8(home), kWindows);
    }

    // JDK installes sur la machine, du plus recent au plus ancien.
    Json list_jdks() {
        std::vector<fs::path> homes;
        auto add_dir_children = [&](const fs::path& dir) {
            std::error_code ec;
            if (!fs::is_directory(dir, ec)) return;
            for (const auto& e : fs::directory_iterator(dir, ec)) {
                if (e.is_directory(ec)) homes.push_back(e.path());
            }
        };
        if (auto h = mod_.setting("javaHome"); !h.empty()) homes.push_back(eu::path_from_utf8(h));
        if (auto h = eu::process::get_env("JAVA_HOME"); h && !h->empty()) homes.push_back(eu::path_from_utf8(*h));
        if (auto j = eu::process::find_executable("java")) {
            std::error_code ec;
            const auto real = fs::canonical(*j, ec);
            homes.push_back((ec ? *j : real).parent_path().parent_path());
        }
        add_dir_children(components() / "jdk");
        const auto user_home = eu::process::get_env(kWindows ? "USERPROFILE" : "HOME").value_or("");
        std::vector<fs::path> program_files;
        for (const char* var : {"ProgramFiles", "ProgramW6432", "ProgramFiles(x86)"}) {
            if (auto v = eu::process::get_env(var); v && !v->empty()) program_files.push_back(eu::path_from_utf8(*v));
        }
        const auto platform = mod_.init().value("platform", std::string("linux-x64"));
        for (const auto& d : jdk_search_dirs(platform, eu::path_from_utf8(user_home), program_files)) {
            if (platform.starts_with("macos") && d == fs::path("/opt/homebrew/opt")) {
                std::error_code ec;
                for (const auto& e : fs::directory_iterator(d, ec)) {
                    if (e.path().filename().string().starts_with("openjdk")) homes.push_back(e.path() / "libexec" / "openjdk.jdk");
                }
                continue;
            }
            add_dir_children(d);
        }
        std::vector<JdkInfo> found;
        std::vector<fs::path> seen;
        for (const auto& h : homes) {
            auto info = read_jdk(h, kWindows);
            if (!info) {
                // Archive extraite dans un sous-dossier (components/jdk/21/jdk-21…).
                const auto inner = find_jdk_home(h, kWindows);
                if (!inner.empty() && inner != h) info = read_jdk(inner, kWindows);
            }
            if (!info) continue;
            std::error_code ec;
            auto key = fs::weakly_canonical(info->home, ec);
            if (ec) key = info->home;
            if (std::find(seen.begin(), seen.end(), key) != seen.end()) continue;
            seen.push_back(key);
            found.push_back(*info);
        }
        std::stable_sort(found.begin(), found.end(), [](const JdkInfo& a, const JdkInfo& b) { return a.major > b.major; });
        Json list = Json::array();
        for (const auto& j : found) {
            list.push_back(Json{{"home", eu::path_to_utf8(j.home)}, {"version", j.version}, {"major", j.major}, {"vendor", j.vendor}});
        }
        const auto current = project_jdk();
        return Json{{"jdks", list}, {"current", current ? eu::path_to_utf8(current->home) : std::string()}};
    }

    // Retient le JDK du projet dans .europaide/settings.json puis relance
    // JDT LS avec ce JDK (compilation, execution, Gradle).
    Json set_project_jdk(const std::string& home) {
        std::optional<JdkInfo> jdk;
        if (!home.empty()) {
            jdk = read_jdk(eu::path_from_utf8(home), kWindows);
            if (!jdk) throw std::runtime_error("aucun JDK dans " + home);
        }
        const fs::path file = mod_.workspace() / ".europaide" / "settings.json";
        Json root = Json::object();
        {
            std::ifstream in(file, std::ios::binary);
            if (in) {
                root = Json::parse(in, nullptr, false, true);
                if (!root.is_object()) throw std::runtime_error(eu::path_to_utf8(file) + " n'est pas un JSON valide");
            }
        }
        Json& mine = root["com.europaide.java"];
        if (!mine.is_object()) mine = Json::object();
        if (jdk) {
            mine["projectJdk"] = eu::path_to_utf8(jdk->home);
        } else {
            mine.erase("projectJdk");
        }
        fs::create_directories(file.parent_path());
        {
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            out << root.dump(2) << "\n";
            if (!out) throw std::runtime_error("écriture impossible : " + eu::path_to_utf8(file));
        }
        project_jdk_override_ = jdk ? eu::path_to_utf8(jdk->home) : std::string();
        update_jdk_status();
        if (java_ready_ || java_failed_) {
            mod_.output(jdk ? "JDK du projet : Java " + jdk->version + ", redémarrage du serveur Java…" : "JDK du projet : par défaut, redémarrage du serveur Java…");
            java_ready_ = java_failed_ = false;
            projects_refreshed_after_ready_ = false;
            ensure_java();
        }
        return Json{{"home", jdk ? eu::path_to_utf8(jdk->home) : std::string()}, {"version", jdk ? jdk->version : std::string()}};
    }

    Json download_jdk(int major) {
        if (major < 8 || major > 40) throw std::runtime_error("version de Java inconnue : " + std::to_string(major));
        mod_.progress("jdk", "Téléchargement du JDK " + std::to_string(major), false);
        fs::path java;
        try {
            java = install_jdk(major);
        } catch (...) {
            mod_.progress("jdk", "Téléchargement du JDK " + std::to_string(major), true);
            throw;
        }
        mod_.progress("jdk", "Téléchargement du JDK " + std::to_string(major), true);
        const auto info = read_jdk(java.parent_path().parent_path(), kWindows);
        if (!info) throw std::runtime_error("JDK téléchargé illisible : " + eu::path_to_utf8(java));
        return Json{{"home", eu::path_to_utf8(info->home)}, {"version", info->version}, {"major", info->major}, {"vendor", info->vendor}};
    }

    // « JDK 21 » dans la barre d'etat : ouvre le choix du JDK.
    void update_jdk_status() {
        const auto jdk = project_jdk();
        mod_.set_status(Json{{"id", "java.jdk"},
                             {"text", jdk ? "JDK " + std::to_string(jdk->major) : std::string("JDK")},
                             {"tooltip", jdk ? "JDK du projet : " + jdk->version + " (" + eu::path_to_utf8(jdk->home) + ")" : "Choisir le JDK du projet"},
                             {"icon", "settings"},
                             {"command", "java.showJdks"}});
    }

    void retry() {
        java_ready_ = java_failed_ = kotlin_ready_ = kotlin_failed_ = false;
        ensure_java();
    }

    // language/status de JDT LS : barre d'etat.
    void on_server_notification(const Json& p) {
        if (p.value("server", std::string()) != "jdtls") return;
        const auto method = p.value("method", std::string());
        const Json params = p.value("params", Json::object());
        if (method != "language/status") return;
        const auto type = params.value("type", std::string());
        std::string text;
        if (type == "ServiceReady" || type == "Started") {
            text = "Java : prêt";
            if (!projects_refreshed_after_ready_) {
                projects_refreshed_after_ready_ = true;
                refresh_projects();
            }
        } else if (type == "Error") {
            text = "Java : erreur";
            mod_.output("JDT LS : " + params.value("message", std::string()));
        } else if (type == "Starting") {
            std::string m = params.value("message", std::string());
            if (m.size() > 40) m = m.substr(0, 40) + "…";
            text = "Java : " + (m.empty() ? std::string("démarrage…") : m);
        } else {
            return;
        }
        mod_.set_status(Json{{"id", "java.status"}, {"text", text}, {"icon", "code"}, {"tooltip", params.value("message", std::string())},
                             {"command", "java.refreshProjects"}});
    }

    void clean_workspace() {
        const fs::path data = components() / "jdtls-data" / workspace_hash(mod_.workspace());
        std::error_code ec;
        fs::remove_all(data, ec);
        mod_.show_message("info", "Espace de travail de JDT LS réinitialisé : il est reconstruit au redémarrage du serveur.");
        retry();
    }

    // ── Projets ──

    void refresh_projects() {
        projects_ = scan_projects(mod_.workspace());
        publish();
    }

    const ProjectNode* node(const std::string& id) const {
        for (const auto& n : projects_) {
            if (eu::path_to_utf8(n.dir) == id) return &n;
        }
        return nullptr;
    }

    // Module courant : choisi dans la vue, sinon le premier.
    const ProjectNode* current() const {
        if (auto n = node(current_)) return n;
        return projects_.empty() ? nullptr : &projects_.front();
    }

    void publish() {
        Json items = Json::array();
        int maven = 0, gradle = 0;
        for (const auto& n : projects_) {
            (n.tool == BuildTool::Maven ? maven : gradle)++;
            Json actions = Json::array();
            for (const auto& t : common_tasks(n.tool)) actions.push_back({{"id", "task:" + t.id}, {"title", t.title}, {"icon", t.icon}});
            actions.push_back({{"id", "uml"}, {"title", "Diagramme UML"}, {"icon", "activity"}});
            std::string desc = std::string(n.tool == BuildTool::Maven ? "Maven" : "Gradle") + (n.kotlin ? " · Kotlin" : " · Java");
            if (eu::path_to_utf8(n.dir) == current_) desc += " · courant";
            items.push_back({{"id", eu::path_to_utf8(n.dir)},
                             {"label", n.name},
                             {"description", desc},
                             {"icon", n.depth == 0 ? "storage" : "folder"},
                             {"indent", n.depth},
                             {"open", true},
                             {"actions", actions}});
        }
        std::string message;
        if (projects_.empty()) {
            message = "Aucun projet Maven ou Gradle. Saisissez un nom puis « Projet Maven » ou « Projet Gradle ».";
        } else {
            const auto* c = current();
            message = std::to_string(projects_.size()) + (projects_.size() > 1 ? " projets et modules" : " projet") + " · module courant : " +
                      (c ? c->name : "");
        }
        Json actions = Json::array({
            {{"id", "newClass"}, {"title", "Classe"}, {"icon", "add"}},
            {{"id", "newInterface"}, {"title", "Interface"}, {"icon", "add"}},
            {{"id", "newEnum"}, {"title", "Enum"}, {"icon", "add"}},
            {{"id", "newRecord"}, {"title", "Record / data class"}, {"icon", "add"}},
            {{"id", "newPackage"}, {"title", "Package"}, {"icon", "folder"}},
            {{"id", "newModule"}, {"title", "Module"}, {"icon", "storage"}},
            {{"id", "newProjectMaven"}, {"title", "Projet Maven"}, {"icon", "extensions"}},
            {{"id", "newProjectGradle"}, {"title", "Projet Gradle"}, {"icon", "extensions"}},
            {{"id", "uml"}, {"title", "Diagramme UML"}, {"icon", "activity"}},
            {{"id", "refresh"}, {"title", "Actualiser"}, {"icon", "refresh"}},
        });
        Json sections = Json::array({{{"title", ""}, {"items", items}}});
        {
            std::lock_guard lock(task_mutex_);
            if (task_running_) {
                actions.push_back({{"id", "stop"}, {"title", "Arrêter la tâche"}, {"icon", "stop"}});
                sections.push_back({{"title", "Tâche en cours"},
                                    {"items", Json::array({{{"id", "task"}, {"label", task_title_}, {"icon", "activity"}}})}});
            }
        }
        Json input{{"placeholder", "com.acme.Facture (.kt pour Kotlin), module ou projet"}, {"action", "newClass"}, {"submitLabel", "Créer"}};
        // Le champ n'est vide que si value est present.
        if (std::exchange(clear_input_, false)) input["value"] = "";
        mod_.update_view(kView, Json{{"message", message},
                                     {"input", input},
                                     {"actions", actions},
                                     {"empty", ""},
                                     {"sections", sections}});
    }

    // ── Taches Maven et Gradle ──

    void run_task(const ProjectNode& n, const std::string& task) {
        {
            std::lock_guard lock(task_mutex_);
            if (task_running_) {
                mod_.show_message("warning", "Une tâche est déjà en cours : " + task_title_);
                return;
            }
            task_running_ = true;
            task_title_ = n.name + " : " + task;
        }
        if (task_thread_.joinable()) task_thread_.join();
        const auto cmd = task_command(n, task, kWindows);
        const std::string title = task_title_;
        publish();
        mod_.progress("java.task", title, false);
        task_thread_ = std::thread([this, cmd, title] {
            std::string line_text = "> " + eu::path_to_utf8(cmd.program.filename());
            for (const auto& a : cmd.args) line_text += " " + a;
            mod_.output(line_text);
            eu::process::Spec spec{cmd.program, cmd.args, cmd.cwd, {}};
            if (kWindows && (cmd.program.extension() == ".cmd" || cmd.program.extension() == ".bat")) {
                spec.args.insert(spec.args.begin(), eu::path_to_utf8(cmd.program));
                spec.args.insert(spec.args.begin(), "/c");
                spec.program = "cmd.exe";
            }
            int code = -1;
            auto child = eu::process::Child::spawn(spec);
            if (!child) {
                mod_.show_message("error", title + " : lancement impossible (" + child.error().message() + "). Installez " +
                                               (eu::path_to_utf8(cmd.program.filename()).starts_with("mvn") ? "Maven" : "Gradle") +
                                               " ou ajoutez le wrapper au projet.");
            } else {
                {
                    std::lock_guard lock(task_mutex_);
                    task_child_ = child->get();
                }
                (*child)->close_stdin();
                std::thread err([c = child->get(), this] { pump(c, false); });
                pump(child->get(), true);
                err.join();
                code = (*child)->wait();
                {
                    std::lock_guard lock(task_mutex_);
                    task_child_ = nullptr;
                }
                const bool stopped = stop_requested_.exchange(false);
                mod_.show_message(code == 0 ? "info" : stopped ? "warning" : "error",
                                  title + (code == 0 ? " : terminé." : stopped ? " : arrêtée." : " : échec (code " + std::to_string(code) + ")."));
            }
            {
                std::lock_guard lock(task_mutex_);
                task_running_ = false;
            }
            mod_.progress("java.task", title, true);
            mod_.post([this] { publish(); });
        });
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

    void stop_task() {
        std::lock_guard lock(task_mutex_);
        if (task_child_) {
            stop_requested_ = true;
            task_child_->kill();
        }
    }

    void build() {
        if (projects_.empty()) refresh_projects();
        // Le projet racine du module courant.
        const ProjectNode* c = current();
        if (!c) throw std::runtime_error("aucun projet Maven ou Gradle dans l'espace de travail");
        const ProjectNode* root = c;
        for (const auto& n : projects_) {
            if (n.depth == 0 && same_path(n.dir, c->root.empty() ? c->dir : c->root)) root = &n;
        }
        run_task(*root, root->tool == BuildTool::Maven ? "compile" : "classes");
    }

    // ── Creation ──

    const ProjectNode& require_module() {
        if (projects_.empty()) refresh_projects();
        const auto* c = current();
        if (!c) throw std::runtime_error("aucun projet : créez d'abord un projet Maven ou Gradle");
        return *c;
    }

    // Classe, interface… dans le module courant (ou `module`). `name` :
    // com.acme.Facture, avec .kt pour Kotlin, .java pour Java.
    // Type dans le dossier `dir` (sous une racine de sources) : « a.B »
    // cree le sous-package a ; package deduit du dossier.
    fs::path new_type_in(const fs::path& dir, const std::string& raw, const std::string& kind, std::string language) {
        std::string name = trim(raw);
        if (name.ends_with(".kt")) language = "kotlin";
        if (name.ends_with(".java")) language = "java";
        if (name.ends_with(".kt")) name.resize(name.size() - 3);
        if (name.ends_with(".java")) name.resize(name.size() - 5);
        const auto q = parse_qualified_name(name);
        if (!q) throw std::runtime_error("nom invalide : « " + name + " » (exemple : Facture ou modele.Facture)");
        const Language lang = language == "kotlin" ? Language::Kotlin : Language::Java;
        std::string sub = q->package;
        std::replace(sub.begin(), sub.end(), '.', '/');
        const fs::path file = dir / eu::path_from_utf8(sub) / (q->name + (lang == Language::Kotlin ? ".kt" : ".java"));
        if (fs::exists(file)) throw std::runtime_error(eu::path_to_utf8(file.filename()) + " existe déjà");
        write_file(file, type_source(lang, package_for(file), q->name, kind));
        return file;
    }

    fs::path new_type(const std::string& raw, const std::string& kind, const std::string& module_dir, std::string language) {
        std::string name = trim(raw);
        if (name.ends_with(".kt")) language = "kotlin";
        if (name.ends_with(".java")) language = "java";
        auto q = parse_qualified_name(name);
        if (!q) throw std::runtime_error("nom invalide : « " + name + " » (exemple : com.acme.Facture)");
        fs::path module = module_dir.empty() ? fs::path() : eu::path_from_utf8(module_dir);
        bool kotlin_module = false;
        if (module.empty()) {
            if (projects_.empty()) refresh_projects();
            if (const auto* c = current()) {
                module = c->dir;
                kotlin_module = c->kotlin;
            } else {
                module = mod_.workspace();
            }
        }
        if (language.empty()) language = kotlin_module ? "kotlin" : "java";
        const Language lang = language == "kotlin" ? Language::Kotlin : Language::Java;
        // Package par defaut : celui de la classe principale du module.
        if (q->package.empty()) q->package = default_package(module, lang);
        fs::path root = module_source_root(module, lang);
        if (!fs::exists(module / "src") && !fs::exists(module / "pom.xml") && !fs::exists(module / "build.gradle") &&
            !fs::exists(module / "build.gradle.kts")) {
            root = module / "src";  // projet sans outil de construction
        }
        std::string pkg_dir = q->package;
        std::replace(pkg_dir.begin(), pkg_dir.end(), '.', '/');
        const fs::path file = root / eu::path_from_utf8(pkg_dir) / (q->name + (lang == Language::Kotlin ? ".kt" : ".java"));
        if (fs::exists(file)) throw std::runtime_error(eu::path_to_utf8(file.filename()) + " existe déjà");
        write_file(file, type_source(lang, q->package, q->name, kind));
        return file;
    }

    // Test d'une classe (cree avec JUnit 5 au besoin) ou classe d'un test.
    std::pair<fs::path, bool> test_for(const fs::path& file, std::string text) {
        namespace gen = eu::javamod::gen;
        const Language lang = language_of_path(eu::path_to_utf8(file));
        if (gen::is_test_file(file)) {
            // Classe testee : src/test/x/a/BTest.java -> src/main/x/a/B.java.
            const auto root = source_root_of(file);
            auto stem = eu::path_to_utf8(file.stem());
            if (stem.ends_with("Tests")) stem.resize(stem.size() - 5);
            else if (stem.ends_with("Test")) stem.resize(stem.size() - 4);
            fs::path main_root = root.parent_path().filename() == "test" ? root.parent_path().parent_path() / "main" / root.filename() : root;
            const auto candidate = main_root / file.lexically_relative(root).parent_path() / (stem + eu::path_to_utf8(file.extension()));
            if (!fs::exists(candidate)) throw std::runtime_error("classe testée introuvable : " + eu::path_to_utf8(candidate.filename()));
            return {candidate, false};
        }
        const auto test = gen::test_path_for(file);
        if (test.empty()) throw std::runtime_error("le fichier n'est pas dans un dossier de sources (src/main/java…)");
        if (fs::exists(test)) return {test, false};
        if (text.empty()) text = read_file(file);
        write_file(test, gen::test_source(lang, package_for(test), eu::path_to_utf8(file.stem()), gen::testable_methods(text, lang)));
        // JUnit 5 dans le module (dossier qui contient src/).
        for (fs::path dir = source_root_of(file); !dir.empty() && dir != dir.parent_path(); dir = dir.parent_path()) {
            if (fs::exists(dir / "pom.xml")) {
                if (auto pom = gen::add_junit_to_pom(read_file(dir / "pom.xml"))) write_file(dir / "pom.xml", *pom);
                break;
            }
            const bool kts = fs::exists(dir / "build.gradle.kts");
            if (kts || fs::exists(dir / "build.gradle")) {
                const auto build = dir / (kts ? "build.gradle.kts" : "build.gradle");
                if (auto g = gen::add_junit_to_gradle(read_file(build), kts)) write_file(build, *g);
                break;
            }
        }
        return {test, true};
    }

    // Package le plus court qui contient des sources dans le module.
    std::string default_package(const fs::path& module, Language lang) {
        const fs::path root = module_source_root(module, lang);
        std::error_code ec;
        std::string best;
        for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (it.depth() > 8) it.disable_recursion_pending();
            const auto ext = eu::path_to_utf8(it->path().extension());
            if (ext != ".java" && ext != ".kt") continue;
            const auto pkg = package_for(it->path());
            if (best.empty() || pkg.size() < best.size()) best = pkg;
        }
        return best;
    }

    fs::path new_package(const std::string& raw, const std::string& module_dir) {
        const std::string name = trim(raw);
        if (name.empty() || !valid_package(name)) throw std::runtime_error("nom de package invalide : « " + name + " »");
        fs::path module = module_dir.empty() ? require_module().dir : eu::path_from_utf8(module_dir);
        bool kotlin = false;
        for (const auto& n : projects_) {
            if (same_path(n.dir, module)) kotlin = n.kotlin;
        }
        std::string dir = name;
        std::replace(dir.begin(), dir.end(), '.', '/');
        const fs::path path = module_source_root(module, kotlin ? Language::Kotlin : Language::Java) / eu::path_from_utf8(dir);
        fs::create_directories(path);
        return path;
    }

    NewModule module_spec(std::string name, bool kotlin) {
        NewModule m;
        if (auto colon = name.find(':'); colon != std::string::npos) {
            m.group = name.substr(0, colon);
            name = name.substr(colon + 1);
        } else {
            m.group = mod_.setting("defaultGroup", "com.example");
        }
        m.name = name;
        m.kotlin = kotlin;
        try {
            m.java_release = std::stoi(mod_.setting("javaRelease", "21"));
        } catch (...) {
        }
        if (!valid_module_name(m.name)) throw std::runtime_error("nom de module invalide : « " + m.name + " » (lettres, chiffres, - _ .)");
        if (!valid_package(m.group)) throw std::runtime_error("groupId invalide : « " + m.group + " »");
        return m;
    }

    std::vector<fs::path> write_files(const fs::path& base, const std::vector<GeneratedFile>& files) {
        std::vector<fs::path> out;
        for (const auto& f : files) {
            const fs::path p = base / f.path;
            if (fs::exists(p)) throw std::runtime_error(eu::path_to_utf8(p) + " existe déjà");
        }
        for (const auto& f : files) {
            write_file(base / f.path, f.content);
            out.push_back(base / f.path);
        }
        return out;
    }

    // Module dans le projet racine du module courant.
    fs::path new_module(const std::string& raw, std::optional<bool> kotlin_choice) {
        const auto& c = require_module();
        const ProjectNode* root = &c;
        for (const auto& n : projects_) {
            if (n.depth == 0 && same_path(n.dir, c.root.empty() ? c.dir : c.root)) root = &n;
        }
        NewModule m = module_spec(trim(raw), kotlin_choice.value_or(root->kotlin));
        fs::path main_file;
        if (root->tool == BuildTool::Maven) {
            const fs::path pom = root->dir / "pom.xml";
            const std::string parent = read_file(pom);
            if (m.group == mod_.setting("defaultGroup", "com.example")) {
                if (auto g = maven_group_id(parent); !g.empty()) m.group = g;
            }
            const auto files = write_files(root->dir, maven_module_files(m, parent));
            write_file(pom, maven_add_module(parent, m.name));
            main_file = files[1];
        } else {
            fs::path settings = root->dir / "settings.gradle.kts";
            const bool kts = fs::exists(settings) || (!fs::exists(root->dir / "settings.gradle") && root->kotlin_dsl);
            if (!kts) settings = root->dir / "settings.gradle";
            const auto files = write_files(root->dir, gradle_module_files(m, kts));
            write_file(settings, gradle_add_include(fs::exists(settings) ? read_file(settings) : std::string(), m.name, kts));
            main_file = files[1];
        }
        refresh_projects();
        current_ = eu::path_to_utf8(root->dir / m.name);
        publish();
        return main_file;
    }

    // Projet dans le dossier `target` (vide ou absent), hors de l'espace de
    // travail : formulaire « Nouveau projet » avant de l'ouvrir.
    fs::path new_project_at(const fs::path& target, const std::string& raw, BuildTool tool, bool kotlin) {
        NewModule m = module_spec(trim(raw).empty() ? eu::path_to_utf8(target.filename()) : trim(raw), kotlin);
        std::error_code ec;
        if (fs::exists(target) && !fs::is_empty(target, ec)) throw std::runtime_error(eu::path_to_utf8(target) + " n'est pas vide");
        const auto files = write_files(target, new_project_files(tool, m));
        return files[tool == BuildTool::Maven ? 1 : 2];
    }

    fs::path new_project(const std::string& raw, BuildTool tool, bool kotlin) {
        NewModule m = module_spec(trim(raw).empty() ? std::string("demo") : trim(raw), kotlin);
        // A la racine si elle n'a pas encore de projet, sinon dans un sous-dossier.
        const fs::path ws = mod_.workspace();
        const bool root_free = !fs::exists(ws / "pom.xml") && !fs::exists(ws / "build.gradle") && !fs::exists(ws / "build.gradle.kts") &&
                               !fs::exists(ws / "settings.gradle") && !fs::exists(ws / "settings.gradle.kts");
        const fs::path base = root_free ? ws : ws / m.name;
        const auto files = write_files(base, new_project_files(tool, m));
        refresh_projects();
        current_ = eu::path_to_utf8(base);
        publish();
        return files[tool == BuildTool::Maven ? 1 : 2];
    }

    // Action de la vue : creation avec le texte du champ.
    void on_view_action(const eu::modsdk::ViewAction& a) {
        try {
            if (a.action == "refresh") return refresh_projects();
            if (a.action == "stop") return stop_task();
            if (a.action == "open") {
                current_ = a.item;
                return publish();
            }
            if (a.action.starts_with("task:")) {
                if (const auto* n = node(a.item)) run_task(*n, a.action.substr(5));
                return;
            }
            if (a.action == "uml") {
                const fs::path dir = a.item.empty() ? (current() ? current()->dir : mod_.workspace()) : eu::path_from_utf8(a.item);
                return open_diagram(dir);
            }
            const auto needs_name = [&] {
                if (trim(a.value).empty()) throw std::runtime_error("saisissez d'abord un nom dans le champ de la vue Java");
            };
            static const std::map<std::string, std::string> kinds{
                {"newClass", "class"}, {"newInterface", "interface"}, {"newEnum", "enum"}, {"newRecord", "record"}};
            if (auto k = kinds.find(a.action); k != kinds.end()) {
                needs_name();
                const auto file = new_type(a.value, k->second, a.item, "");
                mod_.open_file(file, 1);
                clear_input();
                return;
            }
            if (a.action == "newPackage") {
                needs_name();
                const auto dir = new_package(a.value, a.item);
                mod_.show_message("info", "Package créé : " + eu::path_to_utf8(dir));
                clear_input();
                return;
            }
            if (a.action == "newModule") {
                needs_name();
                mod_.open_file(new_module(a.value, std::nullopt), 1);
                clear_input();
                return;
            }
            if (a.action == "newProjectMaven" || a.action == "newProjectGradle") {
                std::string name = trim(a.value);
                bool kotlin = false;
                if (name.ends_with(".kt")) {
                    kotlin = true;
                    name.resize(name.size() - 3);
                }
                mod_.open_file(new_project(name, a.action == "newProjectMaven" ? BuildTool::Maven : BuildTool::Gradle, kotlin), 1);
                clear_input();
                return;
            }
        } catch (const std::exception& e) {
            mod_.show_message("error", e.what());
        }
    }

    // Vide le champ de la vue apres une creation reussie.
    void clear_input() {
        clear_input_ = true;
        publish();
    }

    // ── Debogage ──

    Json resolve_debug(const Json& p) {
        const fs::path path = eu::path_from_utf8(p.value("path", std::string()));
        const bool no_debug = p.value("noDebug", false);
        if (path.extension() == ".kt") {
            throw std::runtime_error("Le débogage Kotlin n'est pas encore pris en charge : lancez le programme avec la tâche « run » de Gradle (vue Java).");
        }
        ensure_java();
        if (!java_ready_) throw std::runtime_error("le serveur Java n'est pas disponible");
        if (!debug_available_) throw std::runtime_error("java-debug n'est pas installé (installation automatique désactivée ?)");
        auto exec = [&](const char* command, Json args) {
            return mod_.lsp_request("jdtls", "workspace/executeCommand", Json{{"command", command}, {"arguments", std::move(args)}});
        };
        const Json mains = exec("vscode.java.resolveMainClass", Json::array());
        if (!mains.is_array() || mains.empty()) {
            throw std::runtime_error("aucune classe avec une méthode main trouvée (le projet est peut-être encore en cours d'import)");
        }
        Json chosen = mains.front();
        for (const auto& m : mains) {
            if (!path.empty() && same_path(eu::path_from_utf8(m.value("filePath", std::string())), path)) chosen = m;
        }
        const std::string main_class = chosen.value("mainClass", std::string());
        const std::string project = chosen.value("projectName", std::string());
        if (mains.size() > 1 && !same_path(eu::path_from_utf8(chosen.value("filePath", std::string())), path)) {
            mod_.output("Plusieurs classes principales : " + main_class + " est lancée (ouvrez celle à lancer pour la choisir).");
        }
        // Compilation incrementale de JDT LS avant le lancement.
        try {
            const Json status = exec("vscode.java.buildWorkspace",
                                     Json::array({Json{{"mainClass", main_class}, {"projectName", project}, {"filePath", chosen.value("filePath", "")},
                                                       {"isFullBuild", false}}.dump()}));
            if (status.is_number() && status.get<int>() == 2) {
                mod_.show_message("warning", "Le projet contient des erreurs de compilation (voir Problèmes) : lancement quand même.");
            }
        } catch (const std::exception& e) {
            mod_.log(std::string("buildWorkspace : ") + e.what());
        }
        const Json cp = exec("vscode.java.resolveClasspath", Json::array({main_class, project}));
        Json java_exec;
        try {
            java_exec = exec("vscode.java.resolveJavaExecutable", Json::array({main_class, project}));
        } catch (...) {
        }
        const Json port = exec("vscode.java.startDebugSession", Json::array());
        if (!port.is_number()) throw std::runtime_error("java-debug n'a pas ouvert de port");
        Json args{{"mainClass", main_class},
                  {"projectName", project},
                  {"modulePaths", cp.is_array() && cp.size() > 0 ? cp[0] : Json::array()},
                  {"classPaths", cp.is_array() && cp.size() > 1 ? cp[1] : Json::array()},
                  {"cwd", eu::path_to_utf8(mod_.workspace())},
                  {"args", mod_.setting("programArgs")},
                  {"vmArgs", mod_.setting("vmArgs")},
                  {"console", "internalConsole"},
                  {"noDebug", no_debug},
                  {"stopOnEntry", false},
                  {"encoding", "UTF-8"}};
        if (java_exec.is_string()) args["javaExec"] = java_exec;
        const auto simple = main_class.substr(main_class.rfind('.') == std::string::npos ? 0 : main_class.rfind('.') + 1);
        return Json{{"adapter", {{"command", eu::path_to_utf8(eu::process::current_executable())},
                                 {"args", {"--dap-bridge", "127.0.0.1", std::to_string(port.get<int>())}}}},
                    {"request", "launch"},
                    {"name", (no_debug ? "Exécution : " : "Débogage : ") + simple},
                    {"noDebug", no_debug},
                    {"arguments", args}};
    }

    // ── UML ──

    fs::path diagram_path(const fs::path& dir) const {
        std::error_code ec;
        auto rel = fs::relative(dir, mod_.workspace(), ec);
        std::string name = ec || rel.empty() || rel == "." ? eu::path_to_utf8(mod_.workspace().filename()) : generic_utf8(rel);
        std::replace(name.begin(), name.end(), '/', '-');
        return mod_.workspace() / ".europaide" / "diagrams" / (name + ".uml.json");
    }

    // Diagramme d'un dossier : relit le code, garde les positions et les
    // ajouts du fichier existant, ecrit le fichier et l'ouvre.
    void open_diagram(const fs::path& dir) {
        const fs::path file = diagram_path(dir);
        Json existing;
        if (fs::exists(file)) {
            try {
                existing = Json::parse(read_file(file));
            } catch (...) {
            }
        }
        const Json model = extract_model(dir, existing);
        write_file(file, model.dump(2) + "\n");
        mod_.open_file(file, 1);
    }

    Json extract_model(const fs::path& dir, const Json& existing) {
        auto m = uml::extract(dir, mod_.workspace());
        uml::Model old = existing.is_object() ? uml::from_json(existing) : uml::Model{};
        // Positions conservees ; classes du diagramme absentes du code gardees
        // (pas encore generees) ; relations dessinees gardees.
        // Nouvelles classes : replacees par layout() sous celles du diagramme
        // (uml::extract les a mises en grille sans connaitre les anciennes).
        const bool had_positions = std::any_of(old.classes.begin(), old.classes.end(), [](const uml::Class& o) { return o.x != 0 || o.y != 0; });
        for (auto& c : m.classes) {
            if (const auto* o = old.find(c.qualified()); o && (o->x != 0 || o->y != 0)) {
                c.x = o->x;
                c.y = o->y;
            } else if (had_positions) {
                c.x = 0;
                c.y = 0;
            }
        }
        for (const auto& o : old.classes) {
            if (!m.find(o.qualified())) m.classes.push_back(o);
        }
        for (const auto& r : old.relations) {
            if (r.kind == "extends" || r.kind == "implements") continue;
            const bool known = std::any_of(m.relations.begin(), m.relations.end(), [&](const uml::Relation& x) {
                return x.from == r.from && x.to == r.to && x.label == r.label;
            });
            if (!known && m.find(r.from) && m.find(r.to)) m.relations.push_back(r);
        }
        uml::layout(m);
        Json j = uml::to_json(m);
        std::error_code ec;
        auto rel = fs::relative(dir, mod_.workspace(), ec);
        j["module"] = ec ? eu::path_to_utf8(dir) : generic_utf8(rel);
        return j;
    }

    fs::path module_of_diagram(const Json& model) const {
        const std::string module = model.value("module", std::string());
        if (module.empty() || module == ".") return mod_.workspace();
        const fs::path p = eu::path_from_utf8(module);
        return p.is_absolute() ? p : mod_.workspace() / p;
    }

    Json uml_extract(const Json& args) {
        const Json a = args.is_array() && !args.empty() ? args[0] : Json::object();
        Json existing = a.value("model", Json());
        if (existing.is_null() && a.contains("file")) {
            try {
                existing = Json::parse(read_file(eu::path_from_utf8(a.value("file", std::string()))));
            } catch (...) {
            }
        }
        fs::path dir = a.contains("dir") ? eu::path_from_utf8(a.value("dir", std::string())) : module_of_diagram(existing.is_object() ? existing : Json::object());
        if (dir.is_relative()) dir = mod_.workspace() / dir;
        return Json{{"model", extract_model(dir, existing)}};
    }

    Json uml_generate(const Json& args) {
        const Json a = args.is_array() && !args.empty() ? args[0] : Json::object();
        Json model = a.value("model", Json());
        if (model.is_null() && a.contains("file")) model = Json::parse(read_file(eu::path_from_utf8(a.value("file", std::string()))));
        if (!model.is_object()) throw std::runtime_error("modèle UML absent");
        const auto m = uml::from_json(model);
        const auto report = uml::generate(m, mod_.workspace(), module_of_diagram(model));
        for (const auto& f : report.created) mod_.output("UML : créé " + f);
        for (const auto& f : report.updated) mod_.output("UML : complété " + f);
        for (const auto& f : report.skipped) mod_.output("UML : ignoré " + f);
        refresh_projects();
        return Json{{"created", report.created}, {"updated", report.updated}, {"skipped", report.skipped}};
    }

    Json uml_export(const Json& args) {
        const Json a = args.is_array() && !args.empty() ? args[0] : Json::object();
        Json model = a.value("model", Json());
        if (model.is_null() && a.contains("file")) model = Json::parse(read_file(eu::path_from_utf8(a.value("file", std::string()))));
        const auto text = uml::to_plantuml(uml::from_json(model));
        fs::path out;
        if (a.contains("file")) {
            out = eu::path_from_utf8(a.value("file", std::string()));
            auto name = eu::path_to_utf8(out.filename());
            if (name.ends_with(".uml.json")) name.resize(name.size() - 9);
            out = out.parent_path() / (name + ".puml");
            write_file(out, text);
            mod_.open_file(out, 1);
        }
        return Json{{"plantuml", text}, {"file", eu::path_to_utf8(out)}};
    }

    void shutdown() {
        stop_task();
        if (task_thread_.joinable()) task_thread_.join();
    }

    eu::modsdk::Mod& mod_;
    bool java_ready_ = false, java_failed_ = false;
    bool kotlin_ready_ = false, kotlin_failed_ = false;
    bool debug_available_ = false;
    // JDK choisi pendant la session (le parametre lu au demarrage est perime).
    std::optional<std::string> project_jdk_override_;
    bool projects_refreshed_after_ready_ = false;
    bool clear_input_ = false;
    std::vector<ProjectNode> projects_;
    std::string current_;

    std::mutex task_mutex_;
    bool task_running_ = false;
    std::string task_title_;
    eu::process::Child* task_child_ = nullptr;
    std::atomic<bool> stop_requested_{false};
    std::thread task_thread_;
};

std::string arg_string(const Json& args, std::size_t i, const char* key = nullptr) {
    if (!args.is_array() || args.size() <= i) return {};
    const auto& a = args[i];
    if (a.is_string()) return a.get<std::string>();
    if (key && a.is_object()) return a.value(key, std::string());
    return {};
}

}  // namespace

// Colonne en unites UTF-16 (LSP) d'un decalage en octets de la ligne `line`.
int utf16_column(const std::string& text, int line, int byte_col) {
    std::size_t start = 0;
    for (int l = 0; l < line && start != std::string::npos; ++l) {
        start = text.find('\n', start);
        if (start != std::string::npos) ++start;
    }
    if (start == std::string::npos) return byte_col;
    int units = 0;
    for (std::size_t i = start; i < text.size() && i < start + static_cast<std::size_t>(byte_col) && text[i] != '\n';) {
        const auto c = static_cast<unsigned char>(text[i]);
        const int len = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        units += len == 4 ? 2 : 1;
        i += static_cast<std::size_t>(len);
    }
    return units;
}

// Interface du Mod sans code dans l'IDE (Mod API 1.6) : pages .nuiv en
// onglet (JDK du projet, nouveau projet), questions (nouvelle classe, nouveau
// module, menu « Generer »).
class Pages {
public:
    Pages(eu::modsdk::Mod& mod, JavaMod& java) : mod_(mod), java_(java) {}

    // Texte courant d'un document (ouvert ou sur le disque).
    std::string text_of(const fs::path& file) {
        try {
            return mod_.document(file).value("text", std::string());
        } catch (...) {
            return read_file(file);
        }
    }

    bool opened(const std::string& view) {
        if (view == "java.jdk") return publish_jdks(), true;
        if (view == "java.newProject") return publish_project(), true;
        return false;
    }

    bool action(const eu::modsdk::ViewAction& a) {
        try {
            if (a.view == "java.jdk") return jdk_action(a), true;
            if (a.view == "java.newProject") return project_action(a), true;
        } catch (const std::exception& e) {
            mod_.set_view(a.view, Json{{"etat", {{"text", std::string("Erreur : ") + e.what()}}}});
            return true;
        }
        return false;
    }

    // ── Nouvelle classe, nouveau module ──

    void ask_new_type(const fs::path& dir) {
        // Kotlin propose d'abord sous une racine de sources Kotlin.
        bool kotlin_first = false;
        for (auto p = dir; !p.empty() && p != p.parent_path(); p = p.parent_path()) {
            if (p.filename() == "kotlin") kotlin_first = true;
            if (p.filename() == "java") break;
        }
        const Json langs = kotlin_first ? Json::array({"Kotlin", "Java"}) : Json::array({"Java", "Kotlin"});
        mod_.show_input_box(Json{{"title", "Nouvelle classe"},
                                 {"prompt", "Nom de la classe, avec un sous-package si besoin (modele.Facture). Commencez par interface, enum, record, object… pour un autre genre."},
                                 {"placeholder", "Facture"},
                                 {"buttons", langs}},
                            [this, dir, langs](const Json& r) {
                                if (!r.is_object()) return;
                                const auto text = trim_copy(r.value("value", std::string()));
                                if (text.empty()) return;
                                const auto lang = langs.at(r.value("button", 0)).get<std::string>() == "Kotlin" ? "kotlin" : "java";
                                auto [kind, name] = split_kind(text);
                                try {
                                    const auto file = java_.new_type_in(dir, name, kind, lang);
                                    mod_.open_file(file, 1);
                                } catch (const std::exception& e) {
                                    mod_.show_message("error", std::string("Impossible de créer la classe : ") + e.what());
                                }
                            });
    }

    void ask_new_module() {
        mod_.show_input_box(Json{{"title", "Nouveau module"},
                                 {"prompt", "Nom du dossier du module ; groupe facultatif devant (com.acme:facturation). Le module est ajouté au pom.xml ou au settings.gradle du projet, avec ses dossiers de sources et de tests."},
                                 {"placeholder", "facturation"},
                                 {"buttons", {"Java", "Kotlin"}}},
                            [this](const Json& r) {
                                if (!r.is_object()) return;
                                const auto name = trim_copy(r.value("value", std::string()));
                                if (name.empty()) return;
                                try {
                                    const auto file = java_.new_module(name, r.value("button", 0) == 1);
                                    mod_.open_file(file, 1);
                                } catch (const std::exception& e) {
                                    mod_.show_message("error", std::string("Impossible de créer le module : ") + e.what());
                                }
                            });
    }

    // ── Generer (Ctrl+Espace) ──

    void generate_menu(const fs::path& file, int line) {
        const std::string text = text_of(file);
        const auto lang = language_of_path(eu::path_to_utf8(file));
        const auto info = eu::javamod::gen::class_info(text, lang, line);
        if (!info) return mod_.set_status(Json{{"id", "java.generate"}, {"text", "Placez le curseur dans une classe pour générer du code."}});
        Json items = Json::array();
        for (const auto& k : info->kinds) items.push_back(Json{{"label", k.label}, {"description", info->name}});
        const auto kinds = info->kinds;
        mod_.show_quick_pick(Json{{"title", "Générer"}, {"items", items}, {"at", "cursor"}}, [this, file, line, lang, kinds](const Json& r) {
            if (!r.is_object() || !r.contains("index")) return;
            const auto i = r.value("index", std::size_t{0});
            if (i >= kinds.size()) return;
            const auto& kind = kinds[i];
            if (kind.id == "test") {
                auto [target, created] = java_.test_for(file, text_of(file));
                mod_.open_file(target, created ? 1 : 0);
                return;
            }
            if (kind.fields.empty()) return run_generate(file, line, lang, kind.id, {});
            Json fields = Json::array();
            for (const auto& f : kind.fields) fields.push_back(Json{{"label", f.label}, {"picked", f.checked}});
            mod_.show_quick_pick(Json{{"title", kind.label}, {"items", fields}, {"canPickMany", true}, {"at", "cursor"}},
                                 [this, file, line, lang, kind](const Json& picked) {
                                     if (!picked.is_object()) return;
                                     std::vector<std::string> names;
                                     for (const auto& x : picked.value("indices", Json::array())) {
                                         const auto j = x.get<std::size_t>();
                                         if (j < kind.fields.size()) names.push_back(kind.fields[j].name);
                                     }
                                     run_generate(file, line, lang, kind.id, names);
                                 });
        });
    }

private:
    eu::modsdk::Mod& mod_;
    JavaMod& java_;
    // Formulaire « Nouveau projet ».
    std::string name_, location_;
    bool kotlin_ = false, gradle_ = false;
    std::size_t jdk_row_ = 0;
    Json jdks_ = Json::array();

    static std::string trim_copy(std::string s) {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
        std::size_t i = 0;
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        return s.substr(i);
    }

    // « interface Payable » -> (« interface », « Payable »).
    static std::pair<std::string, std::string> split_kind(const std::string& text) {
        static const char* const kinds[] = {"class", "interface", "enum", "record", "annotation", "abstract", "data", "object", "sealed"};
        const auto sp = text.find_first_of(" \t");
        if (sp != std::string::npos) {
            std::string first = text.substr(0, sp);
            std::transform(first.begin(), first.end(), first.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            for (const char* k : kinds) {
                if (first == k) return {first, trim_copy(text.substr(sp + 1))};
            }
        }
        return {"class", text};
    }

    void run_generate(const fs::path& file, int line, Language lang, const std::string& kind, const std::vector<std::string>& fields) {
        const std::string text = text_of(file);
        const auto r = eu::javamod::gen::generate(text, lang, line, kind, fields);
        if (!r.error.empty()) return mod_.show_message("info", r.error);
        Json edits = Json::array();
        for (const auto& i : r.insertions) {
            const int c0 = utf16_column(text, i.line, i.column), c1 = utf16_column(text, i.line, i.column + i.remove);
            edits.push_back(Json{{"range", {{"start", {{"line", i.line}, {"character", c0}}}, {"end", {{"line", i.line}, {"character", c1}}}}}, {"newText", i.text}});
        }
        mod_.apply_edit(Json{{"changes", {{file_uri(file), edits}}}}, "Générer");
        if (r.cursor_line >= 0) mod_.open_file(file, r.cursor_line + 1);
    }

    // ── JDK du projet ──

    void publish_jdks(std::string state = {}) {
        const Json all = java_.list_jdks();
        jdks_ = all.value("jdks", Json::array());
        const std::string current = all.value("current", std::string());
        Json items = Json::array();
        std::size_t selected = 0;
        for (std::size_t i = 0; i < jdks_.size(); ++i) {
            const auto& j = jdks_[i];
            const bool cur = j.value("home", std::string()) == current;
            if (cur) selected = i;
            items.push_back(Json{{"label", std::string(cur ? "✓ " : "") + "Java " + j.value("version", std::string()) + " — " + j.value("vendor", std::string())},
                                 {"description", j.value("home", std::string())}});
        }
        jdk_row_ = selected;
        if (state.empty()) state = jdks_.empty() ? "Aucun JDK trouvé : téléchargez-en un ou ajoutez son dossier." : current.empty() ? "JDK du projet : celui par défaut." : "";
        mod_.set_view("java.jdk", Json{{"jdks", {{"items", items}, {"selected", selected}}}, {"major", {{"selected", 0}}}, {"etat", {{"text", state}}}});
    }

    void use_jdk(const std::string& home) {
        const Json r = java_.set_project_jdk(home);
        publish_jdks(home.empty() ? "JDK par défaut rétabli." : "JDK du projet : Java " + r.value("version", std::string()) + ".");
    }

    void jdk_action(const eu::modsdk::ViewAction& a) {
        if (a.action == "jdks") {
            if (!a.value.empty()) jdk_row_ = static_cast<std::size_t>(std::stoul(a.value));
        } else if (a.action == "use") {
            if (jdk_row_ < jdks_.size()) use_jdk(jdks_[jdk_row_].value("home", std::string()));
        } else if (a.action == "useDefault") {
            use_jdk({});
        } else if (a.action == "reload") {
            publish_jdks();
        } else if (a.action == "addFolder") {
            mod_.show_open_dialog(Json{{"title", "Dossier du JDK"}, {"folders", true}}, [this](const Json& r) {
                if (!r.is_object()) return;
                try {
                    use_jdk(r.value("path", std::string()));
                } catch (const std::exception& e) {
                    mod_.set_view("java.jdk", Json{{"etat", {{"text", std::string("Erreur : ") + e.what()}}}});
                }
            });
        } else if (a.action == "major") {
            major_ = std::atoi(a.value.c_str());
        } else if (a.action == "download") {
            const int major = major_ > 0 ? major_ : 25;
            mod_.set_view("java.jdk", Json{{"etat", {{"text", "Téléchargement du JDK " + std::to_string(major) + "…"}}}});
            const Json r = java_.download_jdk(major);
            use_jdk(r.value("home", std::string()));
        }
    }
    int major_ = 0;

    // ── Nouveau projet ──

public:
    void reset_new_project() {
        const fs::path root = mod_.workspace();
        const auto home = eu::path_from_utf8(eu::process::get_env(kWindows ? "USERPROFILE" : "HOME").value_or("."));
        std::error_code ec;
        const bool in_project = fs::exists(root / "pom.xml", ec) || fs::exists(root / "build.gradle", ec) || fs::exists(root / "build.gradle.kts", ec) || fs::exists(root / ".git", ec);
        location_ = eu::path_to_utf8(in_project ? root.parent_path() : home / "EuropaIDEProjects");
        name_.clear();
        kotlin_ = gradle_ = false;
    }

private:
    fs::path project_target() const { return eu::path_from_utf8(location_) / (name_.empty() ? std::string("demo") : name_); }

    void publish_project(std::string state = {}) {
        mod_.set_view("java.newProject", Json{{"name", {{"text", name_}}},
                                              {"location", {{"text", location_}}},
                                              {"language", {{"selected", kotlin_ ? 1 : 0}}},
                                              {"tool", {{"selected", gradle_ ? 1 : 0}}},
                                              {"target", {{"text", "Dossier : " + eu::path_to_utf8(project_target())}}},
                                              {"etat", {{"text", state}}}});
    }

    void project_action(const eu::modsdk::ViewAction& a) {
        auto target_only = [&] { mod_.set_view("java.newProject", Json{{"target", {{"text", "Dossier : " + eu::path_to_utf8(project_target())}}}}); };
        if (a.action == "name") {
            name_ = trim_copy(a.value);
            if (a.item != "change") return create_project();
            return target_only();
        }
        if (a.action == "location") {
            location_ = trim_copy(a.value);
            return target_only();
        }
        if (a.action == "language") kotlin_ = a.value == "Kotlin";
        if (a.action == "tool") gradle_ = a.value == "Gradle";
        if (a.action == "browse") {
            mod_.show_open_dialog(Json{{"title", "Emplacement du projet"}, {"folders", true}, {"defaultPath", location_}}, [this](const Json& r) {
                if (!r.is_object()) return;
                location_ = r.value("path", location_);
                publish_project();
            });
        }
        if (a.action == "create") create_project();
    }

    void create_project() {
        if (name_.empty()) return publish_project("Donnez un nom au projet.");
        const fs::path target = project_target();
        std::error_code ec;
        if (fs::exists(target, ec) && !fs::is_empty(target, ec)) return publish_project(eu::path_to_utf8(target) + " existe déjà et n'est pas vide.");
        publish_project("Création du projet…");
        const auto file = java_.new_project_at(target, name_, gradle_ ? BuildTool::Gradle : BuildTool::Maven, kotlin_);
        publish_project("Projet créé.");
        mod_.open_folder(target, file);
    }
};

int main(int argc, char** argv) {
    if (argc >= 4 && std::string_view(argv[1]) == "--dap-bridge") {
        return run_dap_bridge(argv[2], std::atoi(argv[3]));
    }
    eu::modsdk::Mod mod;
    JavaMod java(mod);
    mod.on_initialized([&] {
        java.refresh_projects();
        // Un projet Java ouvert : le serveur demarre tout de suite, l'import
        // Maven/Gradle prend du temps.
        // Tout projet Maven ou Gradle, Kotlin compris : JDT LS analyse aussi
        // pom.xml et les sources Java d'un projet Kotlin.
        bool any_kotlin = false;
        for (const auto& n : java.projects_) any_kotlin = any_kotlin || n.kotlin;
        if (!java.projects_.empty() || java.workspace_has(".java")) java.ensure_java();
        if (any_kotlin || java.workspace_has(".kt")) java.ensure_kotlin();
    });
    mod.on_did_open([&](const fs::path& path, const std::string& language) { java.on_document(path, language); });
    mod.on_did_save([&](const fs::path& path) {
        const auto name = eu::path_to_utf8(path.filename());
        if (name == "pom.xml" || name.starts_with("build.gradle") || name.starts_with("settings.gradle")) java.refresh_projects();
    });
    // Fichiers .java deplaces ou renommes : packages, imports et references
    // mis a jour par le serveur Java (contributes.renameParticipants).
    mod.on_will_rename([&](const Json& files) -> Json {
        Json changes = Json::object();
        Json document_changes = Json::array();
        for (const auto& f : files) {
            const auto from = eu::path_from_utf8(f.value("oldPath", std::string()));
            const auto to = eu::path_from_utf8(f.value("newPath", std::string()));
            Json edit;
            try {
                if (from.parent_path() != to.parent_path() && from.filename() == to.filename() && fs::is_regular_file(from)) {
                    // Classe deplacee dans un autre package : « Move » de JDT LS.
                    const Json r = mod.lsp_request("jdtls", "java/move",
                                                   Json{{"moveKind", "moveResource"}, {"sourceUris", {file_uri(from)}}, {"destination", file_uri(to.parent_path())},
                                                        {"updateReferences", true}});
                    edit = r.value("edit", Json());
                } else {
                    edit = mod.lsp_request("jdtls", "workspace/willRenameFiles", Json{{"files", {{{"oldUri", file_uri(from)}, {"newUri", file_uri(to)}}}}});
                }
            } catch (const std::exception& e) {
                mod.log(std::string("renommage : ") + e.what());
                continue;
            }
            if (!edit.is_object()) continue;
            for (const auto& [uri, edits] : edit.value("changes", Json::object()).items()) {
                for (const auto& e : edits) changes[uri].push_back(e);
            }
            for (const auto& dc : edit.value("documentChanges", Json::array())) document_changes.push_back(dc);
        }
        if (changes.empty() && document_changes.empty()) return Json();
        Json out = Json::object();
        if (!changes.empty()) out["changes"] = changes;
        if (!document_changes.empty()) out["documentChanges"] = document_changes;
        return out;
    });
    // Pages en onglet (Mod API 1.6) : JDK du projet, nouveau projet.
    Pages pages(mod, java);
    mod.on_view_opened([&](const std::string& view) {
        if (!pages.opened(view)) java.refresh_projects();
    });
    mod.on_view_action([&](const eu::modsdk::ViewAction& a) {
        if (!pages.action(a)) java.on_view_action(a);
    });
    mod.on_notification("languageServers/notification", [&](const Json& p) { java.on_server_notification(p); });
    mod.on_request("debug/resolve", [&](const Json& p) { return java.resolve_debug(p); });
    mod.on_shutdown([&] { java.shutdown(); });

    mod.command("java.setup", [&](const Json&) {
        java.retry();
        return Json();
    });
    mod.command("java.cleanWorkspace", [&](const Json&) {
        java.clean_workspace();
        return Json();
    });
    mod.command("java.refreshProjects", [&](const Json&) {
        java.refresh_projects();
        return Json();
    });
    mod.command("java.build", [&](const Json&) {
        java.build();
        return Json();
    });
    mod.command("java.stopTask", [&](const Json&) {
        java.stop_task();
        return Json();
    });
    // [{name, kind, module, language}] -> {path}
    mod.command("java.newType", [&](const Json& args) {
        // Depuis l'explorateur : [dossier] -> nom et langage demandes.
        if (args.is_array() && !args.empty() && args[0].is_string()) {
            pages.ask_new_type(eu::path_from_utf8(args[0].get<std::string>()));
            return Json();
        }
        const Json a = args.is_array() && !args.empty() && args[0].is_object() ? args[0] : Json::object();
        const auto dir = a.value("dir", std::string());
        const auto file = !dir.empty() ? java.new_type_in(eu::path_from_utf8(dir), a.value("name", arg_string(args, 0)), a.value("kind", std::string("class")),
                                                          a.value("language", std::string("java")))
                                       : java.new_type(a.value("name", arg_string(args, 0)), a.value("kind", std::string("class")), a.value("module", std::string()),
                                                       a.value("language", std::string()));
        mod.open_file(file, 1);
        return Json{{"path", eu::path_to_utf8(file)}};
    });
    mod.command("java.newPackage", [&](const Json& args) {
        const Json a = args.is_array() && !args.empty() && args[0].is_object() ? args[0] : Json::object();
        return Json{{"path", eu::path_to_utf8(java.new_package(a.value("name", arg_string(args, 0)), a.value("module", std::string())))}};
    });
    mod.command("java.newModule", [&](const Json& args) {
        const Json a = args.is_array() && !args.empty() && args[0].is_object() ? args[0] : Json::object();
        if (!a.contains("name")) {
            pages.ask_new_module();
            return Json();
        }
        std::optional<bool> kotlin;
        if (a.contains("kotlin")) kotlin = a.value("kotlin", false);
        const auto file = java.new_module(a.value("name", arg_string(args, 0)), kotlin);
        mod.open_file(file, 1);
        return Json{{"path", eu::path_to_utf8(file)}};
    });
    mod.command("java.showJdks", [&](const Json&) {
        mod.open_view("java.jdk");
        return Json();
    });
    mod.command("java.newProject", [&](const Json& args) {
        const Json a = args.is_array() && !args.empty() && args[0].is_object() ? args[0] : Json::object();
        if (!a.contains("dir") && !a.contains("name") && arg_string(args, 0).empty()) {
            pages.reset_new_project();
            mod.open_view("java.newProject");
            return Json();
        }
        const BuildTool tool = a.value("tool", std::string("maven")) == "gradle" ? BuildTool::Gradle : BuildTool::Maven;
        if (const auto dir = a.value("dir", std::string()); !dir.empty()) {
            const auto file = java.new_project_at(eu::path_from_utf8(dir), a.value("name", std::string()), tool, a.value("kotlin", false));
            return Json{{"path", eu::path_to_utf8(file)}};
        }
        const auto file = java.new_project(a.value("name", arg_string(args, 0)), tool, a.value("kotlin", false));
        mod.open_file(file, 1);
        return Json{{"path", eu::path_to_utf8(file)}};
    });
    // [projectDir, task]
    mod.command("java.runTask", [&](const Json& args) {
        if (java.projects_.empty()) java.refresh_projects();
        const auto* n = java.node(arg_string(args, 0));
        if (!n) throw std::runtime_error("projet inconnu : " + arg_string(args, 0));
        java.run_task(*n, arg_string(args, 1));
        return Json();
    });
    // [{path, root}] -> {text} : contenu initial d'un nouveau fichier .java/.kt
    // (contributes.fileTemplates).
    mod.command("java.fileTemplate", [&](const Json& args) {
        const auto text = new_file_template(eu::path_from_utf8(arg_string(args, 0, "path")));
        return Json{{"text", text}, {"content", text}};
    });
    // Depuis l'editeur (Ctrl+Espace, menu) : [chemin, {line, column}] -> menu
    // « Generer » sous le curseur, puis champs a cocher.
    // Forme directe : [{path, text, line, kind, fields}] -> {edits, cursorLine, error}.
    mod.command("java.generate", [&](const Json& args) {
        if (args.is_array() && !args.empty() && args[0].is_string()) {
            pages.generate_menu(eu::path_from_utf8(args[0].get<std::string>()), args.size() > 1 ? args[1].value("line", 0) : 0);
            return Json();
        }
        const Json a = args.is_array() && !args.empty() && args[0].is_object() ? args[0] : Json::object();
        std::vector<std::string> fields;
        if (a.contains("fields") && a["fields"].is_array()) {
            for (const auto& f : a["fields"]) {
                if (f.is_string()) fields.push_back(f.get<std::string>());
            }
        }
        const auto r = eu::javamod::gen::generate(a.value("text", std::string()), language_of_path(a.value("path", std::string())), a.value("line", 0),
                                                  a.value("kind", std::string()), fields);
        Json edits = Json::array();
        for (const auto& i : r.insertions) edits.push_back({{"line", i.line}, {"column", i.column}, {"remove", i.remove}, {"text", i.text}});
        return Json{{"edits", edits}, {"cursorLine", r.cursor_line}, {"error", r.error}};
    });
    // [{path, text}] -> {path, created} : ouvre (ou cree) le test de la classe,
    // ou la classe testee depuis un test.
    mod.command("java.createTest", [&](const Json& args) {
        const Json a = args.is_array() && !args.empty() && args[0].is_object() ? args[0] : Json::object();
        const auto file = eu::path_from_utf8(a.value("path", arg_string(args, 0)));
        // Texte courant du document (non enregistre compris).
        std::string text = a.value("text", std::string());
        if (text.empty()) text = pages.text_of(file);
        auto [target, created] = java.test_for(file, text);
        mod.open_file(target, created ? 1 : 0);
        return Json{{"path", eu::path_to_utf8(target)}, {"created", created}};
    });
    mod.command("uml.openProject", [&](const Json& args) {
        const auto dir = arg_string(args, 0, "dir");
        java.open_diagram(dir.empty() ? (java.current() ? java.current()->dir : mod.workspace()) : eu::path_from_utf8(dir));
        return Json();
    });
    mod.command("uml.extract", [&](const Json& args) { return java.uml_extract(args); });
    mod.command("uml.generate", [&](const Json& args) { return java.uml_generate(args); });
    mod.command("uml.export", [&](const Json& args) { return java.uml_export(args); });

    // Editeur de diagrammes (Mod API 1.5) : l'interface dessine le graphe,
    // le sens UML reste ici.
    uml::Editor diagrams;
    diagrams.extract = [&](const Json& model, const std::string& path) {
        return java.uml_extract(Json::array({Json{{"model", model}, {"file", path}}}));
    };
    diagrams.generate = [&](const Json& model, const std::string& path) {
        return java.uml_generate(Json::array({Json{{"model", model}, {"file", path}}}));
    };
    diagrams.export_plantuml = [&](const Json& model, const std::string& path) {
        return java.uml_export(Json::array({Json{{"model", model}, {"file", path}}}));
    };
    mod.on_request("editor/open", [&](const Json& p) {
        return diagrams.open(p.value("session", std::string()), p.value("path", std::string()), p.value("text", std::string()));
    });
    mod.on_request("editor/edit", [&](const Json& p) { return diagrams.edit(p.value("session", std::string()), p.value("edit", Json::object())); });
    mod.on_request("editor/save", [&](const Json& p) { return diagrams.save(p.value("session", std::string())); });
    mod.on_notification("editor/close", [&](const Json& p) { diagrams.close(p.value("session", std::string())); });
    return mod.run();
}
