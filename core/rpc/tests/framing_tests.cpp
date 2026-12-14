#include <catch2/catch_test_macros.hpp>

#include "europa/rpc/framing.hpp"

using eu::rpc::FrameReader;

TEST_CASE("frame ajoute Content-Length", "[rpc]") {
    CHECK(eu::rpc::frame("{}") == "Content-Length: 2\r\n\r\n{}");
}

TEST_CASE("FrameReader reassemble des morceaux quelconques", "[rpc]") {
    const std::string stream = eu::rpc::frame(R"({"a":1})") + eu::rpc::frame("[éà]") + eu::rpc::frame("");
    FrameReader r;
    std::vector<std::string> got;
    for (char c : stream) {
        r.feed(std::string_view(&c, 1));
        while (auto m = r.next()) got.push_back(*m);
    }
    REQUIRE(got.size() == 3);
    CHECK(got[0] == R"({"a":1})");
    CHECK(got[1] == "[éà]");
    CHECK(got[2].empty());
    CHECK_FALSE(r.corrupted());
}

TEST_CASE("FrameReader accepte d'autres en-tetes et la casse", "[rpc]") {
    FrameReader r;
    r.feed("content-length: 2\r\nContent-Type: application/vscode-jsonrpc; charset=utf-8\r\n\r\n{}");
    CHECK(r.next() == std::optional<std::string>("{}"));
    CHECK_FALSE(r.next());
}

TEST_CASE("FrameReader signale un en-tete invalide", "[rpc]") {
    FrameReader r;
    r.feed("Content-Length: abc\r\n\r\n{}");
    CHECK_FALSE(r.next());
    CHECK(r.corrupted());
    FrameReader r2;
    r2.feed("X: 1\r\n\r\n{}");
    CHECK_FALSE(r2.next());
    CHECK(r2.corrupted());
}

TEST_CASE("FrameReader refuse un message trop gros", "[rpc]") {
    FrameReader r(16);
    r.feed(eu::rpc::frame("0123456789"));
    CHECK(r.next() == std::optional<std::string>("0123456789"));
    r.feed("Content-Length: 17\r\n\r\n");
    CHECK_FALSE(r.next());
    CHECK(r.corrupted());
    FrameReader defaut;
    defaut.feed("Content-Length: 99999999999\r\n\r\n");
    CHECK_FALSE(defaut.next());
    CHECK(defaut.corrupted());
}
