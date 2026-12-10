#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include "europa/async/executor.hpp"

namespace eu::async {

// Pool de travail du Core. Les exceptions du travail poste sont journalisees,
// jamais propagees : un travail defaillant ne tue pas le pool.
class ThreadPool final : public Executor {
public:
    // 0 = nombre de coeurs - 1 (au moins 1).
    explicit ThreadPool(std::size_t threads = 0);
    ~ThreadPool() override;

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    void post(Work work) override;

    // Attend que la file soit vide et qu'aucun travail ne tourne.
    void wait_idle();

    [[nodiscard]] std::size_t size() const noexcept { return threads_.size(); }

private:
    void run();

    std::mutex mutex_;
    std::condition_variable work_cv_;
    std::condition_variable idle_cv_;
    std::deque<Work> queue_;
    std::size_t active_ = 0;
    bool stopping_ = false;
    std::vector<std::thread> threads_;
};

}  // namespace eu::async
