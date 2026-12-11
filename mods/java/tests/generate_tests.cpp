#include <catch2/catch_test_macros.hpp>

#include <algorithm>

#include "generate.hpp"

namespace fs = std::filesystem;
using namespace eu::javamod;
using namespace eu::javamod::gen;

namespace {

// Applique les insertions (de la fin vers le debut).
std::string apply_ins(std::string text, const Result& r) {
    auto ins = r.insertions;
    std::sort(ins.begin(), ins.end(), [](const Insertion& a, const Insertion& b) {
        return a.line != b.line ? a.line > b.line : a.column > b.column;
    });
    for (const auto& i : ins) {
        std::size_t off = 0;
        for (int l = 0; l < i.line; ++l) off = text.find('\n', off) + 1;
        text.replace(off + static_cast<std::size_t>(i.column), static_cast<std::size_t>(i.remove), i.text);
    }
    return text;
}

const Kind* kind(const ClassInfo& c, std::string_view id) {
    for (const auto& k : c.kinds) {
        if (k.id == id) return &k;
    }
    return nullptr;
}

const char* kJava = R"(package com.acme;

public class Facture {
    private final String numero;
    private double montant;
    private boolean payee;
    private static int compteur;

    public double getMontant() {
        return montant;
    }
}
)";

}  // namespace

TEST_CASE("generation : genres proposes pour une classe Java") {
    auto info = class_info(kJava, Language::Java, 4);
    REQUIRE(info);
    CHECK(info->name == "Facture");
    CHECK(info->qualified == "com.acme.Facture");
    const auto* ctor = kind(*info, "constructor");
    REQUIRE(ctor);
    CHECK(ctor->fields.size() == 3);  // pas le champ statique
    const auto* getters = kind(*info, "getters");
    REQUIRE(getters);
    REQUIRE(getters->fields.size() == 2);  // getMontant existe deja
    CHECK(getters->fields[0].name == "numero");
    const auto* setters = kind(*info, "setters");
    REQUIRE(setters);
    CHECK(setters->fields.size() == 2);  // numero est final
    CHECK(kind(*info, "test"));
    CHECK_FALSE(class_info(kJava, Language::Java, 0));  // ligne du package
}

TEST_CASE("generation : constructeur et accesseurs Java") {
    auto r = generate(kJava, Language::Java, 5, "constructor", {"numero", "montant"});
    REQUIRE(r.error.empty());
    auto out = apply_ins(kJava, r);
    CHECK(out.find("    }\n\n    public Facture(String numero, double montant) {\n        this.numero = numero;\n"
                   "        this.montant = montant;\n    }\n}\n") != std::string::npos);
    CHECK(r.cursor_line == 12);

    r = generate(kJava, Language::Java, 5, "accessors", {"numero", "payee"});
    out = apply_ins(kJava, r);
    CHECK(out.find("public String getNumero() {\n        return numero;\n    }") != std::string::npos);
    CHECK(out.find("setNumero") == std::string::npos);
    CHECK(out.find("public boolean isPayee()") != std::string::npos);
    CHECK(out.find("public void setPayee(boolean payee) {\n        this.payee = payee;\n    }") != std::string::npos);
}

TEST_CASE("generation : equals/hashCode et toString Java ajoutent l'import") {
    auto r = generate(kJava, Language::Java, 3, "equalsHashCode", {"numero", "montant"});
    REQUIRE(r.error.empty());
    auto out = apply_ins(kJava, r);
    CHECK(out.starts_with("package com.acme;\n\nimport java.util.Objects;\n\npublic class Facture"));
    CHECK(out.find("return Objects.equals(numero, that.numero)\n                && Double.compare(montant, that.montant) == 0;") !=
          std::string::npos);
    CHECK(out.find("return Objects.hash(numero, montant);") != std::string::npos);

    r = generate(kJava, Language::Java, 3, "toString", {"numero", "payee"});
    out = apply_ins(kJava, r);
    CHECK(out.find("return \"Facture{\" +\n                \"numero='\" + numero + '\\'' +\n                \", payee=\" + payee +\n"
                   "                '}';") != std::string::npos);
}

TEST_CASE("generation : Kotlin") {
    const std::string src = "package a\n\nclass Point {\n    var x: Int = 0\n    var y: Int = 0\n}\n";
    auto info = class_info(src, Language::Kotlin, 3);
    REQUIRE(info);
    CHECK_FALSE(kind(*info, "getters"));
    REQUIRE(kind(*info, "constructor"));
    auto r = generate(src, Language::Kotlin, 3, "constructor", {"x", "y"});
    CHECK(apply_ins(src, r).find("    constructor(x: Int, y: Int) {\n        this.x = x\n        this.y = y\n    }\n}") != std::string::npos);

    const std::string data = "package a\n\nclass Paire(val a: String, val b: Int)\n";
    info = class_info(data, Language::Kotlin, 2);
    REQUIRE(info);
    CHECK_FALSE(kind(*info, "constructor"));  // constructeur principal
    r = generate(data, Language::Kotlin, 2, "toString", {"a", "b"});
    REQUIRE(r.error.empty());
    CHECK(apply_ins(data, r) == "package a\n\nclass Paire(val a: String, val b: Int) {\n    override fun toString(): String {\n"
                            "        return \"Paire(a=${a}, b=${b})\"\n    }\n}\n");
    r = generate(data, Language::Kotlin, 2, "equalsHashCode", {"a"});
    const auto out = apply_ins(data, r);
    CHECK(out.find("import java.util.Objects\n") != std::string::npos);
    CHECK(out.find("if (other !is Paire) return false\n        return a == other.a\n") != std::string::npos);
}

TEST_CASE("generation : classe interne et corps sur une ligne") {
    const std::string src = "class A {\n    class B { int v; }\n}\n";
    auto info = class_info(src, Language::Java, 1);
    REQUIRE(info);
    CHECK(info->name == "B");
    auto r = generate(src, Language::Java, 1, "getters", {"v"});
    CHECK(apply_ins(src, r) == "class A {\n    class B { int v;\n\n        public int getV() {\n            return v;\n        }\n    }\n}\n");
}

TEST_CASE("tests : chemin, source et dependances") {
    CHECK(test_path_for("/w/app/src/main/java/com/acme/Facture.java") == fs::path("/w/app/src/test/java/com/acme/FactureTest.java"));
    CHECK(test_path_for("/w/app/src/main/kotlin/a/B.kt") == fs::path("/w/app/src/test/kotlin/a/BTest.kt"));
    CHECK(test_path_for("/w/autre/B.java").empty());
    CHECK(is_test_file("/w/app/src/test/java/a/BTest.java"));
    CHECK_FALSE(is_test_file("/w/app/src/main/java/a/B.java"));

    CHECK(testable_methods(kJava, Language::Java) == std::vector<std::string>{"getMontant"});
    const auto java = test_source(Language::Java, "com.acme", "Facture", {"getMontant"});
    CHECK(java.find("package com.acme;\n\nimport org.junit.jupiter.api.Test;\n") == 0);
    CHECK(java.find("class FactureTest {\n\n    @Test\n    void getMontant() {\n    }\n}\n") != std::string::npos);
    const auto kt = test_source(Language::Kotlin, "", "B", {});
    CHECK(kt.find("    fun creation() {") != std::string::npos);

    const std::string pom = "<project>\n  <dependencyManagement>\n    <dependencies>\n    </dependencies>\n  </dependencyManagement>\n</project>\n";
    auto p = add_junit_to_pom(pom);
    REQUIRE(p);
    CHECK(p->find("</dependencyManagement>\n    <dependencies>\n        <dependency>") != std::string::npos);
    CHECK_FALSE(add_junit_to_pom(*p));
    auto g = add_junit_to_gradle("plugins {\n    java\n}\n\ndependencies {\n}\n", true);
    REQUIRE(g);
    CHECK(g->find("dependencies {\n    testImplementation(platform(") != std::string::npos);
    CHECK(g->find("tasks.test {\n    useJUnitPlatform()\n}") != std::string::npos);
}
