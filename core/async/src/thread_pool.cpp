#include "europa/async/thread_pool.hpp"

#include <algorithm>
#include <exception>

#include "europa/base/log.hpp"

namespace eu::async {

ThreadPool::ThreadPool(std::size_t threads) {
    if (threads == 0) {
        const auto hw = std::thread::hardware_concurrency();
        threads = hw > 1 ? hw - 1 : 1;
    }
    threads_.reserve(threads);
    for (std::size_t i = 0; i < threads; ++i) threads_.emplace_back([this] { run(); });
}

ThreadPool::~ThreadPool() {
    {
        std::scoped_lock lock(mutex_);
        stopping_ = true;
    }
    work_cv_.notify_all();
    for (auto& t : threads_) t.join();
}

void ThreadPool::post(Work work) {
    {
        std::scoped_lock lock(mutex_);
        queue_.push_back(std::move(work));
    }
    work_cv_.notify_one();
}

void ThreadPool::wait_idle() {
    std::unique_lock lock(mutex_);
    idle_cv_.wait(lock, [this] { return queue_.empty() && active_ == 0; });
}

void ThreadPool::run() {
    while (true) {
        Work work;
        {
            std::unique_lock lock(mutex_);
            work_cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            // A l'arret, on termine d'abord le travail deja poste.
            if (queue_.empty()) return;
            work = std::move(queue_.front());
            queue_.pop_front();
            ++active_;
        }
        try {
            work();
        } catch (const std::exception& e) {
            log::error("async", std::string("exception dans le pool : ") + e.what());
        } catch (...) {
            log::error("async", "exception inconnue dans le pool");
        }
        {
            std::scoped_lock lock(mutex_);
            --active_;
            if (queue_.empty() && active_ == 0) idle_cv_.notify_all();
        }
    }
}

}  // namespace eu::async
