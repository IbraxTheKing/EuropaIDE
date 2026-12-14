#include "europa/mods/files.hpp"

#include <condition_variable>
#include <cwctype>
#include <map>
#include <mutex>
#include <thread>

#include "europa/base/path.hpp"
#include "europa/mods/manifest.hpp"
#include "europa/process/process.hpp"

namespace eu::mods {

namespace {

struct Stamp {
    std::filesystem::file_time_type mtime;
    std::uintmax_t size = 0;
    bool operator==(const Stamp&) const = default;
};

constexpr std::size_t kMaxEntries = 200000;

std::string relative_slash(const std::filesystem::path& p, const std::filesystem::path& root) {
    auto rel = path_to_utf8(p.lexically_relative(root));
    for (auto& c : rel) {
        if (c == '\\') c = '/';
    }
    return rel;
}

}  // namespace

struct FileWatcher::State {
    Listener listener;
    std::chrono::milliseconds interval;
    std::mutex mutex;
    std::condition_variable cv;
    bool quitting = false;
    bool poll_requested = false;
    std::vector<std::filesystem::path> roots;
    std::map<std::string, std::vector<std::string>> subs;
    // Releve precedent par abonnement (chemin -> empreinte) ; absent = pas encore de reference.
    std::map<std::string, std::map<std::string, Stamp>> snapshots;
    std::thread thread;
    std::mutex poll_mutex;  // un releve a la fois

    static bool matches(const std::vector<std::string>& patterns, const std::string& rel) {
        for (const auto& p : patterns) {
            if (glob_match(p, rel)) return true;
            // « **/x » : aussi a la racine.
            if (p.starts_with("**/") && glob_match(std::string_view(p).substr(3), rel)) return true;
        }
        return false;
    }

    // `only_if_requested` : releve demande (watch) et pas encore fait par
    // poll_now() entre-temps ; sinon deux releves se suivraient et le second
    // pourrait voir un fichier a moitie ecrit.
    void poll(bool only_if_requested = false) {
        std::lock_guard poll_lock(poll_mutex);
        std::vector<std::filesystem::path> r;
        std::map<std::string, std::vector<std::string>> s;
        {
            std::lock_guard lock(mutex);
            if (only_if_requested && !poll_requested) return;
            poll_requested = false;
            r = roots;
            s = subs;
        }
        if (s.empty()) return;
        // Un seul parcours pour tous les abonnements.
        std::map<std::string, std::map<std::string, Stamp>> fresh;
        std::size_t seen = 0;
        for (const auto& root : r) {
            std::error_code ec;
            auto it = std::filesystem::recursive_directory_iterator(root, std::filesystem::directory_options::skip_permission_denied, ec);
            for (; !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
                if (++seen > kMaxEntries) break;
                const auto& entry = *it;
                std::error_code e2;
                if (entry.is_directory(e2)) {
                    if (is_skipped_dir(path_to_utf8(entry.path().filename()))) it.disable_recursion_pending();
                    continue;
                }
                const auto rel = relative_slash(entry.path(), root);
                for (const auto& [id, patterns] : s) {
                    if (!matches(patterns, rel)) continue;
                    // Pas les valeurs en cache de l'entree : sous Windows, celles du
                    // dossier sont mises a jour en differe (taille 0 juste apres une ecriture).
                    Stamp st{std::filesystem::last_write_time(entry.path(), e2), std::filesystem::file_size(entry.path(), e2)};
                    fresh[id][path_to_utf8(entry.path())] = st;
                }
            }
        }
        std::vector<std::pair<std::string, std::vector<Change>>> out;
        {
            std::lock_guard lock(mutex);
            for (const auto& [id, patterns] : s) {
                if (!subs.contains(id)) continue;  // retire pendant le releve
                auto& now = fresh[id];
                auto prev = snapshots.find(id);
                if (prev == snapshots.end()) {
                    snapshots[id] = std::move(now);
                    continue;
                }
                std::vector<Change> changes;
                for (const auto& [p, st] : now) {
                    auto old = prev->second.find(p);
                    if (old == prev->second.end()) {
                        changes.push_back({p, "created"});
                    } else if (!(old->second == st)) {
                        changes.push_back({p, "changed"});
                    }
                }
                for (const auto& [p, st] : prev->second) {
                    if (!now.contains(p)) changes.push_back({p, "deleted"});
                }
                prev->second = std::move(now);
                if (!changes.empty()) out.emplace_back(id, std::move(changes));
            }
        }
        for (auto& [id, changes] : out) listener(id, changes);
    }

    void run() {
        std::unique_lock lock(mutex);
        while (!quitting) {
            const bool requested = cv.wait_for(lock, interval, [&] { return quitting || poll_requested; });
            if (quitting) break;
            lock.unlock();
            poll(requested);
            lock.lock();
        }
    }
};

FileWatcher::FileWatcher(Listener listener, std::chrono::milliseconds interval) : state_(std::make_shared<State>()) {
    state_->listener = std::move(listener);
    state_->interval = interval;
    state_->thread = std::thread([s = state_.get()] { s->run(); });
}

FileWatcher::~FileWatcher() {
    {
        std::lock_guard lock(state_->mutex);
        state_->quitting = true;
    }
    state_->cv.notify_all();
    if (state_->thread.joinable()) state_->thread.join();
}

void FileWatcher::set_roots(std::vector<std::filesystem::path> roots) {
    std::lock_guard lock(state_->mutex);
    state_->roots = std::move(roots);
    state_->snapshots.clear();  // nouvelle reference au prochain releve
}

void FileWatcher::watch(std::string id, std::vector<std::string> patterns) {
    {
        std::lock_guard lock(state_->mutex);
        state_->snapshots.erase(id);
        state_->subs[std::move(id)] = std::move(patterns);
        state_->poll_requested = true;
    }
    state_->cv.notify_all();
}

void FileWatcher::unwatch(const std::string& id) {
    std::lock_guard lock(state_->mutex);
    state_->subs.erase(id);
    state_->snapshots.erase(id);
}

void FileWatcher::unwatch_prefix(const std::string& prefix) {
    std::lock_guard lock(state_->mutex);
    std::erase_if(state_->subs, [&](const auto& kv) { return kv.first.starts_with(prefix); });
    std::erase_if(state_->snapshots, [&](const auto& kv) { return kv.first.starts_with(prefix); });
}

void FileWatcher::poll_now() { state_->poll(); }

namespace {
// Chemin compare : sous Windows, la casse et le separateur ne comptent pas
// (C:\Projets\a.java et c:/projets/A.java designent le meme fichier).
std::filesystem::path comparable(const std::filesystem::path& p) {
    auto out = std::filesystem::weakly_canonical(p).lexically_normal();
#if defined(_WIN32)
    std::wstring w = out.native();
    for (auto& c : w) {
        if (c == L'/') c = L'\\';
        else if (c < 128) c = static_cast<wchar_t>(std::towlower(c));
    }
    out = std::filesystem::path(w);
#endif
    return out;
}
}  // namespace

bool path_in_scope(const std::filesystem::path& path, const Json& scope_paths, const PathScope& vars) {
    if (!scope_paths.is_array() || scope_paths.empty()) return true;
    const auto target = comparable(path);
    const auto home = process::get_env("HOME").value_or(process::get_env("USERPROFILE").value_or(std::string()));
    for (const auto& entry : scope_paths) {
        if (!entry.is_string()) continue;
        std::vector<std::filesystem::path> bases;
        std::string pattern = entry.get<std::string>();
        auto substitute = [&](std::string_view var, const std::filesystem::path& value) {
            if (auto p = pattern.find(var); p != std::string::npos && !value.empty()) {
                pattern.replace(p, var.size(), path_to_utf8(value));
                return true;
            }
            return false;
        };
        // ${workspace} : chaque dossier de l'espace de travail.
        if (pattern.find("${workspace}") != std::string::npos) {
            std::vector<std::filesystem::path> all{vars.workspace};
            all.insert(all.end(), vars.folders.begin(), vars.folders.end());
            for (const auto& f : all) {
                std::string one = pattern;
                one.replace(one.find("${workspace}"), 12, path_to_utf8(f));
                bases.push_back(path_from_utf8(one));
            }
        } else {
            (void)substitute("${modDir}", vars.mod_dir);
            (void)substitute("${home}", path_from_utf8(home));
            if (pattern.find("${") != std::string::npos) continue;  // variable inconnue : n'autorise rien
            bases.push_back(path_from_utf8(pattern));
        }
        for (const auto& b : bases) {
            const auto text = path_to_utf8(b);
            if (text.find_first_of("*?") != std::string::npos) {
                // Partie fixe rendue canonique comme la cible (liens, /private/tmp sur macOS).
                const auto wild = text.find_first_of("*?");
                const auto cut = text.find_last_of("/\\", wild);
                std::string glob = text;
                if (cut != std::string::npos) {
                    const auto fixed = comparable(path_from_utf8(text.substr(0, cut)));
                    glob = path_to_utf8(fixed) + "/" + text.substr(cut + 1);
                }
#if defined(_WIN32)
                for (auto& c : glob) {
                    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                }
#endif
                std::string t = path_to_utf8(target);
                for (std::string* s : {&glob, &t}) {
                    for (auto& c : *s) {
                        if (c == '\\') c = '/';
                    }
                }
                if (glob_match(glob, t)) return true;
                continue;
            }
            const auto base = comparable(b);
            if (target == base) return true;
            const auto rel = target.lexically_relative(base);
            if (!rel.empty() && path_to_utf8(*rel.begin()) != ".." && !rel.is_absolute()) return true;
        }
    }
    return false;
}

}  // namespace eu::mods
