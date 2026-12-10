#include "git_model.hpp"

#include <charconv>

namespace eu::gitmod {

namespace {

// Decoupe en champs separes par des espaces, le dernier gardant le reste.
std::vector<std::string_view> fields(std::string_view line, std::size_t count) {
    std::vector<std::string_view> out;
    while (out.size() + 1 < count) {
        const auto sp = line.find(' ');
        if (sp == std::string_view::npos) break;
        out.push_back(line.substr(0, sp));
        line.remove_prefix(sp + 1);
    }
    out.push_back(line);
    return out;
}

int to_int(std::string_view s) {
    if (!s.empty() && (s.front() == '+' || s.front() == '-')) s.remove_prefix(1);
    int v = 0;
    std::from_chars(s.data(), s.data() + s.size(), v);
    return v;
}

std::string basename(std::string_view p) {
    const auto slash = p.rfind('/');
    return std::string(slash == std::string_view::npos ? p : p.substr(slash + 1));
}

std::string dirname(std::string_view p) {
    const auto slash = p.rfind('/');
    return slash == std::string_view::npos ? std::string() : std::string(p.substr(0, slash));
}

Json action(std::string_view id, std::string_view title, std::string_view icon, bool destructive = false) {
    Json a{{"id", id}, {"title", title}, {"icon", icon}};
    if (destructive) a["destructive"] = true;
    return a;
}

Json file_item(const Change& c, char kind, bool staged, const UiState& ui) {
    const std::string id = std::string(1, kind) + ":" + c.path;
    std::string description = dirname(c.path);
    if (!c.orig_path.empty()) description = "← " + c.orig_path;
    Json item{{"id", id},
              {"label", basename(c.path)},
              {"description", description},
              {"decoration", std::string(1, decoration(c, staged))},
              {"icon", "document"}};
    Json actions = Json::array();
    if (kind == 'S') {
        actions.push_back(action("unstage", "Retirer de l'index", "remove"));
    } else if (kind == 'C') {
        actions.push_back(action("stage", "Marquer comme résolu", "check"));
    } else {
        actions.push_back(action("stage", "Indexer", "add"));
        if (ui.armed_discard == id) {
            actions.push_back(action("discard", c.untracked ? "Confirmer : supprimer le fichier" : "Confirmer : annuler les modifications", "warning", true));
        } else {
            actions.push_back(action("discard", c.untracked ? "Supprimer…" : "Annuler les modifications…", "delete"));
        }
    }
    item["actions"] = std::move(actions);
    // Fichier supprime : rien a ouvrir.
    item["open"] = !(staged ? c.index == 'D' : c.worktree == 'D');
    return item;
}

}  // namespace

bool Status::has_staged() const {
    for (const auto& c : changes) {
        if (!c.untracked && !c.conflict && c.index != '.') return true;
    }
    return false;
}

bool Status::has_unstaged() const {
    for (const auto& c : changes) {
        if (c.untracked || c.conflict || c.worktree != '.') return true;
    }
    return false;
}

Status parse_status(std::string_view text) {
    Status st;
    std::vector<std::string_view> entries;
    while (!text.empty()) {
        const auto nul = text.find('\0');
        entries.push_back(text.substr(0, nul));
        if (nul == std::string_view::npos) break;
        text.remove_prefix(nul + 1);
    }
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const std::string_view e = entries[i];
        if (e.size() < 2) continue;
        if (e.starts_with("# branch.oid ")) {
            const auto v = e.substr(13);
            if (v != "(initial)") st.oid = std::string(v);
        } else if (e.starts_with("# branch.head ")) {
            const auto v = e.substr(14);
            if (v != "(detached)") st.head = std::string(v);
        } else if (e.starts_with("# branch.upstream ")) {
            st.upstream = std::string(e.substr(18));
        } else if (e.starts_with("# branch.ab ")) {
            const auto f = fields(e.substr(12), 2);
            if (f.size() == 2) {
                st.ahead = to_int(f[0]);
                st.behind = to_int(f[1]);
            }
        } else if (e[0] == '1' && e[1] == ' ') {
            const auto f = fields(e, 9);
            if (f.size() < 9 || f[1].size() != 2) continue;
            st.changes.push_back(Change{std::string(f[8]), {}, f[1][0], f[1][1], false, false});
        } else if (e[0] == '2' && e[1] == ' ') {
            const auto f = fields(e, 10);
            if (f.size() < 10 || f[1].size() != 2) continue;
            Change c{std::string(f[9]), {}, f[1][0], f[1][1], false, false};
            if (i + 1 < entries.size()) c.orig_path = std::string(entries[++i]);
            st.changes.push_back(std::move(c));
        } else if (e[0] == 'u' && e[1] == ' ') {
            const auto f = fields(e, 11);
            if (f.size() < 11 || f[1].size() != 2) continue;
            st.changes.push_back(Change{std::string(f[10]), {}, f[1][0], f[1][1], false, true});
        } else if (e[0] == '?' && e[1] == ' ') {
            st.changes.push_back(Change{std::string(e.substr(2)), {}, '?', '?', true, false});
        }
    }
    return st;
}

std::vector<Branch> parse_branches(std::string_view output) {
    std::vector<Branch> out;
    while (!output.empty()) {
        const auto eol = output.find('\n');
        std::string_view line = output.substr(0, eol);
        output.remove_prefix(eol == std::string_view::npos ? output.size() : eol + 1);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.empty()) continue;
        std::vector<std::string_view> parts;
        while (true) {
            const auto nul = line.find('\0');
            parts.push_back(line.substr(0, nul));
            if (nul == std::string_view::npos) break;
            line.remove_prefix(nul + 1);
        }
        if (parts.size() < 2 || parts[1].empty()) continue;
        out.push_back(Branch{std::string(parts[1]), parts[0] == "*", parts.size() > 2 ? std::string(parts[2]) : std::string()});
    }
    return out;
}

char decoration(const Change& c, bool staged) {
    if (c.untracked) return 'U';
    if (c.conflict) return '!';
    const char x = staged ? c.index : c.worktree;
    switch (x) {
        case 'M': case 'T': return 'M';
        case 'A': return 'A';
        case 'D': return 'D';
        case 'R': return 'R';
        case 'C': return 'C';
        default: return x;
    }
}

Json build_view(const Status& st, const std::vector<Branch>& branches, const UiState& ui) {
    Json view;
    std::string message;
    if (st.head.empty()) {
        message = st.oid.empty() ? "Dépôt vide" : "HEAD détachée (" + st.oid.substr(0, 8) + ")";
    } else {
        message = "Branche " + st.head;
        if (st.oid.empty()) message += " · aucun commit";
    }
    if (!st.upstream.empty()) {
        message += " · " + st.upstream;
        if (st.ahead || st.behind) message += " ↑" + std::to_string(st.ahead) + " ↓" + std::to_string(st.behind);
    } else if (!st.head.empty() && !st.oid.empty()) {
        message += " · non publiée";
    }
    if (!ui.busy.empty()) message += " — " + ui.busy;
    view["message"] = message;

    if (ui.input == UiState::Input::Commit) {
        view["input"] = {{"placeholder", "Message de commit"}, {"action", "commit"}, {"submitLabel", "Valider"}};
    } else {
        view["input"] = {{"placeholder", "Nom de la nouvelle branche"}, {"action", "createBranch"}, {"submitLabel", "Créer"}};
    }
    if (ui.clear_input) view["input"]["value"] = "";

    Json actions = Json::array();
    actions.push_back(action("refresh", "Actualiser", "refresh"));
    if (!st.upstream.empty() || !st.head.empty()) {
        actions.push_back(action("pull", "Tirer (pull)", "pull"));
        actions.push_back(action("push", st.upstream.empty() ? "Publier la branche" : "Pousser (push)", "push"));
    }
    if (ui.input == UiState::Input::Commit) {
        actions.push_back(action("newBranch", "Nouvelle branche…", "branch"));
    } else {
        actions.push_back(action("cancelBranch", "Annuler la création de branche", "close"));
    }
    view["actions"] = std::move(actions);

    Json conflicts = Json::array(), staged = Json::array(), unstaged = Json::array();
    for (const auto& c : st.changes) {
        if (c.conflict) {
            conflicts.push_back(file_item(c, 'C', false, ui));
            continue;
        }
        if (!c.untracked && c.index != '.') staged.push_back(file_item(c, 'S', true, ui));
        if (c.untracked || c.worktree != '.') unstaged.push_back(file_item(c, 'W', false, ui));
    }
    Json sections = Json::array();
    if (!conflicts.empty()) sections.push_back({{"title", "Conflits de fusion"}, {"items", std::move(conflicts)}});
    sections.push_back({{"title", "Modifications indexées"}, {"items", std::move(staged)}});
    sections.push_back({{"title", "Modifications"}, {"items", std::move(unstaged)}});
    Json branch_items = Json::array();
    for (const auto& b : branches) {
        Json item{{"id", "B:" + b.name}, {"label", b.name}, {"icon", "branch"}, {"open", false}};
        if (b.current) {
            item["description"] = "branche courante";
            item["actions"] = Json::array();
        } else {
            item["description"] = b.upstream;
            item["actions"] = Json::array({action("checkout", "Basculer sur cette branche", "branch")});
        }
        branch_items.push_back(std::move(item));
    }
    sections.push_back({{"title", "Branches"}, {"items", std::move(branch_items)}});
    view["sections"] = std::move(sections);
    if (st.changes.empty()) view["empty"] = "Aucune modification.";
    view["badge"] = st.changes.size();
    return view;
}

Json build_no_repo_view(bool git_found, std::string_view detail) {
    if (!git_found) {
        return Json{{"message", "Git est introuvable."},
                    {"empty", "Installez Git (git-scm.com) ou indiquez son chemin dans le paramètre « path » du Mod Git, puis actualisez." +
                                  (detail.empty() ? std::string() : "\n" + std::string(detail))},
                    {"actions", Json::array({action("refresh", "Actualiser", "refresh")})},
                    {"sections", Json::array()}};
    }
    return Json{{"message", "Ce dossier n'est pas un dépôt Git."},
                {"empty", "Initialisez un dépôt pour suivre les modifications de ce dossier."},
                {"actions", Json::array({action("init", "Initialiser le dépôt", "add"), action("refresh", "Actualiser", "refresh")})},
                {"sections", Json::array()}};
}

Json build_status_item(const Status& st) {
    std::string text = st.head.empty() ? (st.oid.empty() ? "git" : st.oid.substr(0, 8)) : st.head;
    if (st.ahead || st.behind) text += " ↑" + std::to_string(st.ahead) + " ↓" + std::to_string(st.behind);
    std::string tooltip = st.upstream.empty() ? "Branche non publiée" : "Synchroniser avec " + st.upstream;
    return Json{{"id", "git.branch"}, {"text", text}, {"icon", "branch"}, {"tooltip", tooltip}, {"command", st.upstream.empty() ? "git.push" : "git.sync"}};
}

std::optional<ItemRef> parse_item(std::string_view id) {
    if (id.size() < 3 || id[1] != ':') return std::nullopt;
    return ItemRef{id[0], std::string(id.substr(2))};
}

}  // namespace eu::gitmod
