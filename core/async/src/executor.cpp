#include "europa/async/executor.hpp"

#include <atomic>

namespace eu::async {
namespace {
std::atomic<Executor*> g_ui_executor{nullptr};
}

void ManualExecutor::post(Work work) {
    std::scoped_lock lock(mutex_);
    queue_.push_back(std::move(work));
}

std::size_t ManualExecutor::run_pending() {
    std::size_t count = 0;
    while (true) {
        Work work;
        {
            std::scoped_lock lock(mutex_);
            if (queue_.empty()) break;
            work = std::move(queue_.front());
            queue_.pop_front();
        }
        work();
        ++count;
    }
    return count;
}

std::size_t ManualExecutor::pending() const {
    std::scoped_lock lock(mutex_);
    return queue_.size();
}

void set_ui_executor(Executor* executor) noexcept { g_ui_executor.store(executor); }
Executor* ui_executor() noexcept { return g_ui_executor.load(); }

}  // namespace eu::async
