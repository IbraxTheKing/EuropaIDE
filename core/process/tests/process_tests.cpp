#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <string>

#include "europa/process/process.hpp"

using eu::process::Spec;

namespace {
Spec child(std::vector<std::string> args) { return Spec{EUROPA_TEST_CHILD, std::move(args), {}, {}}; }
}  // namespace

TEST_CASE("run recopie stdin et separe stdout de stderr", "[process]") {
    auto r = eu::process::run(child({"echo"}), "bonjour\nles accents : éàü\n");
    REQUIRE(r);
    CHECK(r->exit_code == 0);
    CHECK(r->out == "bonjour\nles accents : éàü\n");
    CHECK(r->err.empty());

    auto e = eu::process::run(child({"exit", "3"}));
    REQUIRE(e);
    CHECK(e->exit_code == 3);
    CHECK(e->out == "out");
    CHECK(e->err == "err");
}

TEST_CASE("run gere de gros volumes sans interblocage", "[process]") {
    const std::string big(1 << 20, 'x');
    auto r = eu::process::run(child({"echo"}), big);
    REQUIRE(r);
    CHECK(r->out.size() == big.size());
}

TEST_CASE("l'environnement et le dossier de travail sont transmis", "[process]") {
    auto spec = child({"env", "EUROPA_TEST_VAR"});
    spec.env.emplace_back("EUROPA_TEST_VAR", "valeur 42");
    auto r = eu::process::run(spec);
    REQUIRE(r);
    CHECK(r->out == "valeur 42");

    const auto dir = std::filesystem::temp_directory_path() / "europa-process-cwd";
    std::filesystem::create_directories(dir);
    auto p = child({"pwd"});
    p.cwd = dir;
    auto r2 = eu::process::run(p);
    REQUIRE(r2);
    CHECK(r2->out == "europa-process-cwd");
}

TEST_CASE("un executable absent renvoie NotFound", "[process]") {
    auto r = eu::process::run(Spec{"europa-executable-qui-n-existe-pas", {}, {}, {}});
    REQUIRE_FALSE(r);
    CHECK(r.error().code() == eu::ErrorCode::NotFound);
}

TEST_CASE("kill arrete un enfant bloque", "[process]") {
    auto c = eu::process::Child::spawn(child({"sleep"}));
    REQUIRE(c);
    CHECK_FALSE((*c)->try_wait().has_value());
    (*c)->kill();
    (*c)->wait();
    CHECK((*c)->try_wait().has_value());
    char buf[16];
    CHECK((*c)->read_stdout(buf, sizeof buf) == 0);
}

TEST_CASE("resident_bytes mesure un enfant vivant", "[process]") {
    auto c = eu::process::Child::spawn(child({"sleep"}));
    REQUIRE(c);
    const auto bytes = eu::process::resident_bytes((*c)->pid());
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
    REQUIRE(bytes.has_value());
    CHECK(*bytes > 0);
#endif
    (*c)->kill();
    (*c)->wait();
    CHECK_FALSE(eu::process::resident_bytes(-1).has_value());
}

TEST_CASE("find_executable et current_executable", "[process]") {
    CHECK_FALSE(eu::process::find_executable("europa-executable-qui-n-existe-pas"));
    CHECK(std::filesystem::exists(eu::process::current_executable()));
}

#ifdef _WIN32
TEST_CASE("chemin \\\\?\\ avec des / (dossier des Mods canonique)", "[process]") {
    // L'interface donne des chemins canoniques \\?\C:\… ; le manifeste ajoute
    // « bin/europa-mod-….exe ». CreateProcess refuse les « / » dans ce cas.
    const auto canonical = std::filesystem::canonical(EUROPA_TEST_CHILD);
    const std::wstring verbatim = L"\\\\?\\" + canonical.parent_path().wstring() + L"/" + canonical.filename().wstring();
    auto r = eu::process::run(Spec{std::filesystem::path(verbatim), {"echo"}, {}, {}}, "ok");
    REQUIRE(r);
    CHECK(r->out == "ok");
}
#endif
