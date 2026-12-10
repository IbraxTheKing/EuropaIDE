// Mod Git d'EuropaIDE (com.europaide.git).
//
// Pilote la commande git du systeme : `git status --porcelain=v2` pour l'etat,
// add/restore/commit/switch/pull/push pour les actions. Les operations
// s'executent une a une sur le fil de travail du SDK ; l'etat est relu apres
// chaque operation, a chaque enregistrement et a intervalle regulier.

#include <atomic>
#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <thread>

#include "europa/base/path.hpp"
#include "europa/modsdk/mod.hpp"
#include "europa/process/process.hpp"
#include "git_model.hpp"

namespace fs = std::filesystem;
using eu::Json;
using namespace eu::gitmod;

namespace {

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

class GitMod {
public:
    explicit GitMod(eu::modsdk::Mod& mod) : mod_(mod) {}

    void start() {
        const auto configured = mod_.setting("path");
        if (auto found = eu::process::find_executable(configured.empty() ? "git" : configured)) {
            git_ = *found;
        } else {
            git_.clear();
            not_found_detail_ = found.error().message();
        }
        refresh(true);
    }

    // ── Lecture de l'etat ──

    void refresh(bool force = false) {
        if (git_.empty()) {
            publish(build_no_repo_view(false, not_found_detail_));
            mod_.set_status(Json{{"id", "git.branch"}, {"text", ""}});
            return;
        }
        if (root_.empty() || force) {
            auto top = run({"rev-parse", "--show-toplevel"}, mod_.workspace());
            root_ = top && top->exit_code == 0 ? eu::path_from_utf8(trim(top->out)) : fs::path();
        }
        if (root_.empty()) {
            last_status_.clear();
            publish(build_no_repo_view(true, {}));
            mod_.set_status(Json{{"id", "git.branch"}, {"text", ""}});
            return;
        }
        auto st = run({"--no-optional-locks", "status", "--porcelain=v2", "--branch", "-z", "--untracked-files=all"});
        if (!st || st->exit_code != 0) {
            root_.clear();
            publish(build_no_repo_view(true, {}));
            return;
        }
        auto br = run({"for-each-ref", "--format=%(HEAD)%00%(refname:short)%00%(upstream:short)", "refs/heads"});
        const std::string branches_raw = br && br->exit_code == 0 ? br->out : std::string();
        if (!force && st->out == last_status_ && branches_raw == last_branches_) return;
        last_status_ = st->out;
        last_branches_ = branches_raw;
        status_ = parse_status(st->out);
        branches_ = parse_branches(branches_raw);
        render();
    }

    void render() {
        if (root_.empty()) return;
        publish(build_view(status_, branches_, ui_));
        ui_.clear_input = false;
        mod_.set_status(build_status_item(status_));
    }

    // ── Actions de la vue ──

    void on_action(const eu::modsdk::ViewAction& a) {
        try {
            handle(a);
        } catch (const std::exception& e) {
            mod_.show_message("error", e.what());
            ui_.busy.clear();
            refresh(true);
        }
    }

    void handle(const eu::modsdk::ViewAction& a) {
        // Toute autre action desarme une annulation en attente.
        if (a.action != "discard" && !ui_.armed_discard.empty()) {
            ui_.armed_discard.clear();
            render();
        }
        if (a.action == "refresh") return refresh(true);
        if (a.action == "init") return init();
        if (a.action == "commit") return commit(a.value);
        if (a.action == "createBranch") return create_branch(a.value);
        if (a.action == "newBranch" || a.action == "cancelBranch") {
            ui_.input = a.action == "newBranch" ? UiState::Input::NewBranch : UiState::Input::Commit;
            ui_.clear_input = true;
            return render();
        }
        if (a.action == "pull") return pull();
        if (a.action == "push") return push();
        const auto item = parse_item(a.item);
        if (!item) return;
        const fs::path file = root_ / eu::path_from_utf8(item->value);
        if (a.action == "open") {
            if (fs::is_regular_file(file)) mod_.open_file(file);
        } else if (a.action == "stage") {
            check(run({"add", "-A", "--", item->value}));
            refresh();
        } else if (a.action == "unstage") {
            unstage({item->value});
            refresh();
        } else if (a.action == "discard") {
            if (ui_.armed_discard != a.item) {
                ui_.armed_discard = a.item;
                return render();
            }
            ui_.armed_discard.clear();
            discard(item->value);
            refresh(true);
        } else if (a.action == "checkout") {
            checkout(item->value);
        }
    }

    // ── Operations ──

    void init() {
        check(run({"init"}, mod_.workspace()), true);
        refresh(true);
    }

    void stage_all() {
        require_repo();
        check(run({"add", "-A"}));
        refresh();
    }

    void unstage_all() {
        require_repo();
        if (status_.oid.empty()) {
            check(run({"rm", "-r", "-q", "--cached", "."}));
        } else {
            check(run({"reset", "-q"}));
        }
        refresh();
    }

    void unstage(const std::vector<std::string>& paths) {
        std::vector<std::string> args;
        if (status_.oid.empty()) {
            args = {"rm", "-q", "--cached", "--"};
        } else {
            args = {"restore", "--staged", "--"};
        }
        args.insert(args.end(), paths.begin(), paths.end());
        check(run(args));
    }

    void discard(const std::string& path) {
        const Change* change = nullptr;
        for (const auto& c : status_.changes) {
            if (c.path == path) change = &c;
        }
        if (change && change->untracked) {
            std::error_code ec;
            fs::remove_all(root_ / eu::path_from_utf8(path), ec);
            if (ec) throw std::runtime_error("Suppression impossible : " + ec.message());
            mod_.output("Supprimé : " + path);
        } else if (change && change->index == 'A' && change->worktree != '.') {
            // Ajoute puis modifie : revenir a la version indexee.
            check(run({"restore", "--worktree", "--", path}), true);
        } else {
            check(run({"restore", "--worktree", "--", path}), true);
        }
    }

    void commit(const std::string& message) {
        require_repo();
        if (trim(message).empty()) throw std::runtime_error("Saisissez un message de commit.");
        if (!status_.has_staged()) {
            throw std::runtime_error(status_.has_unstaged() ? "Aucune modification indexée : indexez des fichiers (ou « Tout indexer ») avant de valider."
                                                            : "Aucune modification à valider.");
        }
        auto r = run({"commit", "-q", "-F", "-"}, {}, message);
        check(r, true);
        ui_.clear_input = true;
        mod_.show_message("info", "Commit créé.");
        refresh(true);
    }

    void create_branch(const std::string& name) {
        require_repo();
        const auto n = trim(name);
        if (n.empty()) throw std::runtime_error("Saisissez le nom de la branche.");
        check(run({"check-ref-format", "--branch", n}), false, "Nom de branche invalide : " + n);
        check(run({"switch", "-c", n}), true);
        ui_.input = UiState::Input::Commit;
        ui_.clear_input = true;
        refresh(true);
    }

    void checkout(const std::string& branch) {
        require_repo();
        check(run({"switch", branch}), true);
        refresh(true);
    }

    void fetch() {
        require_repo();
        long_operation("Récupération…", [&] { check(run({"fetch", "--prune"}), true); });
    }

    void pull() {
        require_repo();
        if (status_.upstream.empty()) throw std::runtime_error("La branche n'est pas publiée : rien à tirer.");
        long_operation("Tirage…", [&] { check(run({"pull", "--no-edit"}), true); });
    }

    void push() {
        require_repo();
        if (status_.head.empty()) throw std::runtime_error("HEAD détachée : basculez sur une branche avant de pousser.");
        long_operation(status_.upstream.empty() ? "Publication…" : "Poussée…", [&] {
            if (status_.upstream.empty()) {
                auto remotes = run({"remote"});
                const auto first = remotes && remotes->exit_code == 0 ? trim(remotes->out.substr(0, remotes->out.find('\n'))) : std::string();
                if (first.empty()) throw std::runtime_error("Aucun dépôt distant : ajoutez-en un avec « git remote add origin <url> ».");
                check(run({"push", "-u", first, "HEAD"}), true);
            } else {
                check(run({"push"}), true);
            }
        });
    }

    void sync() {
        require_repo();
        if (!status_.upstream.empty()) pull();
        push();
    }

private:
    template <class F>
    void long_operation(const std::string& title, F&& f) {
        ui_.busy = title;
        render();
        mod_.progress("git", title, false);
        try {
            f();
        } catch (...) {
            ui_.busy.clear();
            mod_.progress("git", title, true);
            throw;
        }
        ui_.busy.clear();
        mod_.progress("git", title, true);
        refresh(true);
    }

    void require_repo() {
        if (git_.empty()) throw std::runtime_error("Git est introuvable.");
        if (root_.empty()) throw std::runtime_error("Ce dossier n'est pas un dépôt Git.");
    }

    eu::Expected<eu::process::Output> run(std::vector<std::string> args, fs::path cwd = {}, std::string_view input = {}) {
        eu::process::Spec spec;
        spec.program = git_;
        spec.args = std::move(args);
        spec.cwd = cwd.empty() ? root_ : cwd;
        // Jamais d'invite de mot de passe dans un terminal invisible.
        spec.env = {{"GIT_TERMINAL_PROMPT", "0"}, {"GCM_INTERACTIVE", "auto"}};
        return eu::process::run(spec, input);
    }

    // Echec de la commande -> exception avec son message ; `log` recopie la
    // commande et sa sortie dans la sortie de l'IDE.
    void check(const eu::Expected<eu::process::Output>& r, bool log = false, std::string message = {}) {
        if (!r) throw std::runtime_error(r.error().message());
        if (log) {
            std::string text = trim(r->out + r->err);
            if (!text.empty()) mod_.output(text);
        }
        if (r->exit_code != 0) {
            if (message.empty()) message = trim(r->err.empty() ? r->out : r->err);
            if (message.empty()) message = "git a échoué (code " + std::to_string(r->exit_code) + ")";
            throw std::runtime_error(message);
        }
    }

    void publish(const Json& view) {
        if (view == last_view_) return;
        last_view_ = view;
        mod_.update_view("git.changes", view);
    }

    eu::modsdk::Mod& mod_;
    fs::path git_;
    std::string not_found_detail_;
    fs::path root_;
    Status status_;
    std::vector<Branch> branches_;
    UiState ui_;
    std::string last_status_, last_branches_;
    Json last_view_;
};

// Commande executee sur le fil de travail ; erreurs renvoyees a l'appelant.
template <class F>
std::function<Json(const Json&)> wrap(F f) {
    return [f](const Json& args) -> Json {
        f(args);
        return Json();
    };
}

std::string arg(const Json& args, std::size_t i) {
    if (!args.is_array() || args.size() <= i || !args[i].is_string()) throw std::runtime_error("argument manquant");
    return args[i].get<std::string>();
}

}  // namespace

int main() {
    eu::modsdk::Mod mod;
    GitMod git(mod);
    std::atomic<bool> stopping{false};

    mod.on_initialized([&] { git.start(); });
    mod.on_view_action([&](const eu::modsdk::ViewAction& a) { git.on_action(a); });
    mod.on_view_opened([&](const std::string&) { git.refresh(); });
    mod.on_did_save([&](const fs::path&) { git.refresh(); });
    mod.on_focus([&] { git.refresh(); });
    mod.on_shutdown([&] { stopping = true; });

    mod.command("git.refresh", wrap([&](const Json&) { git.refresh(true); }));
    mod.command("git.stageAll", wrap([&](const Json&) { git.stage_all(); }));
    mod.command("git.unstageAll", wrap([&](const Json&) { git.unstage_all(); }));
    mod.command("git.commit", wrap([&](const Json& a) { git.commit(arg(a, 0)); }));
    mod.command("git.fetch", wrap([&](const Json&) { git.fetch(); }));
    mod.command("git.pull", wrap([&](const Json&) { git.pull(); }));
    mod.command("git.push", wrap([&](const Json&) { git.push(); }));
    mod.command("git.sync", wrap([&](const Json&) { git.sync(); }));
    mod.command("git.checkout", wrap([&](const Json& a) { git.checkout(arg(a, 0)); }));
    mod.command("git.createBranch", wrap([&](const Json& a) { git.create_branch(arg(a, 0)); }));
    mod.command("git.init", wrap([&](const Json&) { git.init(); }));

    // Actualisation periodique (modifications faites hors de l'IDE).
    std::jthread ticker([&](std::stop_token stop) {
        int seconds = 0;
        while (!stop.stop_requested() && !stopping) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            int every = 3;
            try {
                every = std::stoi(mod.setting("autoRefreshSeconds", "3"));
            } catch (...) {
            }
            if (every > 0 && ++seconds >= every) {
                seconds = 0;
                mod.post([&] { git.refresh(); });
            }
        }
    });
    const int code = mod.run();
    ticker.request_stop();
    return code;
}
