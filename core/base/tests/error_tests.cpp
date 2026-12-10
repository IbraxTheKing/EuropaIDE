#include <catch2/catch_test_macros.hpp>

#include "europa/base/error.hpp"

namespace {
eu::Expected<int> half(int n) {
    if (n % 2 != 0) return eu::make_error(eu::ErrorCode::InvalidArgument, "nombre impair");
    return n / 2;
}
}  // namespace

TEST_CASE("Expected porte une valeur ou une erreur", "[error]") {
    REQUIRE(half(4).value() == 2);
    const auto r = half(3);
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code() == eu::ErrorCode::InvalidArgument);
    CHECK(r.error().describe() == "invalid_argument: nombre impair");
}

TEST_CASE("describe sans message renvoie le code seul", "[error]") {
    CHECK(eu::Error(eu::ErrorCode::NotFound).describe() == "not_found");
}
