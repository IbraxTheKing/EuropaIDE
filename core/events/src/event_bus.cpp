#include "europa/events/event_bus.hpp"

#include <algorithm>
#include <atomic>
#include <exception>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "europa/async/strand.hpp"
#include "europa/base/log.hpp"

namespace eu::events {
namespace detail {

struct Entry {
    std::uint64_t id = 0;
    std::string name;  // pour les journaux
    Delivery delivery = Delivery::Async;
    std::atomic<bool> active{true};
    std::function<void(const void*)> typed;
    std::function<void(const Json&)> named;
    std::unique_ptr<async::Strand> strand;  // ordre garanti par abonne
};

struct BusState {
    mutable std::mutex mutex;
    std::uint64_t next_id = 1;
    std::unordered_map<std::type_index, std::vector<std::shared_ptr<Entry>>> typed;
    std::map<std::string, std::vector<std::shared_ptr<Entry>>, std::less<>> named;
    async::InlineExecutor inline_executor;
    async::Executor* worker = nullptr;
    async::Executor* ui = nullptr;

    async::Executor& executor_for(Delivery d) {
        if (d == Delivery::UiThread) {
            if (ui) return *ui;
            if (auto* global = async::ui_executor()) return *global;
            return inline_executor;
        }
        return worker ? *worker : inline_executor;
    }

    void remove(std::uint64_t id) {
        std::scoped_lock lock(mutex);
        auto erase_from = [id](auto& map) {
            for (auto it = map.begin(); it != map.end(); ++it) {
                auto& vec = it->second;
                auto found = std::find_if(vec.begin(), vec.end(), [id](const auto& e) { return e->id == id; });
                if (found != vec.end()) {
                    (*found)->active = false;
                    vec.erase(found);
                    if (vec.empty()) map.erase(it);
                    return true;
                }
            }
            return false;
        };
        if (!erase_from(typed)) erase_from(named);
    }
};

}  // namespace detail

namespace {

template <class Call>
void invoke_guarded(const detail::Entry& entry, Call&& call) {
    if (!entry.active.load()) return;
    try {
        call();
    } catch (const std::exception& e) {
        log::error("events", "gestionnaire de '" + entry.name + "' : " + e.what());
    } catch (...) {
        log::error("events", "gestionnaire de '" + entry.name + "' : exception inconnue");
    }
}

template <class Call>
void deliver(const std::shared_ptr<detail::Entry>& entry, Call call) {
    if (entry->delivery == Delivery::Sync) {
        invoke_guarded(*entry, call);
        return;
    }
    entry->strand->post([entry, call = std::move(call)] { invoke_guarded(*entry, call); });
}

}  // namespace

Subscription& Subscription::operator=(Subscription&& other) noexcept {
    if (this != &other) {
        reset();
        state_ = std::move(other.state_);
        id_ = std::exchange(other.id_, 0);
    }
    return *this;
}

void Subscription::reset() {
    if (id_ == 0) return;
    if (auto state = state_.lock()) state->remove(id_);
    state_.reset();
    id_ = 0;
}

EventBus::EventBus(async::Executor* worker, async::Executor* ui) : state_(std::make_shared<detail::BusState>()) {
    state_->worker = worker;
    state_->ui = ui;
}

EventBus::~EventBus() = default;

Subscription EventBus::add_typed(std::type_index type, std::string_view name, std::function<void(const void*)> fn,
                                 Delivery delivery) {
    auto entry = std::make_shared<detail::Entry>();
    entry->name = std::string(name);
    entry->delivery = delivery;
    entry->typed = std::move(fn);
    entry->strand = std::make_unique<async::Strand>(state_->executor_for(delivery));
    std::scoped_lock lock(state_->mutex);
    entry->id = state_->next_id++;
    state_->typed[type].push_back(entry);
    return Subscription(state_, entry->id);
}

Subscription EventBus::subscribe(std::string_view name, std::function<void(const Json&)> handler, Delivery delivery) {
    auto entry = std::make_shared<detail::Entry>();
    entry->name = std::string(name);
    entry->delivery = delivery;
    entry->named = std::move(handler);
    entry->strand = std::make_unique<async::Strand>(state_->executor_for(delivery));
    std::scoped_lock lock(state_->mutex);
    entry->id = state_->next_id++;
    state_->named[entry->name].push_back(entry);
    return Subscription(state_, entry->id);
}

void EventBus::publish_typed(std::type_index type, std::shared_ptr<const void> event) {
    std::vector<std::shared_ptr<detail::Entry>> targets;
    {
        std::scoped_lock lock(state_->mutex);
        if (auto it = state_->typed.find(type); it != state_->typed.end()) targets = it->second;
    }
    for (const auto& entry : targets) {
        deliver(entry, [entry_raw = entry.get(), event] { entry_raw->typed(event.get()); });
    }
}

void EventBus::publish(std::string_view name, Json payload) {
    std::vector<std::shared_ptr<detail::Entry>> targets;
    {
        std::scoped_lock lock(state_->mutex);
        if (auto it = state_->named.find(name); it != state_->named.end()) targets = it->second;
    }
    if (targets.empty()) return;
    auto shared = std::make_shared<const Json>(std::move(payload));
    for (const auto& entry : targets) {
        deliver(entry, [entry_raw = entry.get(), shared] { entry_raw->named(*shared); });
    }
}

bool EventBus::has_named_subscribers(std::string_view name) const {
    std::scoped_lock lock(state_->mutex);
    return state_->named.find(name) != state_->named.end();
}

}  // namespace eu::events
