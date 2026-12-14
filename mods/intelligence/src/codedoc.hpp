// Fonctions d'un fichier source et commentaires de documentation, pour
// « Commenter la fonction » et « Commenter le fichier ».
//
// Le reperage est volontairement simple et sans serveur de langage : il
// marche pour les langages a accolades (Java, Kotlin, C, C++, C#, Rust,
// JavaScript, TypeScript, Go, PHP, Swift…) et pour Python (indentation).
// Le modele ne fait que rediger le texte ; l'insertion se fait ici, sans
// jamais toucher au code.
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eu::ai::codedoc {

// Fonction reperee dans un fichier (lignes a partir de 0).
struct FnSpan {
    std::string name;
    std::size_t start = 0;       // premiere ligne (annotations, decorateurs)
    std::size_t decl = 0;        // ligne de la signature
    std::size_t header_end = 0;  // ligne qui ouvre le corps (`{`, `:`)
    std::size_t end = 0;         // derniere ligne du corps
    std::string indent;          // indentation de la declaration
    bool documented = false;     // une documentation la precede deja

    bool operator==(const FnSpan&) const = default;
};

// Toutes les fonctions du fichier (methodes comprises), dans l'ordre.
[[nodiscard]] std::vector<FnSpan> functions(std::string_view text, std::string_view language);

// Fonction qui contient la ligne `line` (la plus interieure).
[[nodiscard]] std::optional<FnSpan> function_at(std::string_view text, std::string_view language, std::size_t line);

// Code d'une fonction (lignes start..=end).
[[nodiscard]] std::string span_text(std::string_view text, const FnSpan& f);

// Ligne ou inserer la documentation (en colonne 0) et son indentation.
[[nodiscard]] std::pair<std::size_t, std::string> doc_insertion(std::string_view text, std::string_view language, const FnSpan& f);

// Met le texte du modele (« resume », « @param x … ») dans la syntaxe de
// documentation du langage ; chaque ligne finit par un saut de ligne.
[[nodiscard]] std::string format_doc(std::string_view doc, std::string_view language, std::string_view indent, bool file_header);

// Ligne du commentaire d'en-tete d'un fichier : apres le shebang et
// l'encodage Python ; rien si un commentaire ouvre deja le fichier.
[[nodiscard]] std::optional<std::size_t> header_line(std::string_view text, std::string_view language);

}  // namespace eu::ai::codedoc
