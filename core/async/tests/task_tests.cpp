#include <catch2/catch_test_macros.hpp>

#include <stdexcept>
#include <string>
#include <thread>

#include "europa/async/task.hpp"
#include "europa/async/thread_pool.hpp"

using namespace eu::async;

namespace {

Task<int> answer() { co_return 42; }

Task<int> add_one() {
    const int a = co_await answer();
    co_return a + 1;
}

Task<void> fails() {
    throw std::runtime_error("echec");
    co_return;
}

Task<std::thread::id> hop(Executor& ex) {
    co_await schedule_on(ex);
    co_return std::this_thread::get_id();
}

Task<int> deep(int n) {
    if (n == 0) co_return 0;
    co_return 1 + co_await deep(n - 1);
}

}  // namespace

TEST_CASE("Task enchaine les co_await", "[task]") {
    CHECK(sync_wait(add_one()) == 43);
}

TEST_CASE("Task propage les exceptions", "[task]") {
    CHECK_THROWS_AS(sync_wait(fails()), std::runtime_error);
}

TEST_CASE("schedule_on change de thread", "[task]") {
    ThreadPool pool(2);
    CHECK(sync_wait(hop(pool)) != std::this_thread::get_id());
}

TEST_CASE("Une chaine profonde de co_await se termine", "[task]") {
    CHECK(sync_wait(deep(10000)) == 10000);
}
