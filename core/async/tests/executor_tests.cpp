#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <mutex>
#include <stdexcept>
#include <vector>

#include "europa/async/executor.hpp"
#include "europa/async/strand.hpp"
#include "europa/async/thread_pool.hpp"
#include "europa/base/log.hpp"

using namespace eu::async;

TEST_CASE("ThreadPool execute tout le travail poste", "[async]") {
    ThreadPool pool(4);
    std::atomic<int> count{0};
    for (int i = 0; i < 1000; ++i) pool.post([&] { ++count; });
    pool.wait_idle();
    CHECK(count == 1000);
}

TEST_CASE("Une exception ne tue pas le pool", "[async]") {
    eu::log::set_min_level(eu::log::Level::Error);
    ThreadPool pool(1);
    std::atomic<bool> ran{false};
    pool.post([] { throw std::runtime_error("boum"); });
    pool.post([&] { ran = true; });
    pool.wait_idle();
    CHECK(ran);
    eu::log::set_min_level(eu::log::Level::Info);
}

TEST_CASE("Strand garde l'ordre et n'execute jamais en parallele", "[async]") {
    ThreadPool pool(4);
    Strand strand(pool);
    std::vector<int> seen;
    std::atomic<int> inside{0};
    std::atomic<bool> overlap{false};
    for (int i = 0; i < 500; ++i) {
        strand.post([&, i] {
            if (++inside > 1) overlap = true;
            seen.push_back(i);
            --inside;
        });
    }
    pool.wait_idle();
    REQUIRE(seen.size() == 500);
    for (int i = 0; i < 500; ++i) CHECK(seen[static_cast<std::size_t>(i)] == i);
    CHECK_FALSE(overlap);
}

TEST_CASE("ManualExecutor n'execute qu'a la demande", "[async]") {
    ManualExecutor ui;
    int n = 0;
    ui.post([&] { ++n; ui.post([&] { ++n; }); });
    CHECK(n == 0);
    CHECK(ui.run_pending() == 2);
    CHECK(n == 2);
}
