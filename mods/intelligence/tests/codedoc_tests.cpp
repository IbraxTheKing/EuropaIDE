#include <catch2/catch_test_macros.hpp>

#include "codedoc.hpp"

using namespace eu::ai::codedoc;

namespace {

std::vector<std::string> names(const std::vector<FnSpan>& f) {
    std::vector<std::string> out;
    for (const auto& x : f) out.push_back(x.name);
    return out;
}

constexpr const char* kJava =
    "package a;\n\npublic class Calc {\n    private int total;\n\n    @Override\n    public int add(int a, int b) {\n        if (a > 0) {\n"
    "            return a + b;\n        }\n        return b;\n    }\n\n    /** Déjà documentée. */\n    void reset() { total = 0; }\n\n"
    "    abstract void x();\n}\n";

}  // namespace

TEST_CASE("codedoc : methodes Java et annotations", "[ai][codedoc]") {
    const auto f = functions(kJava, "java");
    REQUIRE(names(f) == std::vector<std::string>{"add", "reset"});
    CHECK(f[0].start == 5);
    CHECK(f[0].decl == 6);
    CHECK(f[0].header_end == 6);
    CHECK(f[0].end == 11);
    CHECK(f[0].indent == "    ");
    CHECK_FALSE(f[0].documented);
    CHECK(f[1].documented);
    CHECK(function_at(kJava, "java", 8)->name == "add");
    CHECK_FALSE(function_at(kJava, "java", 3));
}

TEST_CASE("codedoc : Rust, Kotlin, JavaScript et C++", "[ai][codedoc]") {
    const char* rs = "fn main() {\n    let x = foo(1);\n    if x {\n    }\n}\n\npub async fn foo(\n    a: u32,\n) -> u32 {\n    a\n}\n";
    CHECK(names(functions(rs, "rust")) == std::vector<std::string>{"main", "foo"});
    const char* kt = "class A {\n    fun greet(name: String): String {\n        return \"Hi $name\"\n    }\n}\n";
    CHECK(functions(kt, "kotlin")[0].name == "greet");
    const char* js = "const add = (a, b) => {\n  return a + b;\n};\nfunction mul(a, b) {\n  return a * b; // }\n}\nfoo(1, 2);\n";
    const auto f = functions(js, "javascript");
    REQUIRE(names(f) == std::vector<std::string>{"add", "mul"});
    CHECK(f[1].end == 5);
    const char* cpp = "#include <x>\nint Calc::add(int a, int b) const\n{\n    return a + b;\n}\nint proto(int);\n";
    const auto g = functions(cpp, "cpp");
    REQUIRE(g.size() == 1);
    CHECK(g[0].name == "add");
    CHECK(g[0].header_end == 2);
    CHECK(g[0].end == 4);
}

TEST_CASE("codedoc : fonctions Python et docstrings", "[ai][codedoc]") {
    const char* py =
        "import os\n\n@cache\ndef add(a,\n        b):\n    return a + b\n\nclass A:\n    def m(self):\n        \"\"\"Doc.\"\"\"\n"
        "        def inner():\n            pass\n        return 1\n";
    const auto f = functions(py, "python");
    REQUIRE(names(f) == std::vector<std::string>{"add", "m"});
    CHECK(f[0].start == 2);
    CHECK(f[0].decl == 3);
    CHECK(f[0].header_end == 4);
    CHECK(f[0].end == 5);
    CHECK(f[1].documented);
    CHECK(function_at(py, "python", 11)->name == "m");
    const auto [at, indent] = doc_insertion(py, "python", f[0]);
    CHECK(at == 5);
    CHECK(indent == "    ");
    CHECK(span_text(py, f[0]) == "@cache\ndef add(a,\n        b):\n    return a + b");
}

TEST_CASE("codedoc : commentaires selon le langage", "[ai][codedoc]") {
    const char* doc = "Additionne deux entiers.\n@param a premier terme\n@param b: second terme\n@return la somme";
    CHECK(format_doc(doc, "java", "    ", false) ==
          "    /**\n     * Additionne deux entiers.\n     * @param a premier terme\n     * @param b: second terme\n     * @return la somme\n     */\n");
    CHECK(format_doc(doc, "python", "    ", false) ==
          "    \"\"\"\n    Additionne deux entiers.\n    :param a: premier terme\n    :param b: second terme\n    :return: la somme\n    \"\"\"\n");
    CHECK(format_doc(doc, "rust", "", false) == "/// Additionne deux entiers.\n/// * `a` : premier terme\n/// * `b` : second terme\n/// Renvoie la somme\n");
    CHECK(format_doc(doc, "csharp", "", false).find("/// <param name=\"a\">premier terme</param>") != std::string::npos);
    CHECK(format_doc("Rôle.", "cpp", "", true) == "/*\n * Rôle.\n */\n");
}

TEST_CASE("codedoc : en-tete apres le shebang, sauf commentaire deja la", "[ai][codedoc]") {
    CHECK(header_line("#!/usr/bin/env python\nimport os\n", "python") == 1u);
    CHECK_FALSE(header_line("// Licence MIT\nint x;\n", "cpp"));
    CHECK(header_line("#include <x>\n", "cpp") == 0u);
    CHECK_FALSE(header_line("\"\"\"Module.\"\"\"\n", "python"));
}
