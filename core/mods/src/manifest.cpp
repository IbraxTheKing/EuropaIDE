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
        if (auto mem = rt->find("maxMemoryMb"); mem != rt->end()) {
            if (!mem->is_number_unsigned() || mem->get<std::uint64_t>() < 16) {
                return make_error(ErrorCode::Parse, m.id + " : runtime.maxMemoryMb doit etre un entier >= 16");
            }
            m.memory_limit_mb = mem->get<std::uint64_t>();
        }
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
    if (auto e = j.find("engines"); e != j.end() && e->is_object()) {
        m.engine_core = str(*e, "core");
        m.engine_mod_api = str(*e, "modApi");
    }
    m.platforms = strings(j, "platforms");
    if (auto d = j.find("dependencies"); d != j.end() && d->is_object()) {
        auto read = [&](std::string_view key, std::vector<Dependency>& out) {
            auto it = d->find(key);
            if (it == d->end() || !it->is_object()) return;
            for (const auto& [id, spec] : it->items()) {
                Dependency dep;
                dep.id = id;
                if (spec.is_string()) {
                    dep.range = spec.get<std::string>();
                } else if (spec.is_object()) {
                    dep.range = str(spec, "version", "*");
                    dep.presence = str(spec, "presence", "required");
                }
                out.push_back(std::move(dep));
            }
        };
        read("mods", m.mod_dependencies);
        read("capabilities", m.capability_dependencies);
    }
    if (auto p = j.find("provides"); p != j.end() && p->is_object()) m.provides = *p;
    if (auto p = j.find("services"); p != j.end() && p->is_object()) m.services = *p;
    if (auto ps = j.find("permissions"); ps != j.end() && ps->is_array()) {
        for (const auto& p : *ps) {
            if (!p.is_object() || str(p, "id").empty()) continue;
            Permission perm;
            perm.id = str(p, "id");
            if (auto sc = p.find("scope"); sc != p.end() && sc->is_object()) perm.scope = *sc;
            perm.reason = str(p, "reason");
            m.permissions.push_back(std::move(perm));
        }
    }
    m.namespaces.push_back(m.id);
    if (auto cmds = m.contributes.find("commands"); cmds != m.contributes.end() && cmds->is_array()) {
        for (const auto& c : *cmds) {
            const auto id = str(c, "id");
            const auto dot = id.find('.');
            if (dot == std::string::npos || dot == 0) continue;
            auto ns = id.substr(0, dot);
            if (std::find(m.namespaces.begin(), m.namespaces.end(), ns) == m.namespaces.end()) m.namespaces.push_back(std::move(ns));
        }
    }
    if (auto s = m.contributes.find("settings"); s != m.contributes.end()) {
        if (s->is_object()) {
            m.settings_schema = *s;
        } else if (s->is_string()) {
            const auto file = dir / path_from_utf8(s->get<std::string>());
            std::ifstream in(file, std::ios::binary);
            if (in) {
                std::stringstream ss;
                ss << in.rdbuf();
                Json schema = Json::parse(ss.str(), nullptr, false, /*ignore_comments=*/true);
                if (schema.is_object()) m.settings_schema = std::move(schema);
            }
        }
    }
    return m;
}

bool Manifest::owns_name(std::string_view wanted_name) const {
    for (const auto& ns : namespaces) {
        if (wanted_name.size() > ns.size() && wanted_name.starts_with(ns) && wanted_name[ns.size()] == '.') return true;
    }
    return false;
}

const Permission* Manifest::permission(std::string_view wanted) const {
    for (const auto& p : permissions) {
        if (p.id == wanted) return &p;
    }
    return nullptr;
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
    return !WorkspaceIndex::scan({root}).find(pattern).empty();
}

namespace {

const std::set<std::string>& skipped_dirs() {
    static const std::set<std::string> s{".git", "node_modules", "build", "target", ".cache", "out", ".gradle", ".idea", ".vs", ".venv", "__pycache__", "dist", ".kotlin"};
    return s;
}

}  // namespace

bool is_skipped_dir(std::string_view name) { return skipped_dirs().contains(std::string(name)); }

WorkspaceIndex WorkspaceIndex::scan(const std::vector<std::filesystem::path>& roots, int max_depth, std::size_t max_entries) {
    WorkspaceIndex index;
    for (const auto& root : roots) {
        std::error_code ec;
        if (root.empty() || !std::filesystem::is_directory(root, ec)) continue;
        auto it = std::filesystem::recursive_directory_iterator(root, std::filesystem::directory_options::skip_permission_denied, ec);
        for (; !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            if (index.entries_.size() >= max_entries) {
                index.truncated_ = true;
                break;
            }
            const auto name = path_to_utf8(it->path().filename());
            const bool dir = it->is_directory(ec);
            auto rel = path_to_utf8(it->path().lexically_relative(root));
            std::replace(rel.begin(), rel.end(), '\\', '/');
            index.entries_.push_back({std::move(rel), name, dir});
            if (dir && (it.depth() + 1 >= max_depth || skipped_dirs().contains(name))) it.disable_recursion_pending();
        }
    }
    return index;
}

std::string WorkspaceIndex::find(std::string_view pattern) const {
    if (pattern.starts_with("**/")) {
        const auto name = pattern.substr(3);
        // Les dossiers ignores (node_modules…) ne sont pas parcourus.
        for (const auto& e : entries_) {
            if (glob_match(name, e.name)) return e.rel;
        }
        return {};
    }
    // Chemin relatif a un dossier : joker dans le dernier composant seulement.
    const auto slash = pattern.rfind('/');
    const std::string_view parent = slash == std::string_view::npos ? std::string_view() : pattern.substr(0, slash);
    const std::string_view name = slash == std::string_view::npos ? pattern : pattern.substr(slash + 1);
    for (const auto& e : entries_) {
        const auto s = e.rel.rfind('/');
        const std::string_view eparent = s == std::string::npos ? std::string_view() : std::string_view(e.rel).substr(0, s);
        if (eparent == parent && glob_match(name, e.name)) return e.rel;
    }
    return {};
}

}  // namespace eu::mods
