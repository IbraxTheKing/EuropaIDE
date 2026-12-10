// Mod Docker et Podman d'EuropaIDE (com.europaide.docker).
//
// Pilote la commande docker (ou podman) du systeme : listes au format a
// tabulations, actions sur les conteneurs, images et volumes, Compose et
// construction d'images depuis les fichiers de l'espace de travail.

#include <atomic>
#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <thread>

#include "docker_model.hpp"
#include "europa/base/path.hpp"
#include "europa/modsdk/mod.hpp"
#include "europa/process/process.hpp"

namespace fs = std::filesystem;
using eu::Json;
using namespace eu::dockermod;

namespace {

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

class DockerMod {
public:
    explicit DockerMod(eu::modsdk::Mod& mod) : mod_(mod) {}

    void start() {
        detect();
        refresh(true);
    }

    void detect() {
        exe_.clear();
        const auto path = mod_.setting("path");
        const auto engine = mod_.setting("engine", "auto");
        std::vector<std::string> candidates;
        if (!path.empty()) {
            candidates = {path};
        } else if (engine == "podman") {
            candidates = {"podman"};
        } else if (engine == "docker") {
            candidates = {"docker"};
        } else {
            candidates = {"docker", "podman"};
        }
        for (const auto& c : candidates) {
            if (auto found = eu::process::find_executable(c)) {
                exe_ = *found;
                const auto stem = eu::path_to_utf8(exe_.stem());
                podman_ = stem.find("podman") != std::string::npos;
                engine_ = podman_ ? "Podman" : "Docker";
                return;
            }
        }
    }

    void refresh(bool force = false) {
        if (exe_.empty()) detect();
        if (exe_.empty()) {
            publish(build_unavailable_view(false, "", ""));
            mod_.set_status(Json{{"id", "docker.engine"}, {"text", ""}});
            return;
        }
        auto version = podman_ ? run({"version", "--format", "{{.Client.Version}}"}) : run({"version", "--format", "{{.Server.Version}}"});
        auto ps = run({"ps", "-a", "--no-trunc", "--format", std::string(kPsFormat)});
        if (!version || version->exit_code != 0 || !ps || ps->exit_code != 0) {
            std::string detail = ps ? trim(ps->err) : ps.error().message();
            publish(build_unavailable_view(true, engine_, detail.substr(0, 300)));
            mod_.set_status(Json{{"id", "docker.engine"}, {"text", ""}});
            return;
        }
        Snapshot s;
        s.engine = engine_;
        s.version = trim(version->out);
        s.containers = parse_containers(ps->out);
        for (auto& c : s.containers) {
            if (c.id.size() > 12) c.id = c.id.substr(0, 12);
        }
        if (auto images = run({"images", "--format", std::string(kImagesFormat)}); images && images->exit_code == 0) {
            s.images = parse_images(images->out);
        }
        if (auto volumes = run({"volume", "ls", "--format", std::string(kVolumesFormat)}); volumes && volumes->exit_code == 0) {
            s.volumes = parse_volumes(volumes->out);
        }
        scan_workspace(mod_.workspace(), s.compose_files, s.dockerfiles);
        snapshot_ = std::move(s);
        render(force);
    }

    void render(bool force = false) {
        publish(build_view(snapshot_, ui_), force);
        mod_.set_status(build_status_item(snapshot_));
    }

    void on_action(const eu::modsdk::ViewAction& a) {
        try {
            handle(a);
        } catch (const std::exception& e) {
            ui_.busy.clear();
            mod_.show_message("error", e.what());
            refresh(true);
        }
    }

    void handle(const eu::modsdk::ViewAction& a) {
        if (a.action != "remove" && !ui_.armed.empty()) {
            ui_.armed.clear();
            render();
        }
        if (a.action == "refresh") return refresh(true);
        if (a.action == "prune") return prune();
        const auto item = parse_item(a.item);
        if (!item) return;
        const std::string& v = item->value;
        if (a.action == "open" && (item->kind == 'f' || item->kind == 'd')) {
            mod_.open_file(mod_.workspace() / eu::path_from_utf8(v));
        } else if (a.action == "up") {
            compose(v, true);
        } else if (a.action == "down") {
            compose(v, false);
        } else if (a.action == "build") {
            build(v);
        } else if (a.action == "start" || a.action == "stop" || a.action == "restart") {
            operation(a.action == "start" ? "Démarrage…" : a.action == "stop" ? "Arrêt…" : "Redémarrage…", {a.action, v});
        } else if (a.action == "logs") {
            logs(v);
        } else if (a.action == "remove") {
            if (ui_.armed != a.item) {
                ui_.armed = a.item;
                return render();
            }
            ui_.armed.clear();
            if (item->kind == 'c') operation("Suppression…", {"rm", "-f", v});
            if (item->kind == 'i') operation("Suppression…", {"rmi", v});
            if (item->kind == 'v') operation("Suppression…", {"volume", "rm", v});
        }
    }

    void compose(std::string file, bool up) {
        require_engine();
        if (file.empty()) {
            if (snapshot_.compose_files.empty()) throw std::runtime_error("Aucun fichier Compose dans l'espace de travail.");
            file = snapshot_.compose_files.front();
        }
        const fs::path path = mod_.workspace() / eu::path_from_utf8(file);
        std::vector<std::string> args{"compose", "-f", eu::path_to_utf8(path)};
        if (up) {
            args.insert(args.end(), {"up", "-d"});
        } else {
            args.push_back("down");
        }
        operation(up ? "Compose : démarrage…" : "Compose : arrêt…", args, path.parent_path());
    }

    void build(const std::string& dockerfile) {
        require_engine();
        const fs::path path = mod_.workspace() / eu::path_from_utf8(dockerfile);
        const auto name = image_name_for(dockerfile, eu::path_to_utf8(mod_.workspace().filename()));
        operation("Construction de " + name + "…", {"build", "-t", name + ":latest", "-f", eu::path_to_utf8(path), eu::path_to_utf8(path.parent_path())});
        mod_.show_message("info", "Image " + name + ":latest construite.");
    }

    void logs(const std::string& id) {
        require_engine();
        auto r = run({"logs", "--tail", "200", id});
        if (!r) throw std::runtime_error(r.error().message());
        std::string name = id;
        for (const auto& c : snapshot_.containers) {
            if (c.id == id) name = c.name;
        }
        mod_.output("── Journaux de " + name + " (200 dernières lignes) ──\n" + trim(r->out + r->err));
    }

    void prune() { operation("Nettoyage…", {"container", "prune", "-f"}); }

private:
    void require_engine() {
        if (exe_.empty()) throw std::runtime_error("Ni docker ni podman n'est installé.");
    }

    void operation(const std::string& title, std::vector<std::string> args, fs::path cwd = {}) {
        require_engine();
        ui_.busy = title;
        render();
        mod_.progress("docker", title, false);
        auto r = run(std::move(args), cwd);
        ui_.busy.clear();
        mod_.progress("docker", title, true);
        if (!r) throw std::runtime_error(r.error().message());
        const auto text = trim(r->out + r->err);
        if (!text.empty()) mod_.output(text);
        if (r->exit_code != 0) {
            throw std::runtime_error(trim(r->err).empty() ? engine_ + " a échoué (code " + std::to_string(r->exit_code) + ")" : trim(r->err));
        }
        refresh(true);
    }

    eu::Expected<eu::process::Output> run(std::vector<std::string> args, fs::path cwd = {}) {
        eu::process::Spec spec;
        spec.program = exe_;
        spec.args = std::move(args);
        spec.cwd = cwd.empty() ? mod_.workspace() : cwd;
        return eu::process::run(spec);
    }

    void publish(const Json& view, bool force = false) {
        if (!force && view == last_view_) return;
        last_view_ = view;
        mod_.update_view("docker.explorer", view);
    }

    eu::modsdk::Mod& mod_;
    fs::path exe_;
    bool podman_ = false;
    std::string engine_ = "Docker";
    Snapshot snapshot_;
    UiState ui_;
    Json last_view_;
};

std::string arg(const Json& args, std::size_t i) {
    if (!args.is_array() || args.size() <= i || !args[i].is_string()) return {};
    return args[i].get<std::string>();
}

}  // namespace

int main() {
    eu::modsdk::Mod mod;
    DockerMod docker(mod);
    std::atomic<bool> stopping{false};

    mod.on_initialized([&] { docker.start(); });
    mod.on_view_action([&](const eu::modsdk::ViewAction& a) { docker.on_action(a); });
    mod.on_view_opened([&](const std::string&) { docker.refresh(); });
    mod.on_did_save([&](const fs::path& p) {
        const auto name = eu::path_to_utf8(p.filename());
        if (is_compose_file(name) || is_dockerfile(name)) docker.refresh();
    });
    mod.on_shutdown([&] { stopping = true; });

    auto simple = [](auto f) {
        return [f](const Json& args) -> Json {
            f(args);
            return Json();
        };
    };
    mod.command("docker.refresh", simple([&](const Json&) { docker.refresh(true); }));
    mod.command("docker.composeUp", simple([&](const Json& a) { docker.compose(arg(a, 0), true); }));
    mod.command("docker.composeDown", simple([&](const Json& a) { docker.compose(arg(a, 0), false); }));
    mod.command("docker.pruneContainers", simple([&](const Json&) { docker.prune(); }));
    mod.command("docker.build", simple([&](const Json& a) { docker.build(arg(a, 0)); }));
    mod.command("docker.logs", simple([&](const Json& a) { docker.logs(arg(a, 0)); }));

    std::jthread ticker([&](std::stop_token stop) {
        int seconds = 0;
        while (!stop.stop_requested() && !stopping) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            int every = 5;
            try {
                every = std::stoi(mod.setting("autoRefreshSeconds", "5"));
            } catch (...) {
            }
            if (every > 0 && ++seconds >= every) {
                seconds = 0;
                mod.post([&] { docker.refresh(); });
            }
        }
    });
    const int code = mod.run();
    ticker.request_stop();
    return code;
}
