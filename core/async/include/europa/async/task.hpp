#pragma once

#include <condition_variable>
#include <coroutine>
#include <exception>
#include <mutex>
#include <optional>
#include <type_traits>
#include <utility>

#include "europa/async/executor.hpp"

namespace eu::async {

template <class T = void>
class Task;

namespace detail {

struct PromiseBase {
    std::coroutine_handle<> continuation = std::noop_coroutine();
    std::exception_ptr exception;

    std::suspend_always initial_suspend() noexcept { return {}; }

    struct FinalAwaiter {
        bool await_ready() noexcept { return false; }
        template <class P>
        std::coroutine_handle<> await_suspend(std::coroutine_handle<P> h) noexcept {
            return h.promise().continuation;  // transfert symetrique vers l'appelant
        }
        void await_resume() noexcept {}
    };
    FinalAwaiter final_suspend() noexcept { return {}; }

    void unhandled_exception() noexcept { exception = std::current_exception(); }
};

template <class T>
struct Promise : PromiseBase {
    std::optional<T> value;
    Task<T> get_return_object() noexcept;
    template <class U>
    void return_value(U&& v) { value.emplace(std::forward<U>(v)); }
    T result() {
        if (exception) std::rethrow_exception(exception);
        return std::move(*value);
    }
};

template <>
struct Promise<void> : PromiseBase {
    Task<void> get_return_object() noexcept;
    void return_void() noexcept {}
    void result() {
        if (exception) std::rethrow_exception(exception);
    }
};

}  // namespace detail

// Coroutine paresseuse : demarre au premier co_await. Une seule attente.
template <class T>
class [[nodiscard]] Task {
public:
    using promise_type = detail::Promise<T>;
    using handle_type = std::coroutine_handle<promise_type>;

    explicit Task(handle_type h) noexcept : handle_(h) {}
    Task(Task&& other) noexcept : handle_(std::exchange(other.handle_, {})) {}
    Task& operator=(Task&& other) noexcept {
        if (this != &other) {
            if (handle_) handle_.destroy();
            handle_ = std::exchange(other.handle_, {});
        }
        return *this;
    }
    Task(const Task&) = delete;
    Task& operator=(const Task&) = delete;
    ~Task() {
        if (handle_) handle_.destroy();
    }

    bool await_ready() const noexcept { return !handle_ || handle_.done(); }
    std::coroutine_handle<> await_suspend(std::coroutine_handle<> caller) noexcept {
        handle_.promise().continuation = caller;
        return handle_;
    }
    T await_resume() { return handle_.promise().result(); }

private:
    handle_type handle_;
};

namespace detail {

template <class T>
Task<T> Promise<T>::get_return_object() noexcept {
    return Task<T>{std::coroutine_handle<Promise<T>>::from_promise(*this)};
}
inline Task<void> Promise<void>::get_return_object() noexcept {
    return Task<void>{std::coroutine_handle<Promise<void>>::from_promise(*this)};
}

struct SyncState {
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    std::exception_ptr exception;
};

struct Detached {
    struct promise_type {
        Detached get_return_object() noexcept { return {}; }
        std::suspend_never initial_suspend() noexcept { return {}; }
        std::suspend_never final_suspend() noexcept { return {}; }
        void return_void() noexcept {}
        void unhandled_exception() noexcept { std::terminate(); }
    };
};

template <class T, class Out>
Detached drive(Task<T>& task, SyncState& state, Out& out) {
    try {
        if constexpr (std::is_void_v<T>) {
            co_await task;
        } else {
            out.emplace(co_await task);
        }
    } catch (...) {
        state.exception = std::current_exception();
    }
    // Notifier sous verrou : l'attente ne peut pas detruire state avant.
    std::scoped_lock lock(state.mutex);
    state.done = true;
    state.cv.notify_all();
}

}  // namespace detail

// Bloque le thread appelant jusqu'a la fin de la tache. Jamais sur le thread UI.
template <class T>
T sync_wait(Task<T> task) {
    detail::SyncState state;
    if constexpr (std::is_void_v<T>) {
        int unused = 0;
        detail::drive(task, state, unused);
        std::unique_lock lock(state.mutex);
        state.cv.wait(lock, [&] { return state.done; });
        if (state.exception) std::rethrow_exception(state.exception);
    } else {
        std::optional<T> out;
        detail::drive(task, state, out);
        std::unique_lock lock(state.mutex);
        state.cv.wait(lock, [&] { return state.done; });
        if (state.exception) std::rethrow_exception(state.exception);
        return std::move(*out);
    }
}

// co_await schedule_on(executor) : la suite de la coroutine tourne sur executor.
inline auto schedule_on(Executor& executor) {
    struct Awaiter {
        Executor& executor;
        bool await_ready() const noexcept { return false; }
        void await_suspend(std::coroutine_handle<> h) { executor.post([h] { h.resume(); }); }
        void await_resume() const noexcept {}
    };
    return Awaiter{executor};
}

}  // namespace eu::async
