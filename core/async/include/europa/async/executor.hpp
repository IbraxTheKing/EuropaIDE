#pragma once

#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>

namespace eu::async {

using Work = std::function<void()>;

// Ou s'execute du travail : pool de threads, thread UI, file manuelle (tests).
class Executor {
public:
    virtual ~Executor() = default;
    virtual void post(Work work) = 0;
};

// Execute le travail immediatement, dans le thread appelant.
class InlineExecutor final : public Executor {
public:
    void post(Work work) override { work(); }
};

// File de travail videe a la main. Sert de "thread UI" dans les tests et
// sera branchee sur le Dispatcher de NativeUI par le shell.
class ManualExecutor final : public Executor {
public:
    void post(Work work) override;
    // Execute tout ce qui est en attente, y compris ce qui est poste pendant.
    std::size_t run_pending();
    [[nodiscard]] std::size_t pending() const;

private:
    mutable std::mutex mutex_;
    std::deque<Work> queue_;
};

// Executeur du thread UI, installe une fois au demarrage par le shell.
void set_ui_executor(Executor* executor) noexcept;
[[nodiscard]] Executor* ui_executor() noexcept;

}  // namespace eu::async
