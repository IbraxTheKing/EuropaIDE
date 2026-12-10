#pragma once

// Generation de membres dans l'editeur (Ctrl+Espace) : constructeur,
// accesseurs, toString, equals/hashCode pour Java et Kotlin, et creation
// de la classe de test JUnit 5 d'une classe.

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "codegen.hpp"

namespace eu::javamod::gen {

// Champ propose dans la liste a cocher.
struct FieldChoice {
    std::string name;
    std::string label;   // « nom : Type »
    bool checked = true;
};

// Genre de generation propose pour la classe sous le curseur.
struct Kind {
    std::string id;      // constructor, getters, setters, accessors, toString, equalsHashCode, test
    std::string label;
    std::vector<FieldChoice> fields;  // vide : pas de liste a cocher
};

struct ClassInfo {
    std::string name;        // nom simple
    std::string qualified;   // avec le package
    Language language = Language::Java;
    std::vector<Kind> kinds;
};

// Classe la plus interieure qui contient la ligne `line` (0-based).
[[nodiscard]] std::optional<ClassInfo> class_info(std::string_view source, Language lang, int line);

// Insertion dans le texte : ligne (0-based) et colonne en octets.
struct Insertion {
    int line = 0;
    int column = 0;
    std::string text;
    int remove = 0;  // octets remplaces sur la meme ligne
};

struct Result {
    std::vector<Insertion> insertions;  // dans l'ordre du texte
    std::string error;                  // non vide : rien a inserer
    int cursor_line = -1;               // ligne a montrer apres l'insertion
};

// Membres `kind` pour les champs `fields` de la classe sous `line`.
[[nodiscard]] Result generate(std::string_view source, Language lang, int line, std::string_view kind,
                              const std::vector<std::string>& fields);

// ── Tests ──

// Fichier de test d'un fichier source : src/main/java/a/B.java ->
// src/test/java/a/BTest.java (src/main/kotlin -> src/test/kotlin) ; vide si
// le fichier n'est pas sous une racine de sources.
[[nodiscard]] std::filesystem::path test_path_for(const std::filesystem::path& source_file);
// Vrai si le fichier est lui-meme une classe de test (src/test/… ou *Test).
[[nodiscard]] bool is_test_file(const std::filesystem::path& file);
// Source de la classe de test : une methode @Test par operation publique.
[[nodiscard]] std::string test_source(Language lang, std::string_view package, std::string_view class_name,
                                      const std::vector<std::string>& methods);
// Operations publiques (hors constructeurs) de la classe principale d'un source.
[[nodiscard]] std::vector<std::string> testable_methods(std::string_view source, Language lang);

// Ajoute JUnit 5 a un pom.xml ou build.gradle(.kts) qui ne l'a pas ;
// std::nullopt si deja present (ou format non reconnu).
[[nodiscard]] std::optional<std::string> add_junit_to_pom(std::string pom);
[[nodiscard]] std::optional<std::string> add_junit_to_gradle(std::string build, bool kts);

}  // namespace eu::javamod::gen
