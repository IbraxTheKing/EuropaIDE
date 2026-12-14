#include <catch2/catch_test_macros.hpp>

#include <vector>

#include "europa/rpc/peer.hpp"

using eu::Json;
using namespace eu::rpc;

namespace {
// Deux extremites reliees directement en memoire.
struct Pair {
    std::shared_ptr<Peer> a, b;
    std::vector<std::string> a_out;
    Pair() {
        a = Peer::create([this](std::string_view m) {
            a_out.emplace_back(m);
            b->receive(m);
            return true;
        });
        b = Peer::create([this](std::string_view m) {
            a->receive(m);
            return true;
        });
    }
};
}  // namespace

TEST_CASE("requete, reponse et notification", "[rpc]") {
    Pair p;
    p.b->on_request("add", [](const Json& params) -> Result { return params[0].get<int>() + params[1].get<int>(); });
    std::optional<Result> got;
    p.a->request("add", Json::array({2, 3}), [&](Result r) { got = std::move(r); });
    REQUIRE(got);
    REQUIRE(got->has_value());
    CHECK(**got == 5);

    Json seen;
    p.b->on_notification("hello", [&](const Json& params) { seen = params; });
    p.a->notify("hello", Json{{"x", 1}});
    CHECK(seen == Json{{"x", 1}});
    CHECK(Json::parse(p.a_out.back()).contains("id") == false);
}

TEST_CASE("methode inconnue et exception", "[rpc]") {
    Pair p;
    std::optional<Result> got;
    p.a->request("nope", nullptr, [&](Result r) { got = std::move(r); });
    REQUIRE(got);
    REQUIRE_FALSE(got->has_value());
    CHECK(got->error().code == codes::MethodNotFound);

    p.b->on_request("boom", [](const Json&) -> Result { throw RpcException(7, "non"); });
    p.a->request("boom", nullptr, [&](Result r) { got = std::move(r); });
    CHECK(got->error().code == 7);
    CHECK(got->error().message == "non");

    p.b->on_request("throw", [](const Json&) -> Result { throw std::runtime_error("x"); });
    p.a->request("throw", nullptr, [&](Result r) { got = std::move(r); });
    CHECK(got->error().code == codes::InternalError);
}

TEST_CASE("reponse asynchrone et requete oubliee", "[rpc]") {
    Pair p;
    std::optional<Responder> later;
    p.b->on_request_async("slow", [&](const Json&, Responder r) { later = r; });
    std::optional<Result> got;
    p.a->request("slow", nullptr, [&](Result r) { got = std::move(r); });
    CHECK_FALSE(got);
    (*later)(Json("fini"));
    REQUIRE(got);
    CHECK(**got == "fini");
    (*later)(Json("deux fois"));  // ignore
    CHECK(**got == "fini");

    p.b->on_request_async("forgotten", [](const Json&, Responder) {});
    p.a->request("forgotten", nullptr, [&](Result r) { got = std::move(r); });
    REQUIRE(got);
    CHECK_FALSE(got->has_value());
}

TEST_CASE("close echoue les requetes en attente", "[rpc]") {
    auto a = Peer::create([](std::string_view) { return true; });
    std::optional<Result> got;
    a->request("x", nullptr, [&](Result r) { got = std::move(r); });
    CHECK_FALSE(got);
    a->close("fin");
    REQUIRE(got);
    CHECK(got->error().code == codes::ConnectionClosed);
    a->request("y", nullptr, [&](Result r) { got = std::move(r); });
    CHECK(got->error().code == codes::ConnectionClosed);
}

TEST_CASE("JSON invalide et lot", "[rpc]") {
    std::vector<std::string> out;
    auto a = Peer::create([&](std::string_view m) {
        out.emplace_back(m);
        return true;
    });
    a->receive("{pas du json");
    REQUIRE(out.size() == 1);
    CHECK(Json::parse(out[0])["error"]["code"] == codes::ParseError);

    int n = 0;
    a->on_notification("n", [&](const Json&) { ++n; });
    a->receive(R"([{"jsonrpc":"2.0","method":"n"},{"jsonrpc":"2.0","method":"n"}])");
    CHECK(n == 2);
}

TEST_CASE("trace des messages envoyes et recus", "[rpc]") {
    Pair p;
    p.b->on_request("add", [](const Json& params) -> Result { return params[0].get<int>() + params[1].get<int>(); });
    std::vector<std::pair<bool, std::string>> seen;
    p.a->set_tap([&](bool out, std::string_view m) { seen.emplace_back(out, std::string(m)); });
    p.a->request("add", Json::array({2, 3}), [](Result) {});
    REQUIRE(seen.size() == 2);
    CHECK(seen[0].first);
    CHECK(Json::parse(seen[0].second)["method"] == "add");
    CHECK_FALSE(seen[1].first);
    CHECK(Json::parse(seen[1].second)["result"] == 5);
    p.a->set_tap({});
    p.a->notify("x", Json::object());
    CHECK(seen.size() == 2);
}

TEST_CASE("validation stricte des params", "[rpc]") {
    Pair p;
    p.b->set_strict_params(true);
    int calls = 0;
    p.b->on_request("get", [&](const Json& params) -> Result {
        ++calls;
        return params.at("x").get<int>();
    });
    std::optional<Result> got;
    p.a->request("get", Json::array({1}), [&](Result r) { got = std::move(r); });
    REQUIRE(got);
    CHECK(got->error().code == codes::InvalidParams);
    CHECK(calls == 0);

    p.a->request("get", Json{{"y", 1}}, [&](Result r) { got = std::move(r); });
    CHECK(got->error().code == codes::InvalidParams);
    p.a->request("get", Json{{"x", "texte"}}, [&](Result r) { got = std::move(r); });
    CHECK(got->error().code == codes::InvalidParams);
    p.a->request("get", Json{{"x", 4}}, [&](Result r) { got = std::move(r); });
    REQUIRE(got->has_value());
    CHECK(**got == 4);
    // Sans params : objet vide.
    p.a->request("get", nullptr, [&](Result r) { got = std::move(r); });
    CHECK(got->error().code == codes::InvalidParams);

    int notes = 0;
    p.b->on_notification("n", [&](const Json&) { ++notes; });
    p.a->notify("n", Json::array({1}));
    p.a->notify("n", Json{{"a", 1}});
    CHECK(notes == 1);
}
