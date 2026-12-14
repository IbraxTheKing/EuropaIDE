#include <catch2/catch_test_macros.hpp>

#include <string_view>

#include "europa_core.h"

TEST_CASE("L'API C expose version et ABI", "[capi]") {
    CHECK(europa_core_abi_version() == EUROPA_CORE_ABI_VERSION);
    CHECK_FALSE(std::string_view(europa_core_version()).empty());
}

TEST_CASE("Le selftest du Core reussit", "[capi]") {
    CHECK(europa_core_selftest() == 0);
}

TEST_CASE("Le tampon de texte est utilisable par l'API C", "[capi]") {
    const std::string_view src = "un\r\ndeux";
    europa_text_buffer* b = europa_text_new(src.data(), src.size());
    REQUIRE(b != nullptr);
    CHECK(europa_text_line_count(b) == 2);
    CHECK(europa_text_line_ending(b) == EUROPA_TEXT_EOL_CRLF);
    size_t len = 0;
    const char* l = europa_text_line(b, 1, &len);
    CHECK(std::string_view(l, len) == "deux");

    const auto end = europa_text_replace(b, {0, 2}, {1, 0}, " et ", 4);
    CHECK(end.line == 0);
    CHECK(end.column == 6);
    char* all = europa_text_contents(b, &len);
    CHECK(std::string_view(all, len) == "un et deux");
    europa_text_string_free(all);
    CHECK(europa_text_modified(b) == 1);

    europa_text_pos c{};
    CHECK(europa_text_undo(b, &c) == 1);
    CHECK(europa_text_modified(b) == 0);
    CHECK(europa_text_redo(b, &c) == 1);
    europa_text_free(b);
}

TEST_CASE("Les clauses when sont evaluees par l'API C", "[capi]") {
    CHECK(europa_when_evaluate("", "{}") == 1);
    CHECK(europa_when_evaluate("editorLangId == java && !busy", R"({"editorLangId":"java"})") == 1);
    CHECK(europa_when_evaluate("explorerResourceIsFolder", R"({"explorerResourceIsFolder":false})") == 0);
    CHECK(europa_when_evaluate("a &&", "{}") == -1);
    CHECK(europa_when_evaluate("a", "pas du json") == 0);
}
