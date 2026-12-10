#include "europa/mods/manifest.hpp"

#include <algorithm>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>

#include "europa/base/path.hpp"

namespace eu::mods {

namespace {

std::vector<std::string> strings(const Json& j, std::string_view key) {
    std::vector<std::string> out;
    if (auto it = j.find(key); it != j.end() && it->is_array()) {
        for (const auto& v : *it) {
            if (v.is_string()) out.push_back(v.get<std::string>());
        }
    }
    return out;
}

std::string str(const Json& j, std::string_view key, std::string fallback = {}) {
    if (auto it = j.find(key); it != j.end() && it->is_string()) return it->get<std::string>();
    return fallback;
}

}  // namespace

std::string_view current_platform() noexcept {
#if defined(_WIN32)
#define EUROPA_OS "windows"
#elif defined(__APPLE__)
#define EUROPA_OS "macos"
#else
#define EUROPA_OS "linux"
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
    return EUROPA_OS "-arm64";
#else
    return EUROPA_OS "-x64";
#endif
#undef EUROPA_OS
}

std::string expand_variables(std::string_view text, const Manifest& mod) {
#if defined(_WIN32)
    constexpr std::string_view exe = ".exe", libext = ".dll";
#elif defined(__APPLE__)
    constexpr std::string_view exe = "", libext = ".dylib";
#else
    constexpr std::string_view exe = "", libext = ".so";
#endif
    std::string out;
    std::size_t i = 0;
    while (i < text.size()) {
        if (text.substr(i, 2) == "${") {
            const auto end = text.find('}', i);
            if (end != std::string_view::npos) {
                const auto name = text.substr(i + 2, end - i - 2);
                if (name == "exe") {
                    out += exe;
                } else if (name == "libext") {
                    out += libext;
                } else if (name == "platform") {
                    out += current_platform();
                } else if (name == "modDir") {
                    out += path_to_utf8(mod.dir);
                } else {
                    out.append(text.substr(i, end - i + 1));
                }
                i = end + 1;
                continue;
            }
        }
        out += text[i++];
    }
    return out;
}

Expected<Manifest> parse_manifest(const Json& j, const std::filesystem::path& dir) {
    if (!j.is_object()) return make_error(ErrorCode::Parse, "le manifeste n'est pas un objet JSON");
    if (j.value("manifestVersion", 0) != 1) return make_error(ErrorCode::Unsupported, "manifestVersion doit valoir 1");
    Manifest m;
    m.raw = j;
    m.dir = dir;
    m.id = str(j, "id");
    m.name = str(j, "name", m.id);
    m.version = str(j, "version");
    m.description = str(j, "description");
    m.category = str(j, "category");
    static const std::regex id_re(R"(^[a-z0-9]+(\.[a-z0-9-]+)+$)");
    if (!std::regex_match(m.id, id_re)) return make_error(ErrorCode::Parse, "identifiant invalide : « " + m.id + " »");
    if (m.version.empty()) return make_error(ErrorCode::Parse, m.id + " : version manquante");
    m.activation = strings(j, "activation");
    if (auto rt = j.find("runtime"); rt != j.end() && rt->is_object()) {
        m.isolation = str(*rt, "isolation", m.isolation);
        m.restart_policy = str(*rt, "restartPolicy", m.restart_policy);
    }
    if (auto c = j.find("contributes"); c != j.end() && c->is_object()) m.contributes = *c;
    if (auto ep = j.find("entryPoints"); ep != j.end() && ep->is_object()) {
        if (auto p = ep->find("process"); p != ep->end() && p->is_object()) {
            ProcessEntry pe;
            pe.executable = str(*p, "executable");
            pe.args = strings(*p, "args");
            if (pe.executable.empty()) return make_error(ErrorCode::Parse, m.id + " : entryPoints.process.executable manquant");
            if (str(*p, "transport", "stdio") != "stdio") return make_error(ErrorCode::Unsupported, m.id + " : seul le transport stdio est pris en charge");
            m.process = std::move(pe);
        }
        if (auto ls = ep->find("languageServers"); ls != ep->end() && ls->is_array()) {
            for (const auto& s : *ls) {
                if (!s.is_object()) continue;
                ExternalServer es;
                es.id = str(s, "id");
                es.command = str(s, "command");
                es.args = strings(s, "args");
                es.languages = strings(s, "languages");
                es.raw = s;
                m.language_servers.push_back(std::move(es));
            }
        }
    }
    return m;
}

Expected<Manifest> load_manifest(const std::filesystem::path& mod_json) {
    std::ifstream in(mod_json, std::ios::binary);
    if (!in) return make_error(ErrorCode::NotFound, path_to_utf8(mod_json));
    std::stringstream ss;
    ss << in.rdbuf();
    Json j = Json::parse(ss.str(), nullptr, false, /*ignore_comments=*/true);
    if (j.is_discarded()) return make_error(ErrorCode::Parse, path_to_utf8(mod_json) + " : JSON invalide");
    auto m = parse_manifest(j, mod_json.parent_path());
    if (!m) return make_error(m.error().code(), path_to_utf8(mod_json) + " : " + m.error().message());
    return m;
}

Discovery discover(const std::vector<std::filesystem::path>& dirs) {
    Discovery d;
    std::set<std::string> seen;
    for (const auto& dir : dirs) {
        std::error_code ec;
        if (!std::filesystem::is_directory(dir, ec)) continue;
        std::vector<std::filesystem::path> candidates;
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            if (entry.is_directory(ec) && std::filesystem::exists(entry.path() / "mod.json", ec)) {
                candidates.push_back(entry.path() / "mod.json");
            }
        }
        std::sort(candidates.begin(), candidates.end());
        for (const auto& c : candidates) {
            auto m = load_manifest(c);
            if (!m) {
                d.errors.push_back(m.error().message());
                continue;
            }
            if (!seen.insert(m->id).second) continue;
            d.mods.push_back(std::move(*m));
        }
    }
    return d;
}

bool glob_match(std::string_view p, std::string_view s) {
    std::size_t pi = 0, si = 0, star = std::string_view::npos, mark = 0;
    while (si < s.size()) {
        if (pi < p.size() && (p[pi] == '?' || p[pi] == s[si])) {
            ++pi, ++si;
        } else if (pi < p.size() && p[pi] == '*') {
            star = pi++;
            mark = si;
        } else if (star != std::string_view::npos) {
            pi = star + 1;
            si = ++mark;
        } else {
            return false;
        }
    }
    while (pi < p.size() && p[pi] == '*') ++pi;
    return pi == p.size();
}

bool workspace_contains(const std::filesystem::path& root, std::string_view pattern) {
    std::error_code ec;
    if (!pattern.starts_with("**/")) {
        if (pattern.find_first_of("*?") == std::string_view::npos) return std::filesystem::exists(root / path_from_utf8(pattern), ec);
        const auto rel = path_from_utf8(pattern);
        const auto parent = root / rel.parent_path();
        const auto name = path_to_utf8(rel.filename());
        for (const auto& e : std::filesystem::directory_iterator(parent, ec)) {
            if (glob_match(name, path_to_utf8(e.path().filename()))) return true;
        }
        return false;
    }
    const std::string name(pattern.substr(3));
    constexpr int max_depth = 6;
    constexpr int max_entries = 20000;
    int count = 0;
    auto it = std::filesystem::recursive_directory_iterator(root, std::filesystem::directory_options::skip_permission_denied, ec);
    for (; !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        if (++count > max_entries) break;
        const auto filename = path_to_utf8(it->path().filename());
        if (glob_match(name, filename)) return true;
        if (it->is_directory(ec)) {
            static const std::set<std::string> skipped{".git", "node_modules", "build", "target", ".cache", "out"};
            if (it.depth() >= max_depth || skipped.contains(filename)) it.disable_recursion_pending();
        }
    }
    return false;
}

}  // namespace eu::mods
