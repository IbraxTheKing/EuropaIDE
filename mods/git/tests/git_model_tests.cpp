#include <catch2/catch_test_macros.hpp>

#include "git_model.hpp"

using namespace eu::gitmod;
using namespace std::string_literals;

TEST_CASE("parse_status lit branche, suivi et fichiers", "[git]") {
    const std::string out =
        "# branch.oid 1234567890abcdef\0"
        "# branch.head main\0"
        "# branch.upstream origin/main\0"
        "# branch.ab +2 -1\0"
        "1 M. N... 100644 100644 100644 aaa bbb src/main.cpp\0"
        "1 .M N... 100644 100644 100644 aaa bbb README.md\0"
        "1 MM N... 100644 100644 100644 aaa bbb dossier avec espaces/é.txt\0"
        "2 R. N... 100644 100644 100644 aaa bbb R100 nouveau.txt\0ancien.txt\0"
        "u UU N... 100644 100644 100644 100644 a b c conflit.txt\0"
        "? nouveau/fichier.json\0"s;
    const Status st = parse_status(out);
    CHECK(st.head == "main");
    CHECK(st.oid == "1234567890abcdef");
    CHECK(st.upstream == "origin/main");
    CHECK(st.ahead == 2);
    CHECK(st.behind == 1);
    REQUIRE(st.changes.size() == 6);
    CHECK(st.changes[0].path == "src/main.cpp");
    CHECK(st.changes[0].index == 'M');
    CHECK(st.changes[1].worktree == 'M');
    CHECK(st.changes[2].path == "dossier avec espaces/é.txt");
    CHECK(st.changes[3].path == "nouveau.txt");
    CHECK(st.changes[3].orig_path == "ancien.txt");
    CHECK(st.changes[4].conflict);
    CHECK(st.changes[5].untracked);
    CHECK(st.has_staged());
    CHECK(st.has_unstaged());
}

TEST_CASE("parse_status : depot vide et HEAD detachee", "[git]") {
    auto st = parse_status("# branch.oid (initial)\0# branch.head main\0"s);
    CHECK(st.oid.empty());
    CHECK(st.head == "main");
    CHECK_FALSE(st.has_staged());
    st = parse_status("# branch.oid abc\0# branch.head (detached)\0"s);
    CHECK(st.head.empty());
}

TEST_CASE("parse_branches", "[git]") {
    const auto b = parse_branches("*\0main\0origin/main\n \0feature/x\0\n"s);
    REQUIRE(b.size() == 2);
    CHECK(b[0].current);
    CHECK(b[0].upstream == "origin/main");
    CHECK(b[1].name == "feature/x");
    CHECK_FALSE(b[1].current);
}

TEST_CASE("build_view range les fichiers par section", "[git]") {
    const auto st = parse_status(
        "# branch.oid abc\0# branch.head main\0"
        "1 MM N... 100644 100644 100644 a b src/a.cpp\0"
        "? b.txt\0"s);
    UiState ui;
    auto v = build_view(st, {{"main", true, ""}, {"dev", false, ""}}, ui);
    CHECK(v["message"] == "Branche main · non publiée");
    CHECK(v["input"]["action"] == "commit");
    const auto& secs = v["sections"];
    REQUIRE(secs.size() == 3);
    CHECK(secs[0]["title"] == "Modifications indexées");
    CHECK(secs[0]["items"][0]["id"] == "S:src/a.cpp");
    CHECK(secs[0]["items"][0]["description"] == "src");
    CHECK(secs[1]["items"].size() == 2);
    CHECK(secs[1]["items"][1]["decoration"] == "U");
    CHECK(secs[2]["items"][1]["actions"][0]["id"] == "checkout");

    // Annulation armee : l'action devient une confirmation.
    ui.armed_discard = "W:b.txt";
    v = build_view(st, {}, ui);
    CHECK(v["sections"][1]["items"][1]["actions"][1]["destructive"] == true);

    ui.input = UiState::Input::NewBranch;
    ui.clear_input = true;
    v = build_view(st, {}, ui);
    CHECK(v["input"]["action"] == "createBranch");
    CHECK(v["input"]["value"] == "");
}

TEST_CASE("elements, barre d'etat et vues sans depot", "[git]") {
    auto r = parse_item("S:src/a b.cpp");
    REQUIRE(r);
    CHECK(r->kind == 'S');
    CHECK(r->value == "src/a b.cpp");
    CHECK_FALSE(parse_item("x"));

    Status st;
    st.head = "main";
    st.upstream = "origin/main";
    st.ahead = 1;
    const auto item = build_status_item(st);
    CHECK(item["text"] == "main ↑1 ↓0");
    CHECK(item["command"] == "git.sync");

    CHECK(build_no_repo_view(false, "")["message"] == "Git est introuvable.");
    CHECK(build_no_repo_view(true, "")["actions"][0]["id"] == "init");
}
