#pragma once

#include <deque>
#include <memory>
#include <mutex>

#include "europa/async/executor.hpp"

namespace eu::async {

// Serialise le travail sur un executeur : jamais deux taches en parallele,
// toujours dans l'ordre de post(). Sert a garantir l'ordre des evenements
// recus par un abonne.
class Strand final : public Executor {
public:
    explicit Strand(Executor& target);
    void post(Work work) override;

private:
    struct State {
        std::mutex mutex;
        std::deque<Work> queue;
        bool running = false;
    };
    static void drain(const std::shared_ptr<State>& state);

    Executor& target_;
    std::shared_ptr<State> state_ = std::make_shared<State>();
};

}  // namespace eu::async
