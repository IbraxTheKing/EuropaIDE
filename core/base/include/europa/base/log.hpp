#pragma once

#include <functional>
#include <string_view>

namespace eu::log {

enum class Level { Trace, Debug, Info, Warning, Error };

[[nodiscard]] std::string_view to_string(Level level) noexcept;

// Destination des messages. Par defaut : stderr. Appelee sous verrou,
// donc jamais en parallele avec elle-meme.
using Sink = std::function<void(Level, std::string_view component, std::string_view message)>;

void set_sink(Sink sink);
void set_min_level(Level level) noexcept;

void write(Level level, std::string_view component, std::string_view message);

inline void info(std::string_view c, std::string_view m) { write(Level::Info, c, m); }
inline void warning(std::string_view c, std::string_view m) { write(Level::Warning, c, m); }
inline void error(std::string_view c, std::string_view m) { write(Level::Error, c, m); }

}  // namespace eu::log
