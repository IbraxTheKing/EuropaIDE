#include <catch2/catch_test_macros.hpp>

#include <string_view>

#include "europa_core.h"

TEST_CASE("L'API C expose version et ABI", "[capi]") {
    CHECK(europa_core_abi_version() == EUROPA_CORE_ABI_VERSION);
    CHECK_FALSE(std::string_view(europa_core_version()).empty());
}

TEST_CASE("Le selftest du Core reussit", "[capi]") {
    CHECK(europa_core_selftest() == 0);
}
