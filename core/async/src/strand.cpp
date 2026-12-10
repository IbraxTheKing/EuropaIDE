#include "europa/async/strand.hpp"

#include <exception>
#include <string>

#include "europa/base/log.hpp"

namespace eu::async {

Strand::Strand(Executor& target) : target_(target) {}

void Strand::post(Work work) {
    bool start = false;
    {
        std::scoped_lock lock(state_->mutex);
        state_->queue.push_back(std::move(work));
        if (!state_->running) {
            state_->running = true;
            start = true;
        }
    }
    if (start) target_.post([state = state_] { drain(state); });
}

void Strand::drain(const std::shared_ptr<State>& state) {
    while (true) {
        Work work;
        {
            std::scoped_lock lock(state->mutex);
            if (state->queue.empty()) {
                state->running = false;
                return;
            }
            work = std::move(state->queue.front());
            state->queue.pop_front();
        }
        try {
            work();
        } catch (const std::exception& e) {
            log::error("async", std::string("exception dans un strand : ") + e.what());
        } catch (...) {
            log::error("async", "exception inconnue dans un strand");
        }
    }
}

}  // namespace eu::async
