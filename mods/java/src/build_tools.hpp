#pragma once

// Projets Maven et Gradle : detection, modules, taches, creation de
// projets et de modules. Lecture et ecriture de texte uniquement (pas de
// processus), teste a part.

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eu::javamod {

enum class BuildTool { Maven, Gradle };

// Projet ou module, a plat : `depth` 0 pour un projet racine.
struct ProjectNode {
    std::filesystem::path dir;
    BuildTool tool = BuildTool::Maven;
    std::string name;
    int depth = 0;
    bool kotlin = false;        // sources ou greffon Kotlin
    bool kotlin_dsl = false;    // Gradle : *.gradle.kts
    std::string gradle_path;    // Gradle : « :app:core » (vide pour la racine)
    std::filesystem::path root; // dossier du projet racine
};

// Projets du dossier `workspace` : la racine et ses sous-dossiers directs
// qui ont un pom.xml ou un build.gradle(.kts), puis leurs modules.
[[nodiscard]] std::vector<ProjectNode> scan_projects(const std::filesystem::path& workspace);

// ── Maven ──
[[nodiscard]] std::string maven_artifact_id(std::string_view pom);   // de ce projet, pas du parent
[[nodiscard]] std::string maven_group_id(std::string_view pom);      // ou celui du parent
[[nodiscard]] std::string maven_version(std::string_view pom);
[[nodiscard]] std::vector<std::string> maven_modules(std::string_view pom);
// Ajoute <module>name</module> (et <packaging>pom</packaging> si besoin).
[[nodiscard]] std::string maven_add_module(std::string pom, std::string_view name);

// ── Gradle ──
// Modules de settings.gradle(.kts) : include(":a", ":b:c") ou include 'a'.
[[nodiscard]] std::vector<std::string> gradle_includes(std::string_view settings);
[[nodiscard]] std::string gradle_root_name(std::string_view settings);
[[nodiscard]] std::string gradle_add_include(std::string settings, std::string_view name, bool kts);

// Taches proposees dans la vue des projets.
struct TaskInfo {
    std::string id;      // identifiant (action de la vue)
    std::string title;
    std::string icon;
};
[[nodiscard]] std::vector<TaskInfo> common_tasks(BuildTool tool);

// Commande d'une tache : programme (wrapper du projet sinon mvn/gradle du
// PATH) et arguments, executee dans le dossier racine du projet.
struct TaskCommand {
    std::filesystem::path program;
    std::vector<std::string> args;
    std::filesystem::path cwd;
};
[[nodiscard]] TaskCommand task_command(const ProjectNode& node, std::string_view task, bool windows);

// ── Creation ──

struct NewModule {
    std::string name;            // dossier du module (« facturation »)
    std::string group = "com.example";
    std::string version = "1.0-SNAPSHOT";
    std::string base_package;    // vide : group + nom
    bool kotlin = false;
    int java_release = 21;
};

// Fichiers a creer (chemin relatif au dossier du projet) et contenu.
struct GeneratedFile {
    std::filesystem::path path;
    std::string content;
};

// Module Maven dont le parent est `parent_pom`.
[[nodiscard]] std::vector<GeneratedFile> maven_module_files(const NewModule& m, std::string_view parent_pom);
[[nodiscard]] std::vector<GeneratedFile> gradle_module_files(const NewModule& m, bool kts);
// Projet complet (racine), Maven ou Gradle, Java ou Kotlin, avec une classe
// principale.
[[nodiscard]] std::vector<GeneratedFile> new_project_files(BuildTool tool, const NewModule& m);

// Nom valide pour un module (lettres, chiffres, - _ .).
[[nodiscard]] bool valid_module_name(std::string_view name);

}  // namespace eu::javamod
