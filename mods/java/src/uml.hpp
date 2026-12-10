#pragma once

// Mode UML : modele de diagramme de classes, lu depuis le code Java et
// Kotlin, et code genere depuis le diagramme.
//
// Format du fichier de diagramme (*.uml.json), voir docs/mods/uml.md :
//   {"version": 1, "classes": [...], "relations": [...]}

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "codegen.hpp"
#include "europa/base/json.hpp"

namespace eu::javamod::uml {

struct Parameter {
    std::string name;
    std::string type;
};

struct Attribute {
    std::string name;
    std::string type;
    char visibility = '+';  // + public, - private, # protected, ~ package
    bool is_static = false;
    bool is_final = false;
    bool in_constructor = false;  // composant de record ou propriete du constructeur principal Kotlin
};

struct Operation {
    std::string name;
    std::string return_type;  // vide : constructeur (Java) ou Unit (Kotlin)
    std::vector<Parameter> parameters;
    char visibility = '+';
    bool is_static = false;
    bool is_abstract = false;
};

struct Class {
    std::string name;
    std::string package;
    // class, abstract, interface, enum, record, annotation, data, object
    std::string kind = "class";
    Language language = Language::Java;
    std::vector<std::string> extends;     // classe parente (ou interfaces parentes d'une interface)
    std::vector<std::string> implements;  // interfaces
    std::vector<Attribute> attributes;
    std::vector<Operation> operations;
    std::vector<std::string> literals;    // valeurs d'un enum
    std::string file;                     // chemin relatif a l'espace de travail
    double x = 0, y = 0;                  // position dans le diagramme
    // Position dans la source lue (generation de membres) : debut de la
    // declaration, accolades du corps (npos si absent), fin de l'en-tete.
    std::size_t decl_offset = std::string::npos;
    std::size_t body_open = std::string::npos;
    std::size_t body_close = std::string::npos;
    std::size_t header_end = std::string::npos;
    bool primary_constructor = false;  // Kotlin : class A(val x: Int)

    [[nodiscard]] std::string qualified() const { return package.empty() ? name : package + "." + name; }
};

struct Relation {
    std::string from;  // nom qualifie
    std::string to;
    // extends, implements, association, aggregation, composition, dependency
    std::string kind = "association";
    std::string label;          // nom du role (attribut)
    std::string multiplicity;   // cote `to` : 1, 0..1, 0..*, 1..*
};

struct Model {
    std::vector<Class> classes;
    std::vector<Relation> relations;
    [[nodiscard]] Class* find(std::string_view qualified_or_simple);
    [[nodiscard]] const Class* find(std::string_view qualified_or_simple) const;
};

// ── JSON ──
[[nodiscard]] Json to_json(const Model& m);
[[nodiscard]] Model from_json(const Json& j);

// ── Lecture du code ──

// Types declares dans un fichier source (sans relations).
[[nodiscard]] std::vector<Class> parse_java(std::string_view source);
[[nodiscard]] std::vector<Class> parse_kotlin(std::string_view source);

// Modele d'un dossier (projet, module ou package) : tous les .java et .kt
// sous `dir` (dossiers build, target, .git… ignores), relations deduites des
// heritages et des attributs, positions en grille.
[[nodiscard]] Model extract(const std::filesystem::path& dir, const std::filesystem::path& workspace, std::size_t max_files = 2000);

// Heritages et associations deduits des classes du modele (remplace les
// relations existantes de ces genres, garde les autres).
void infer_relations(Model& m);
// Positions en grille pour les classes sans position.
void layout(Model& m);

// ── Generation de code ──

struct GenerationReport {
    std::vector<std::string> created;   // chemins relatifs
    std::vector<std::string> updated;
    std::vector<std::string> skipped;   // avec la raison
};

// Source complete d'une classe du modele (nouveau fichier).
[[nodiscard]] std::string class_source(const Class& c, const Model& m);
// Ajoute a `source` (fichier existant de la classe) les attributs et
// operations du modele qui manquent. Renvoie std::nullopt si la classe n'y
// est pas trouvee.
[[nodiscard]] std::optional<std::string> merge_into(std::string_view source, const Class& c, const Model& m);

// Ecrit le code de toutes les classes : fichiers existants completes,
// nouveaux fichiers sous `module_dir` (src/main/java ou src/main/kotlin).
GenerationReport generate(const Model& m, const std::filesystem::path& workspace, const std::filesystem::path& module_dir);

// ── Export ──
[[nodiscard]] std::string to_plantuml(const Model& m);

}  // namespace eu::javamod::uml
