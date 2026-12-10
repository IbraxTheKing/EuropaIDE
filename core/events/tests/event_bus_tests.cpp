#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "europa/async/thread_pool.hpp"
#include "europa/base/log.hpp"
#include "europa/events/event_bus.hpp"

using namespace eu;
using namespace eu::events;

namespace {

struct DocumentSaved {
    static constexpr std::string_view kName = "workspace.documentSaved";
    int id = 0;
    std::string uri;
};

void to_json(Json& j, const DocumentSaved& e) { j = Json{{"id", e.id}, {"uri", e.uri}}; }

struct Ping {
    static constexpr std::string_view kName = "test.ping";
    int n = 0;
};

}  // namespace

TEST_CASE("Un abonne type recoit l'evenement", "[events]") {
    EventBus bus;  // sans executeur : livraison immediate
    int received = 0;
    auto sub = bus.subscribe<Ping>([&](const Ping& p) { received = p.n; });
    bus.publish(Ping{7});
    CHECK(received == 7);
}

TEST_CASE("La destruction de l'abonnement coupe la livraison", "[events]") {
    EventBus bus;
    int count = 0;
    {
        auto sub = bus.subscribe<Ping>([&](const Ping&) { ++count; });
        bus.publish(Ping{});
    }
    bus.publish(Ping{});
    CHECK(count == 1);
}

TEST_CASE("Un evenement JSON atteint aussi les abonnes dynamiques", "[events]") {
    EventBus bus;
    Json seen;
    auto sub = bus.subscribe("workspace.documentSaved", [&](const Json& j) { seen = j; });
    bus.publish(DocumentSaved{3, "file:///a.txt"});
    CHECK(seen["id"] == 3);
    CHECK(seen["uri"] == "file:///a.txt");
}

TEST_CASE("Une exception d'un gestionnaire n'atteint pas l'editeur", "[events]") {
    log::set_min_level(log::Level::Error);
    log::set_sink([](log::Level, std::string_view, std::string_view) {});
    EventBus bus;
    int after = 0;
    auto bad = bus.subscribe<Ping>([](const Ping&) { throw std::runtime_error("boum"); }, Delivery::Sync);
    auto good = bus.subscribe<Ping>([&](const Ping&) { ++after; }, Delivery::Sync);
    CHECK_NOTHROW(bus.publish(Ping{}));
    CHECK(after == 1);
    log::set_min_level(log::Level::Info);
}

TEST_CASE("Delivery::Async garde l'ordre de publication par abonne", "[events]") {
    async::ThreadPool pool(4);
    EventBus bus(&pool);
    std::vector<int> seen;
    auto sub = bus.subscribe<Ping>([&](const Ping& p) { seen.push_back(p.n); });
    for (int i = 0; i < 1000; ++i) bus.publish(Ping{i});
    pool.wait_idle();
    REQUIRE(seen.size() == 1000);
    for (int i = 0; i < 1000; ++i) CHECK(seen[static_cast<std::size_t>(i)] == i);
}

TEST_CASE("Delivery::UiThread passe par l'executeur UI", "[events]") {
    async::ManualExecutor ui;
    EventBus bus(nullptr, &ui);
    int n = 0;
    auto sub = bus.subscribe<Ping>([&](const Ping&) { ++n; }, Delivery::UiThread);
    bus.publish(Ping{});
    CHECK(n == 0);
    ui.run_pending();
    CHECK(n == 1);
}

TEST_CASE("Un abonnement peut survivre au bus", "[events]") {
    Subscription sub;
    {
        EventBus bus;
        sub = bus.subscribe<Ping>([](const Ping&) {});
        CHECK(sub.active());
    }
    CHECK_FALSE(sub.active());
    sub.reset();  // ne doit pas planter
}
