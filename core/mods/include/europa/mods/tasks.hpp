#pragma once

// Gestionnaire de taches du Core : lance des processus externes pour les
// Mods et l'interface (compilation, execution, analyse, installation…).
//
// Une tache = un programme, ses arguments, son dossier de travail, son
// environnement. Le gestionnaire diffuse sa sortie (stdout, stderr) ligne a
// ligne, convertit les lignes reconnues par des analyseurs (problem
// matchers) en diagnostics, gere l'annulation (avec les sous-processus), les
// taches de fond (serveurs, surveillance) et les dependances entre taches
// nommees (dependsOn, en sequence ou en parallele).
//
// Le Core ne connait aucun outil : les analyseurs et les taches viennent des
// Mods (contributes.problemMatchers, contributes.tasks, tasks/define).
//
// Evenements (Listener) : {event: "queued"|"started"|"output"|"progress"|
// "diagnostics"|"ended", runId, task, label, owner, ...}. Appeles depuis des
// fils internes, sans verrou tenu.

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "europa/base/error.hpp"
#include "europa/base/json.hpp"

namespace eu::mods {

// Analyseur de sortie : une expression reguliere et le numero du groupe de
// chaque champ (0 = absent).
//   {"name": "gcc", "regexp": "^(.*):(\\d+):(\\d+): (error|warning): (.*)$",
//    "file": 1, "line": 2, "column": 3, "severity": 4, "message": 5,
//    "code": 0, "source": "gcc", "severity_default": "error"}
// Chemins relatifs : resolus depuis le dossier de travail de la tache.
// Gravites reconnues : error, warning, info/information/note, hint.
struct ProblemMatcher {
    std::string name;
    std::string regexp;
    int file = 1, line = 2, column = 3, severity = 4, message = 5, code = 0;
    std::string source;
    std::string default_severity = "error";
    // Ligne de progression : « 42% » ou groupe 1 = pourcentage (optionnel).
    std::string progress_regexp;

    [[nodiscard]] static Expected<ProblemMatcher> from_json(const Json& j);
};

struct TaskDefinition {
    std::string name;   // identifiant (« cpp.build ») ; vide = tache ponctuelle
    std::string label;  // affiche ; defaut : name ou programme
    std::string owner;  // Mod (id) ou « ui »
    std::string group;  // build, test, run, clean… (libre)
    std::filesystem::path program;
    std::vector<std::string> args;
    std::filesystem::path cwd;
    std::vector<std::pair<std::string, std::string>> env;
    std::string input;        // envoye sur stdin (puis stdin ferme)
    bool background = false;  // longue duree : hors limite de parallelisme
    bool capture = false;     // sortie complete dans l'evenement « ended »
    std::vector<std::string> depends_on;  // noms de taches definies
    bool parallel_dependencies = false;   // defaut : en sequence
    std::vector<ProblemMatcher> matchers;
    std::vector<std::string> matcher_names;  // resolus par le gestionnaire

    [[nodiscard]] Json to_json() const;
};

class TaskManager {
public:
    using Listener = std::function<void(const Json& event)>;

    explicit TaskManager(Listener listener, int max_parallel = 4);
    // Annule tout ce qui tourne et attend la fin des fils.
    ~TaskManager();
    TaskManager(const TaskManager&) = delete;
    TaskManager& operator=(const TaskManager&) = delete;

    // Analyseurs nommes, references par TaskDefinition::matcher_names.
    void define_matcher(ProblemMatcher matcher);
    // Tache nommee (remplace une definition du meme nom).
    void define(TaskDefinition task);
    bool undefine(const std::string& name);
    [[nodiscard]] std::vector<TaskDefinition> definitions() const;

    // Lance une tache nommee (et ses dependances d'abord) ; renvoie l'id
    // d'execution. Erreur : tache inconnue, dependance circulaire.
    [[nodiscard]] Expected<std::string> run(const std::string& name);
    // Lance une tache ponctuelle (ses dependances nommees d'abord).
    [[nodiscard]] Expected<std::string> run(TaskDefinition task);
    // Annule une execution (et celles qu'elle attend ou qui l'attendent).
    bool cancel(const std::string& run_id);
    // Annule toutes les executions d'un proprietaire (Mod arrete).
    void cancel_owner(const std::string& owner);

    // Executions en attente ou en cours.
    [[nodiscard]] Json list() const;

    struct State;

private:
    std::shared_ptr<State> state_;
};

}  // namespace eu::mods
