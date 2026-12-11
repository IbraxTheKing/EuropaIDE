#pragma once

// Creation de classes, interfaces, enums… Java et Kotlin : package deduit
// du dossier, dossiers des packages crees au besoin.

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eu::javamod {

enum class Language { Java, Kotlin };

// Chemin en UTF-8 avec des « / » (chemins relatifs des diagrammes, -pl de Maven).
[[nodiscard]] std::string generic_utf8(const std::filesystem::path& p);

// Racine de sources qui contient `file` (src/main/java, src/test/kotlin…,
// ou src/ d'un projet sans outil de construction), ou vide.
[[nodiscard]] std::filesystem::path source_root_of(const std::filesystem::path& file);
// Package d'un fichier ou dossier d'apres sa racine de sources (« com.acme »).
[[nodiscard]] std::string package_for(const std::filesystem::path& path);

// Racine de sources d'un module pour un langage (cree ou non).
[[nodiscard]] std::filesystem::path module_source_root(const std::filesystem::path& module_dir, Language lang, bool test = false);

// « com.acme.Facture » -> {« com.acme », « Facture »}.
struct QualifiedName {
    std::string package;
    std::string name;
};
[[nodiscard]] std::optional<QualifiedName> parse_qualified_name(std::string_view text);
[[nodiscard]] bool valid_identifier(std::string_view s);
[[nodiscard]] bool valid_package(std::string_view s);

// Genres : class, abstract, interface, enum, record, annotation (Java) ;
// class, abstract, interface, enum, data, object, sealed (Kotlin).
[[nodiscard]] std::string type_source(Language lang, std::string_view package, std::string_view name, std::string_view kind);

// Contenu initial d'un nouveau fichier .java ou .kt (classe du nom du
// fichier, dans le package de son dossier) ; vide pour une autre extension.
[[nodiscard]] std::string new_file_template(const std::filesystem::path& file);

}  // namespace eu::javamod
