#include <catch2/catch_test_macros.hpp>

#include "europa/text/text_buffer.hpp"

using eu::text::LineEnding;
using eu::text::Position;
using eu::text::TextBuffer;

TEST_CASE("Decoupage en lignes et fins de ligne", "[text]") {
    TextBuffer a("un\r\ndeux\r\n");
    CHECK(a.line_count() == 3);
    CHECK(a.line(1) == "deux");
    CHECK(a.line(2).empty());
    CHECK(a.line_ending() == LineEnding::CrLf);
    CHECK(a.text() == "un\r\ndeux\r\n");
    CHECK(a.length() == 10);

    TextBuffer b;
    CHECK(b.line_count() == 1);
    CHECK(b.text().empty());
    CHECK(b.line_ending() == LineEnding::Lf);
}

TEST_CASE("Insertion et suppression sur plusieurs lignes", "[text]") {
    TextBuffer t("abc\ndef");
    auto end = t.insert(Position{0, 1}, "X\nY");
    CHECK(end == Position{1, 1});
    CHECK(t.text() == "aX\nYbc\ndef");
    t.erase(Position{0, 1}, Position{2, 1});
    CHECK(t.text() == "aef");
    CHECK(t.line_count() == 1);
    t.erase(Position{0, 3}, Position{0, 0});  // bornes inversees
    CHECK(t.text().empty());
}

TEST_CASE("Les positions sont bornees et alignees sur l'UTF-8", "[text]") {
    TextBuffer t("\xC3\xA9t\xC3\xA9");  // "ete" accentue
    CHECK(t.clamp(Position{0, 1}) == Position{0, 0});
    CHECK(t.clamp(Position{0, 99}) == Position{0, 5});
    CHECK(t.clamp(Position{9, 0}) == Position{0, 5});
}

TEST_CASE("Annuler, retablir et etat enregistre", "[text]") {
    TextBuffer t("hello");
    t.mark_saved();
    t.insert(Position{0, 5}, " ");
    t.insert(Position{0, 6}, "world");  // meme pas d'annulation
    t.undo_boundary();
    t.erase(Position{0, 0}, Position{0, 1});
    CHECK(t.text() == "ello world");
    CHECK(t.modified());

    Position c;
    REQUIRE(t.undo(&c));
    CHECK(t.text() == "hello world");
    CHECK(c == Position{0, 1});
    REQUIRE(t.undo(&c));
    CHECK(t.text() == "hello");
    CHECK(c == Position{0, 5});
    CHECK_FALSE(t.modified());
    CHECK_FALSE(t.can_undo());

    REQUIRE(t.redo(&c));
    CHECK(t.text() == "hello world");
    CHECK(c == Position{0, 11});
    CHECK(t.modified());

    // Une nouvelle modification efface l'historique de retablissement.
    t.insert(Position{0, 0}, ">");
    CHECK_FALSE(t.can_redo());
}

TEST_CASE("Annuler une suppression sur plusieurs lignes", "[text]") {
    TextBuffer t("a\r\nb\r\nc");
    t.erase(Position{0, 1}, Position{2, 0});
    CHECK(t.text() == "ac");
    t.undo();
    CHECK(t.text() == "a\r\nb\r\nc");
}
