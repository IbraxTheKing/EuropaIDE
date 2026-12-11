#include <catch2/catch_test_macros.hpp>

#include "codegen.hpp"

namespace fs = std::filesystem;
using namespace eu::javamod;

TEST_CASE("package deduit du dossier") {
    CHECK(package_for("/w/app/src/main/java/com/acme/model/Facture.java") == "com.acme.model");
    CHECK(package_for("/w/app/src/test/kotlin/com/acme/FactureTest.kt") == "com.acme");
    CHECK(package_for("/w/app/src/main/java/Main.java").empty());
    CHECK(package_for("/w/simple/src/org/demo/App.java") == "org.demo");
    CHECK(package_for("/w/app/src/main/java/com/acme") == "com.acme");
    CHECK(package_for("/w/autre/App.java").empty());
    CHECK(source_root_of("/w/app/src/main/kotlin/a/B.kt") == fs::path("/w/app/src/main/kotlin"));
}

TEST_CASE("noms qualifies") {
    auto q = parse_qualified_name(" com.acme.Facture.java ");
    REQUIRE(q);
    CHECK(q->package == "com.acme");
    CHECK(q->name == "Facture");
    CHECK(parse_qualified_name("Facture")->package.empty());
    CHECK_FALSE(parse_qualified_name("com.acme.class"));
    CHECK_FALSE(parse_qualified_name("com..A"));
    CHECK_FALSE(parse_qualified_name("1A"));
    CHECK(valid_package("com.acme.été"));
}

TEST_CASE("modeles de types Java et Kotlin") {
    CHECK(type_source(Language::Java, "com.acme", "Facture", "class") == "package com.acme;\n\npublic class Facture {\n}\n");
    CHECK(type_source(Language::Java, "", "Forme", "interface") == "public interface Forme {\n}\n");
    CHECK(type_source(Language::Java, "a", "Point", "record") == "package a;\n\npublic record Point() {\n}\n");
    CHECK(type_source(Language::Kotlin, "a", "Couleur", "enum") == "package a\n\nenum class Couleur {\n}\n");
    CHECK(type_source(Language::Kotlin, "a", "Client", "data").starts_with("package a\n\ndata class Client("));
    CHECK(new_file_template("/w/p/src/main/java/com/acme/Panier.java") == "package com.acme;\n\npublic class Panier {\n}\n");
    CHECK(new_file_template("/w/p/src/main/kotlin/com/acme/utils.kt") == "package com.acme\n\nclass utils {\n}\n");
    CHECK(new_file_template("/w/p/src/main/java/com/acme/package-info.java") == "package com.acme;\n");
    CHECK(new_file_template("/w/p/README.md").empty());
}
