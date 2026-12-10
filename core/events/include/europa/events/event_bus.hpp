#pragma once

#include <concepts>
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>
#include <type_traits>
#include <typeindex>
#include <utility>

#include "europa/async/executor.hpp"
#include "europa/base/json.hpp"

namespace eu::events {

// Un evenement : type copiable avec un nom stable, utilise pour l'IPC.
template <class E>
concept Event = std::is_copy_constructible_v<E> && requires {
    { E::kName } -> std::convertible_to<std::string_view>;
};

// Evenement qui sait aussi se convertir en JSON (to_json trouve par ADL).
// Il est alors republie sous son nom pour les abonnes dynamiques (Mods, IPC).
template <class E>
concept JsonEvent = Event<E> && requires(Json& j, const E& e) { to_json(j, e); };

enum class Delivery {
    Sync,      // dans le thread qui publie ; gestionnaire tres court, reserve au Core
    Async,     // sur l'executeur de travail, dans l'ordre de publication
    UiThread,  // sur l'executeur UI, dans l'ordre de publication
};

namespace detail {
struct BusState;
}

// Se desabonne a la destruction. Survit sans danger au bus.
class [[nodiscard]] Subscription {
public:
    Subscription() = default;
    Subscription(std::weak_ptr<detail::BusState> state, std::uint64_t id) noexcept
        : state_(std::move(state)), id_(id) {}
    Subscription(Subscription&& other) noexcept
        : state_(std::move(other.state_)), id_(std::exchange(other.id_, 0)) {}
    Subscription& operator=(Subscription&& other) noexcept;
    Subscription(const Subscription&) = delete;
    Subscription& operator=(const Subscription&) = delete;
    ~Subscription() { reset(); }

    void reset();
    [[nodiscard]] bool active() const noexcept { return id_ != 0 && !state_.expired(); }

private:
    std::weak_ptr<detail::BusState> state_;
    std::uint64_t id_ = 0;
};

class EventBus {
public:
    // worker : executeur de Delivery::Async (nullptr = execution immediate).
    // ui     : executeur de Delivery::UiThread (nullptr = async::ui_executor()).
    explicit EventBus(async::Executor* worker = nullptr, async::Executor* ui = nullptr);
    ~EventBus();

    EventBus(const EventBus&) = delete;
    EventBus& operator=(const EventBus&) = delete;

    // API typee, pour le Core
    template <Event E, std::invocable<const E&> F>
    Subscription subscribe(F&& handler, Delivery delivery = Delivery::Async) {
        return add_typed(std::type_index(typeid(E)), std::string_view(E::kName),
                         [fn = std::forward<F>(handler)](const void* p) { fn(*static_cast<const E*>(p)); },
                         delivery);
    }

    template <Event E>
    void publish(E event) {
        auto shared = std::make_shared<const E>(std::move(event));
        publish_typed(std::type_index(typeid(E)), std::shared_ptr<const void>(shared, shared.get()));
        if constexpr (JsonEvent<E>) {
            if (has_named_subscribers(E::kName)) {
                Json payload;
                to_json(payload, *shared);
                publish(E::kName, std::move(payload));
            }
        }
    }

    // API dynamique, pour les Mods et l'IPC
    Subscription subscribe(std::string_view name, std::function<void(const Json&)> handler,
                           Delivery delivery = Delivery::Async);
    void publish(std::string_view name, Json payload);

private:
    Subscription add_typed(std::type_index type, std::string_view name, std::function<void(const void*)> fn,
                           Delivery delivery);
    void publish_typed(std::type_index type, std::shared_ptr<const void> event);
    [[nodiscard]] bool has_named_subscribers(std::string_view name) const;

    std::shared_ptr<detail::BusState> state_;
};

}  // namespace eu::events
