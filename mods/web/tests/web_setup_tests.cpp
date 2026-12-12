#include <catch2/catch_test_macros.hpp>

#include "web_setup.hpp"

using namespace eu::webmod;

TEST_CASE("serveurs declares", "[web]") {
    const auto s = language_servers("/n/node", "/p/vscode-langservers-extracted", "/m/schemas");
    REQUIRE(s.size() == 3);
    CHECK(s[0]["id"] == "html");
    CHECK(s[1]["languages"] == eu::Json{"css", "scss", "less"});
    CHECK(s[2]["args"][1] == "--stdio");
    CHECK(s[2]["settings"]["json"]["schemas"][0]["url"] == "file:///m/schemas/mod.schema.json");
    CHECK(s[1]["settings"]["css"]["validate"] == true);
}
