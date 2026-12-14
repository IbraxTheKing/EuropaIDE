#include "node_tools.hpp"

#include <charconv>
#include <stdexcept>

#include "europa/base/path.hpp"
#include "europa/process/process.hpp"

namespace fs = std::filesystem;

namespace eu::nodetools {

namespace {

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

void run_spec_checked(const process::Spec& spec, const std::string& what, const Output& output) {
    auto r = process::run(spec);
    if (!r) {
        throw std::runtime_error(what + " : " + r.error().message() +
                                 (r.error().code() == ErrorCode::NotFound ? " (installez-le ou installez Node.js vous-même)" : ""));
    }
    const auto text = trim(r->out + r->err);
    if (!text.empty() && output) output(text);
    if (r->exit_code != 0) throw std::runtime_error(what + " en échec (code " + std::to_string(r->exit_code) + ")");
}

}  // namespace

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

fs::path node_in(const fs::path& dist, bool windows) {
    return windows ? dist / "node.exe" : dist / "bin" / "node";
}

fs::path npm_cli_for(const fs::path& node, bool windows) {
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

int node_major_of(const fs::path& node) {
    auto v = process::run({node, {"--version"}, {}, {}});
    return v && v->exit_code == 0 ? node_major(v->out) : 0;
}

fs::path find_node(const fs::path& components, const std::string& configured, int min_major) {
    if (!configured.empty()) {
        const auto path = path_from_utf8(configured);
        if (!fs::exists(path)) throw std::runtime_error("nodePath introuvable : " + configured);
        return path;
    }
    const auto local = node_in(components / "node" / std::string(kNodeVersion), kWindows);
    if (fs::exists(local)) return local;
    if (auto system = process::find_executable("node")) {
        if (node_major_of(*system) >= min_major) return *system;
    }
    return {};
}

fs::path install_node(const fs::path& components, std::string_view platform, const Output& output) {
    const auto archive = node_archive(platform, kNodeVersion);
    const fs::path dir = components / "node";
    fs::create_directories(dir);
    const fs::path file = dir / archive.file;
    if (output) output("Téléchargement de Node.js " + std::string(kNodeVersion) + " : " + archive.url);
    run_checked("curl", {"-fsSL", "--retry", "3", "-o", path_to_utf8(file), archive.url}, dir, "téléchargement de Node.js", output);
    if (output) output("Extraction de " + archive.file);
    // tar sait lire .zip sous Windows (bsdtar, Windows 10 et suivants).
    run_checked("tar", {"-xf", path_to_utf8(file), "-C", path_to_utf8(dir)}, dir, "extraction de Node.js", output);
    std::error_code ec;
    fs::remove(file, ec);
    const fs::path target = dir / std::string(kNodeVersion);
    fs::remove_all(target, ec);
    fs::rename(dir / archive.folder, target, ec);
    if (ec) throw std::runtime_error("installation de Node.js : " + ec.message());
    return node_in(target, kWindows);
}

std::pair<fs::path, std::vector<std::string>> npm_command(const fs::path& node) {
    const fs::path cli = npm_cli_for(node, kWindows);
    if (fs::exists(cli)) return {node, {path_to_utf8(cli)}};
    if (auto npm = process::find_executable("npm")) return {*npm, {}};
    throw std::runtime_error("npm est introuvable à côté de " + path_to_utf8(node));
}

std::string path_with_node(const fs::path& node) {
    auto path = process::get_env("PATH").value_or("");
    return path_to_utf8(node.parent_path()) + (kWindows ? ";" : ":") + path;
}

void npm_install(const fs::path& node, const fs::path& prefix, const std::vector<std::string>& packages, const Output& output) {
    fs::create_directories(prefix);
    std::string list;
    for (const auto& p : packages) list += (list.empty() ? "" : ", ") + p;
    if (output) output("Installation de " + list + " avec npm");
    auto [program, args] = npm_command(node);
    for (const char* a : {"install", "--no-audit", "--no-fund", "--omit=dev", "--prefix"}) args.emplace_back(a);
    args.push_back(path_to_utf8(prefix));
    args.insert(args.end(), packages.begin(), packages.end());
    // npm lance node pour les scripts : il doit etre dans le PATH.
    run_spec_checked(process::Spec{program, args, prefix, {{"PATH", path_with_node(node)}}}, "installation de " + list, output);
}

void run_checked(const std::string& program, const std::vector<std::string>& args, const fs::path& cwd, const std::string& what,
                 const Output& output) {
    run_spec_checked(process::Spec{program, args, cwd, {}}, what, output);
}

}  // namespace eu::nodetools
