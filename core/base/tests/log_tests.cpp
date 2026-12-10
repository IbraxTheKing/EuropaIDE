#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

#include "europa/base/log.hpp"

TEST_CASE("Le journal respecte le niveau minimal", "[log]") {
    std::vector<std::string> lines;
    eu::log::set_sink([&](eu::log::Level, std::string_view c, std::string_view m) {
        lines.push_back(std::string(c) + ":" + std::string(m));
    });
    eu::log::set_min_level(eu::log::Level::Warning);
    eu::log::info("test", "ignore");
    eu::log::warning("test", "garde");
    eu::log::set_min_level(eu::log::Level::Info);
    eu::log::set_sink(nullptr);
    REQUIRE(lines == std::vector<std::string>{"test:garde"});
}
