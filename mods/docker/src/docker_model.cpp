#include "docker_model.hpp"

#include <algorithm>
#include <cctype>
#include <set>

#include "europa/base/path.hpp"

namespace eu::dockermod {

namespace {

std::vector<std::vector<std::string>> rows(std::string_view text, std::size_t min_fields) {
    std::vector<std::vector<std::string>> out;
    while (!text.empty()) {
        const auto eol = text.find('\n');
        std::string_view line = text.substr(0, eol);
        text.remove_prefix(eol == std::string_view::npos ? text.size() : eol + 1);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.empty()) continue;
        std::vector<std::string> f;
        while (true) {
            const auto tab = line.find('\t');
            f.emplace_back(line.substr(0, tab));
            if (tab == std::string_view::npos) break;
            line.remove_prefix(tab + 1);
        }
        if (f.size() >= min_fields) out.push_back(std::move(f));
    }
    return out;
}

std::string lower(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

Json action(std::string_view id, std::string_view title, std::string_view icon, bool destructive = false) {
    Json a{{"id", id}, {"title", title}, {"icon", icon}};
    if (destructive) a["destructive"] = true;
    return a;
}

Json remove_action(const UiState& ui, const std::string& item, std::string_view title) {
    if (ui.armed == item) return action("remove", "Confirmer : " + std::string(title), "warning", true);
    return action("remove", std::string(title) + "…", "delete");
}

std::string dirname(std::string_view p) {
    const auto slash = p.rfind('/');
    return slash == std::string_view::npos ? std::string() : std::string(p.substr(0, slash));
}

std::string basename(std::string_view p) {
    const auto slash = p.rfind('/');
    return std::string(slash == std::string_view::npos ? p : p.substr(slash + 1));
}

}  // namespace

std::string Image::reference() const {
    if (repository.empty() || repository == "<none>") return id;
    if (tag.empty() || tag == "<none>") return repository;
    return repository + ":" + tag;
}

std::vector<Container> parse_containers(std::string_view text) {
    std::vector<Container> out;
    for (auto& f : rows(text, 5)) out.push_back(Container{f[0], f[1], f[2], lower(f[3]), f[4]});
    return out;
}

std::vector<Image> parse_images(std::string_view text) {
    std::vector<Image> out;
    for (auto& f : rows(text, 4)) out.push_back(Image{f[0], f[1], f[2], f[3]});
    return out;
}

std::vector<Volume> parse_volumes(std::string_view text) {
    std::vector<Volume> out;
    for (auto& f : rows(text, 1)) out.push_back(Volume{f[0], f.size() > 1 ? f[1] : std::string()});
    return out;
}

bool is_compose_file(std::string_view name) {
    const auto n = lower(name);
    return n == "compose.yaml" || n == "compose.yml" || ((n.starts_with("docker-compose")) && (n.ends_with(".yml") || n.ends_with(".yaml")));
}

bool is_dockerfile(std::string_view name) {
    const auto n = lower(name);
    return n == "dockerfile" || n.starts_with("dockerfile.") || n.ends_with(".dockerfile") || n == "containerfile";
}

void scan_workspace(const std::filesystem::path& root, std::vector<std::string>& compose, std::vector<std::string>& dockerfiles) {
    static const std::set<std::string> skipped{".git", "node_modules", "build", "target", ".cache", "out", ".venv", "vendor"};
    std::error_code ec;
    auto it = std::filesystem::recursive_directory_iterator(root, std::filesystem::directory_options::skip_permission_denied, ec);
    int count = 0;
    for (; !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        if (++count > 20000) break;
        const auto name = path_to_utf8(it->path().filename());
        if (it->is_directory(ec)) {
            if (it.depth() >= 5 || skipped.contains(name)) it.disable_recursion_pending();
            continue;
        }
        const auto generic = it->path().lexically_relative(root).generic_u8string();
        const std::string rel(reinterpret_cast<const char*>(generic.data()), generic.size());
        if (is_compose_file(name)) compose.push_back(rel);
        if (is_dockerfile(name)) dockerfiles.push_back(rel);
    }
    std::sort(compose.begin(), compose.end());
    std::sort(dockerfiles.begin(), dockerfiles.end());
}

std::string image_name_for(std::string_view dockerfile, std::string_view workspace_name) {
    std::string dir = basename(dirname(dockerfile));
    if (dir.empty()) dir = std::string(workspace_name);
    std::string out;
    for (unsigned char c : dir) {
        if (std::isalnum(c)) {
            out += static_cast<char>(std::tolower(c));
        } else if (c == '-' || c == '_' || c == '.') {
            if (!out.empty()) out += static_cast<char>(c);
        } else if (!out.empty() && out.back() != '-') {
            out += '-';
        }
    }
    while (!out.empty() && (out.back() == '-' || out.back() == '.' || out.back() == '_')) out.pop_back();
    return out.empty() ? "image" : out;
}

Json build_view(const Snapshot& s, const UiState& ui) {
    Json view;
    std::size_t running = 0;
    for (const auto& c : s.containers) running += c.running() ? 1 : 0;
    std::string message = s.engine + " " + s.version + " · " + std::to_string(running) + " conteneur(s) actif(s)";
    if (!ui.busy.empty()) message += " — " + ui.busy;
    view["message"] = message;
    view["actions"] = Json::array({action("refresh", "Actualiser", "refresh"),
                                   action("prune", "Supprimer les conteneurs arrêtés", "delete")});

    Json sections = Json::array();
    Json files = Json::array();
    for (const auto& f : s.compose_files) {
        files.push_back({{"id", "f:" + f}, {"label", basename(f)}, {"description", dirname(f)}, {"icon", "document"},
                         {"actions", Json::array({action("up", "Démarrer (up -d)", "play"), action("down", "Arrêter (down)", "stop")})}});
    }
    for (const auto& f : s.dockerfiles) {
        files.push_back({{"id", "d:" + f}, {"label", basename(f)}, {"description", dirname(f)}, {"icon", "build"},
                         {"actions", Json::array({action("build", "Construire l'image", "build")})}});
    }
    sections.push_back({{"title", "Espace de travail"}, {"items", std::move(files)}});

    Json containers = Json::array();
    for (const auto& c : s.containers) {
        const std::string id = "c:" + c.id;
        Json actions = Json::array();
        if (c.running()) {
            actions.push_back(action("stop", "Arrêter", "stop"));
            actions.push_back(action("restart", "Redémarrer", "refresh"));
        } else {
            actions.push_back(action("start", "Démarrer", "play"));
        }
        actions.push_back(action("logs", "Journaux", "logs"));
        actions.push_back(remove_action(ui, id, "Supprimer le conteneur"));
        containers.push_back({{"id", id},
                              {"label", c.name},
                              {"description", c.image + " · " + c.status},
                              {"icon", c.running() ? "play" : "stop"},
                              {"open", false},
                              {"actions", std::move(actions)}});
    }
    sections.push_back({{"title", "Conteneurs"}, {"items", std::move(containers)}});

    Json images = Json::array();
    for (const auto& i : s.images) {
        const std::string id = "i:" + i.id;
        images.push_back({{"id", id},
                          {"label", i.reference()},
                          {"description", i.size},
                          {"icon", "image"},
                          {"open", false},
                          {"actions", Json::array({remove_action(ui, id, "Supprimer l'image")})}});
    }
    sections.push_back({{"title", "Images"}, {"items", std::move(images)}});

    Json volumes = Json::array();
    for (const auto& v : s.volumes) {
        const std::string id = "v:" + v.name;
        volumes.push_back({{"id", id},
                           {"label", v.name.size() > 24 ? v.name.substr(0, 12) + "…" : v.name},
                           {"description", v.driver},
                           {"icon", "volume"},
                           {"open", false},
                           {"actions", Json::array({remove_action(ui, id, "Supprimer le volume")})}});
    }
    sections.push_back({{"title", "Volumes"}, {"items", std::move(volumes)}});
    view["sections"] = std::move(sections);
    if (s.containers.empty() && s.images.empty() && s.compose_files.empty() && s.dockerfiles.empty()) {
        view["empty"] = "Aucun conteneur ni image.";
    }
    return view;
}

Json build_unavailable_view(bool found, std::string_view engine, std::string_view detail) {
    std::string empty;
    if (!found) {
        empty = "Installez Docker Desktop, Docker Engine ou Podman, ou indiquez le chemin de l'exécutable dans le paramètre « path » du Mod.";
    } else {
        empty = "Démarrez " + std::string(engine) + " (Docker Desktop, le service docker, ou « podman machine start »), puis actualisez.";
    }
    if (!detail.empty()) empty += "\n" + std::string(detail);
    return Json{{"message", found ? std::string(engine) + " ne répond pas." : "Ni docker ni podman n'est installé."},
                {"empty", empty},
                {"actions", Json::array({action("refresh", "Actualiser", "refresh")})},
                {"sections", Json::array()}};
}

Json build_status_item(const Snapshot& s) {
    std::size_t running = 0;
    for (const auto& c : s.containers) running += c.running() ? 1 : 0;
    return Json{{"id", "docker.engine"},
                {"text", std::to_string(running)},
                {"icon", "container"},
                {"tooltip", s.engine + " " + s.version + " : " + std::to_string(running) + " conteneur(s) actif(s)"},
                {"command", "docker.refresh"}};
}

std::optional<ItemRef> parse_item(std::string_view id) {
    if (id.size() < 3 || id[1] != ':') return std::nullopt;
    return ItemRef{id[0], std::string(id.substr(2))};
}

}  // namespace eu::dockermod
