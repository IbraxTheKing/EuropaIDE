#include "europa/base/log.hpp"

#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>

namespace eu::log {
namespace {

std::mutex& sink_mutex() {
    static std::mutex m;
    return m;
}

Sink& current_sink() {
    static Sink sink = [](Level level, std::string_view component, std::string_view message) {
        std::fprintf(stderr, "[%.*s] %.*s: %.*s\n",
                     static_cast<int>(to_string(level).size()), to_string(level).data(),
                     static_cast<int>(component.size()), component.data(),
                     static_cast<int>(message.size()), message.data());
    };
    return sink;
}

std::atomic<Level> g_min_level{Level::Info};

}  // namespace

std::string_view to_string(Level level) noexcept {
    switch (level) {
        case Level::Trace: return "trace";
        case Level::Debug: return "debug";
        case Level::Info: return "info";
        case Level::Warning: return "warning";
        case Level::Error: return "error";
    }
    return "?";
}

void set_sink(Sink sink) {
    std::scoped_lock lock(sink_mutex());
    current_sink() = std::move(sink);
}

void set_min_level(Level level) noexcept { g_min_level.store(level, std::memory_order_relaxed); }

void write(Level level, std::string_view component, std::string_view message) {
    if (level < g_min_level.load(std::memory_order_relaxed)) return;
    std::scoped_lock lock(sink_mutex());
    if (current_sink()) current_sink()(level, component, message);
}

}  // namespace eu::log
