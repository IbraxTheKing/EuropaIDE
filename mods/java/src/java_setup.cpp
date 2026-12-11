#include "java_setup.hpp"

#include <fstream>
#include <iterator>

#include <cctype>
#include <cstdint>
#include <regex>

#include "europa/base/path.hpp"
#include "europa/process/process.hpp"

namespace fs = std::filesystem;

namespace eu::javamod {

const std::vector<JdtlsRelease>& jdtls_releases() {
    static const std::vector<JdtlsRelease> releases{
        {25, "1.64.0", "202612071418"},
        {21, "1.54.0", "202511261751"},
    };
    return releases;
}

std::optional<JdtlsRelease> jdtls_for(int java_major) {
    for (const auto& r : jdtls_releases()) {
        if (java_major >= r.min_java) return r;
    }
    return std::nullopt;
}

std::string jdtls_url(const JdtlsRelease& r) {
    return "https://download.eclipse.org/jdtls/milestones/" + r.version + "/jdt-language-server-" + r.version + "-" + r.stamp + ".tar.gz";
}

std::string java_debug_url() {
    const std::string v(kJavaDebugVersion);
    return "https://repo1.maven.org/maven2/com/microsoft/java/com.microsoft.java.debug.plugin/" + v +
           "/com.microsoft.java.debug.plugin-" + v + ".jar";
}

std::string kotlin_version_from_release(std::string_view json) {
    static const std::regex re(R"re("tag_name"\s*:\s*"(?:kotlin-lsp/)?v?(\d+\.\d+(?:\.\d+)?)")re");
    std::cmatch m;
    if (!std::regex_search(json.data(), json.data() + json.size(), m, re)) return {};
    return m[1].str();
}

std::string kotlin_server_url(std::string_view platform, std::string_view version) {
    const std::string v(version);
    const bool arm = platform.ends_with("arm64");
    std::string suffix;
    if (platform.starts_with("windows")) {
        suffix = arm ? "-aarch64.win.zip" : ".win.zip";
    } else if (platform.starts_with("macos")) {
        suffix = arm ? "-aarch64.sit" : ".sit";
    } else {
        suffix = arm ? "-aarch64.tar.gz" : ".tar.gz";
    }
    return "https://download.jetbrains.com/language-server/kotlin-server/" + v + "/kotlin-server-" + v + suffix;
}

std::string temurin_url(std::string_view platform, int major) {
    std::string os = platform.starts_with("windows") ? "windows" : platform.starts_with("macos") ? "mac" : "linux";
    std::string arch = platform.ends_with("arm64") ? "aarch64" : "x64";
    return "https://api.adoptium.net/v3/binary/latest/" + std::to_string(major) + "/ga/" + os + "/" + arch +
           "/jdk/hotspot/normal/eclipse";
}

int java_major(std::string_view out) {
    static const std::regex re(R"re(version "(\d+)(?:\.(\d+))?)re");
    std::cmatch m;
    if (!std::regex_search(out.data(), out.data() + out.size(), m, re)) return 0;
    int major = std::stoi(m[1].str());
    if (major == 1 && m[2].matched) major = std::stoi(m[2].str());  // 1.8 -> 8
    return major;
}

fs::path java_in(const fs::path& home, bool windows) {
    const char* exe = windows ? "java.exe" : "java";
    for (const auto& candidate : {home / "bin" / exe, home / "Contents" / "Home" / "bin" / exe}) {
        std::error_code ec;
        if (fs::exists(candidate, ec)) return candidate;
    }
    return {};
}

fs::path find_jdk_home(const fs::path& dir, bool windows) {
    if (!java_in(dir, windows).empty()) return dir;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (!e.is_directory(ec)) continue;
        if (auto j = java_in(e.path(), windows); !j.empty()) return j.parent_path().parent_path();
    }
    return {};
}

std::string jdtls_config_dir(std::string_view platform) {
    std::string base = platform.starts_with("windows") ? "config_win" : platform.starts_with("macos") ? "config_mac" : "config_linux";
    if (platform.ends_with("arm64") && !platform.starts_with("windows")) base += "_arm";
    return base;
}

std::vector<std::string> jdtls_args(const fs::path& jdtls_dir, const fs::path& config_dir, const fs::path& data_dir, const fs::path& lombok) {
    fs::path launcher;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(jdtls_dir / "plugins", ec)) {
        const auto name = path_to_utf8(e.path().filename());
        if (name.starts_with("org.eclipse.equinox.launcher_") && name.ends_with(".jar")) launcher = e.path();
    }
    std::vector<std::string> args{"-Declipse.application=org.eclipse.jdt.ls.core.id1",
                                  "-Dosgi.bundles.defaultStartLevel=4",
                                  "-Declipse.product=org.eclipse.jdt.ls.core.product",
                                  "-Dosgi.checkConfiguration=true",
                                  "-Dlog.level=ALL",
                                  "-Xms256m",
                                  "-Xmx2G",
                                  "-XX:+UseParallelGC",
                                  "--add-modules=ALL-SYSTEM",
                                  "--add-opens",
                                  "java.base/java.util=ALL-UNNAMED",
                                  "--add-opens",
                                  "java.base/java.lang=ALL-UNNAMED"};
    if (!lombok.empty()) args.push_back("-javaagent:" + path_to_utf8(lombok));
    args.insert(args.end(), {"-jar", path_to_utf8(launcher), "-configuration", path_to_utf8(config_dir), "-data", path_to_utf8(data_dir)});
    return args;
}

std::string workspace_hash(const fs::path& workspace) {
    // FNV-1a 64 bits : stable d'une execution a l'autre (std::hash ne l'est pas).
    std::uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : path_to_utf8(workspace)) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    static const char* digits = "0123456789abcdef";
    std::string out;
    for (int i = 0; i < 16; ++i) out.push_back(digits[(h >> (60 - 4 * i)) & 0xF]);
    return path_to_utf8(workspace.filename()) + "-" + out;
}

fs::path find_kotlin_launcher(const fs::path& dir, bool windows) {
    const std::vector<std::string> names =
        // kotlin-lsp.cmd est obsolete : intellij-server.exe d'abord.
        windows ? std::vector<std::string>{"intellij-server.exe", "intellij-server.bat", "intellij-server.cmd", "kotlin-lsp.cmd", "kotlin-lsp.bat"}
                : std::vector<std::string>{"intellij-server", "kotlin-lsp.sh", "kotlin-lsp"};
    // Le lanceur est dans bin/ du dossier extrait, parfois un niveau plus bas.
    std::vector<fs::path> roots{dir};
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (e.is_directory(ec)) roots.push_back(e.path());
    }
    for (const auto& root : roots) {
        for (const auto& name : names) {
            for (const auto& candidate : {root / "bin" / name, root / name}) {
                if (fs::exists(candidate, ec)) return candidate;
            }
        }
    }
    return {};
}

Json jdtls_settings(const Json& user) {
    Json java{{"import", {{"maven", {{"enabled", true}}}, {"gradle", {{"enabled", true}, {"wrapper", {{"enabled", true}}}}}}},
              {"configuration", {{"updateBuildConfiguration", "automatic"}}},
              {"completion", {{"enabled", true}, {"guessMethodArguments", true}, {"importOrder", {"java", "javax", "org", "com", ""}}}},
              {"autobuild", {{"enabled", true}}},
              {"maven", {{"downloadSources", true}}},
              {"eclipse", {{"downloadSources", true}}},
              {"signatureHelp", {{"enabled", true}}},
              {"format", {{"enabled", true}}},
              {"sources", {{"organizeImports", {{"starThreshold", 99}, {"staticStarThreshold", 99}}}}},
              {"codeGeneration", {{"generateComments", false}, {"useBlocks", true}}}};
    // Parametres de l'utilisateur ({"java": {...}}) par-dessus les notres.
    if (user.is_object() && user.contains("java") && user["java"].is_object()) java.merge_patch(user["java"]);
    return Json{{"java", java}};
}

std::optional<JdkInfo> parse_jdk_release(std::string_view text) {
    auto value = [&](std::string_view key) -> std::string {
        std::size_t pos = 0;
        while (pos < text.size()) {
            auto end = text.find('\n', pos);
            if (end == std::string_view::npos) end = text.size();
            auto line = text.substr(pos, end - pos);
            pos = end + 1;
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            if (!line.starts_with(key) || line.size() <= key.size() || line[key.size()] != '=') continue;
            auto v = line.substr(key.size() + 1);
            if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
            return std::string(v);
        }
        return {};
    };
    JdkInfo info;
    info.version = value("JAVA_VERSION");
    if (info.version.empty()) return std::nullopt;
    info.vendor = value("IMPLEMENTOR");
    info.major = java_major("version \"" + info.version + "\"");
    if (info.major == 0) return std::nullopt;
    return info;
}

std::optional<JdkInfo> read_jdk(const fs::path& dir, bool windows) {
    std::error_code ec;
    for (const auto& home : {dir, dir / "Contents" / "Home"}) {
        if (!fs::exists(home / "bin" / (windows ? "java.exe" : "java"), ec)) continue;
        std::ifstream in(home / "release", std::ios::binary);
        if (!in) continue;
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        auto info = parse_jdk_release(text);
        if (!info) continue;
        info->home = home;
        return info;
    }
    return std::nullopt;
}

std::vector<fs::path> jdk_search_dirs(std::string_view platform, const fs::path& home, const std::vector<fs::path>& program_files) {
    std::vector<fs::path> dirs;
    if (platform.starts_with("windows")) {
        for (const auto& pf : program_files) {
            for (const char* vendor : {"Java", "Eclipse Adoptium", "Eclipse Foundation", "Microsoft", "Zulu", "Amazon Corretto", "BellSoft",
                                       "Semeru", "OpenJDK", "RedHat", "GraalVM"}) {
                dirs.push_back(pf / vendor);
            }
        }
    } else if (platform.starts_with("macos")) {
        dirs.push_back("/Library/Java/JavaVirtualMachines");
        if (!home.empty()) dirs.push_back(home / "Library" / "Java" / "JavaVirtualMachines");
        dirs.push_back("/opt/homebrew/opt");
    } else {
        dirs.push_back("/usr/lib/jvm");
        dirs.push_back("/usr/java");
        dirs.push_back("/opt/java");
    }
    if (!home.empty()) {
        dirs.push_back(home / ".jdks");
        dirs.push_back(home / ".sdkman" / "candidates" / "java");
        dirs.push_back(home / ".asdf" / "installs" / "java");
    }
    return dirs;
}

std::string execution_environment(int major) {
    return major <= 8 ? "JavaSE-1." + std::to_string(major) : "JavaSE-" + std::to_string(major);
}

void apply_project_jdk(Json& settings, const JdkInfo& jdk) {
    Json& java = settings["java"];
    const std::string home = path_to_utf8(jdk.home);
    java["configuration"]["runtimes"] = Json::array({Json{{"name", execution_environment(jdk.major)}, {"path", home}, {"default", true}}});
    java["import"]["gradle"]["java"]["home"] = home;
}

fs::path default_components_dir() {
#if defined(_WIN32)
    if (auto d = process::get_env("LOCALAPPDATA")) return path_from_utf8(*d) / "EuropaIDE" / "components";
#elif defined(__APPLE__)
    if (auto h = process::get_env("HOME")) return path_from_utf8(*h) / "Library" / "Application Support" / "EuropaIDE" / "components";
#else
    if (auto x = process::get_env("XDG_DATA_HOME"); x && !x->empty()) return path_from_utf8(*x) / "europaide" / "components";
    if (auto h = process::get_env("HOME")) return path_from_utf8(*h) / ".local" / "share" / "europaide" / "components";
#endif
    return fs::temp_directory_path() / "europaide-components";
}

std::string file_uri(const fs::path& path) {
    std::string p = path_to_utf8(path);
    for (auto& c : p) {
        if (c == '\\') c = '/';
    }
    if (!p.starts_with("/")) p = "/" + p;  // C:/… sous Windows
    std::string out = "file://";
    static const char* hex = "0123456789ABCDEF";
    for (unsigned char c : p) {
        if (std::isalnum(c) || std::string_view("/-._~:").find(static_cast<char>(c)) != std::string_view::npos) {
            out.push_back(static_cast<char>(c));
        } else {
            out += '%';
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 15]);
        }
    }
    return out;
}

Json jdtls_initialization_options(const fs::path& workspace, const std::vector<fs::path>& bundles, const Json& settings) {
    Json b = Json::array();
    for (const auto& p : bundles) b.push_back(path_to_utf8(p));
    return Json{{"bundles", b},
                {"workspaceFolders", Json::array({file_uri(workspace)})},
                {"settings", settings},
                {"extendedClientCapabilities",
                 {{"classFileContentsSupport", true},
                  {"progressReportProvider", false},
                  {"overrideMethodsPromptSupport", false},
                  {"hashCodeEqualsPromptSupport", false},
                  {"advancedOrganizeImportsSupport", false},
                  {"generateToStringPromptSupport", false},
                  {"advancedGenerateAccessorsSupport", false},
                  {"generateConstructorsPromptSupport", false},
                  {"generateDelegateMethodsPromptSupport", false},
                  {"advancedExtractRefactoringSupport", false},
                  {"moveRefactoringSupport", false},
                  {"clientHoverProvider", false},
                  {"clientDocumentSymbolProvider", false},
                  {"gradleChecksumWrapperPromptSupport", false},
                  {"resolveAdditionalTextEditsSupport", true},
                  {"inferSelectionSupport", Json::array()},
                  {"actionableRuntimeNotificationSupport", false},
                  {"onCompletionItemSelectedCommand", nullptr},
                  {"skipProjectConfiguration", false}}},
                {"triggerFiles", Json::array()}};
}

}  // namespace eu::javamod
