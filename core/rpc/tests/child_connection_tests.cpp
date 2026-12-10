#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>

#include "europa/rpc/child_connection.hpp"

using eu::Json;
using namespace eu::rpc;

namespace {
eu::process::Spec server() { return {EUROPA_TEST_SERVER, {}, {}, {}}; }

struct Latch {
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    void set() {
        std::lock_guard l(m);
        done = true;
        cv.notify_all();
    }
    bool wait() {
        std::unique_lock l(m);
        return cv.wait_for(l, std::chrono::seconds(10), [&] { return done; });
    }
};
}  // namespace

TEST_CASE("dialogue avec un processus enfant", "[rpc]") {
    auto conn = ChildConnection::spawn(server());
    REQUIRE(conn);
    auto& c = **conn;
    c.peer().on_request("double", [](const Json& p) -> Result { return p.get<int>() * 2; });
    Latch pong;
    Json pong_params;
    c.peer().on_notification("pong", [&](const Json& p) {
        pong_params = p;
        pong.set();
    });
    std::mutex lines_m;
    std::vector<std::string> lines;
    Latch exited;
    std::atomic<int> code{-1};
    c.start({[&](std::string_view l) {
                 std::lock_guard g(lines_m);
                 lines.emplace_back(l);
             },
             [&](int x) {
                 code = x;
                 exited.set();
             }});

    auto echo = c.peer().call("echo", Json{{"texte", "éà"}});
    REQUIRE(echo);
    CHECK((*echo)["texte"] == "éà");

    auto fail = c.peer().call("fail", nullptr);
    REQUIRE_FALSE(fail);
    CHECK(fail.error().code == 42);

    // Le serveur rappelle le client pendant la requete.
    auto ask = c.peer().call("ask", 21);
    REQUIRE(ask);
    CHECK(*ask == 42);

    c.peer().notify("ping", Json{{"n", 1}});
    REQUIRE(pong.wait());
    CHECK(pong_params["n"] == 1);

    c.peer().notify("log", Json{{"text", "journal"}});
    c.peer().notify("exit", Json{{"code", 5}});
    REQUIRE(exited.wait());
    CHECK(code == 5);
    // Apres la fin, les appels echouent sans bloquer.
    auto after = c.peer().call("echo", 1, std::chrono::seconds(2));
    CHECK_FALSE(after);
    conn->reset();  // attend aussi le thread de stderr
    CHECK(std::find(lines.begin(), lines.end(), "journal") != lines.end());
}

TEST_CASE("stop arrete un serveur qui tourne", "[rpc]") {
    auto conn = ChildConnection::spawn(server());
    REQUIRE(conn);
    Latch exited;
    (*conn)->start({nullptr, [&](int) { exited.set(); }});
    (*conn)->stop(std::chrono::milliseconds(2000));
    CHECK(exited.wait());
}
