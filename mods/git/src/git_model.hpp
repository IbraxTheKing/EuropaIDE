#pragma once

// Modele du Mod Git, sans entree/sortie (teste a part) : lecture de
// `git status --porcelain=v2 --branch -z` et de la liste des branches,
// construction du contenu de la vue « git.changes ».

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "europa/base/json.hpp"

namespace eu::gitmod {

struct Change {
    std::string path;       // relatif a la racine du depot, separateurs '/'
    std::string orig_path;  // renommage ou copie : ancien chemin
    char index = '.';       // etat dans l'index (X)
    char worktree = '.';    // etat dans la copie de travail (Y)
    bool untracked = false;
    bool conflict = false;
};

struct Status {
    std::string head;      // branche, ou vide si HEAD detachee
    std::string oid;       // commit courant, vide avant le premier commit
    std::string upstream;  // ex. origin/main, vide sans branche suivie
    int ahead = 0;
    int behind = 0;
    std::vector<Change> changes;

    [[nodiscard]] bool has_staged() const;
    [[nodiscard]] bool has_unstaged() const;
};

[[nodiscard]] Status parse_status(std::string_view porcelain_v2_z);

struct Branch {
    std::string name;
    bool current = false;
    std::string upstream;
};

// Sortie de `git for-each-ref --format=%(HEAD)%00%(refname:short)%00%(upstream:short) refs/heads`.
[[nodiscard]] std::vector<Branch> parse_branches(std::string_view output);

// Lettre affichee pour un etat (M, A, D, R, C, U, ?).
[[nodiscard]] char decoration(const Change& c, bool staged);

// Ce que l'utilisateur a en cours dans la vue.
struct UiState {
    // Saisie : message de commit ou nom de nouvelle branche.
    enum class Input { Commit, NewBranch } input = Input::Commit;
    // Element dont l'annulation des modifications attend confirmation.
    std::string armed_discard;
    bool clear_input = false;
    std::string busy;  // operation en cours (« Poussee… »)
};

// Contenu de la vue (docs/mods/protocole.md, « Vues »).
[[nodiscard]] Json build_view(const Status& status, const std::vector<Branch>& branches, const UiState& ui);
// Vue quand le dossier n'est pas un depot, ou que git est introuvable.
[[nodiscard]] Json build_no_repo_view(bool git_found, std::string_view detail);

// Element de barre d'etat « git.branch ».
[[nodiscard]] Json build_status_item(const Status& status);

// Identifiants d'elements : "S:" index, "W:" copie de travail, "C:" conflit,
// "B:" branche, suivi du chemin ou du nom.
struct ItemRef {
    char kind = 0;
    std::string value;
};
[[nodiscard]] std::optional<ItemRef> parse_item(std::string_view id);

}  // namespace eu::gitmod
