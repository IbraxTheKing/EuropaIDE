#include <catch2/catch_test_macros.hpp>

#include "europa/base/version.hpp"

using eu::Version;

namespace {
Version v(std::string_view s) { return Version::parse(s).value(); }
}  // namespace

TEST_CASE("Version::parse lit les trois composantes", "[version]") {
    const auto ver = v("1.12.3-beta.2+sha.5114f85");
    CHECK(ver.major == 1);
    CHECK(ver.minor == 12);
    CHECK(ver.patch == 3);
    CHECK(ver.prerelease == "beta.2");
    CHECK(ver.build == "sha.5114f85");
    CHECK(ver.to_string() == "1.12.3-beta.2+sha.5114f85");
}

TEST_CASE("Version::parse refuse les formes invalides", "[version]") {
    for (auto bad : {"", "1", "1.2", "1.2.3.4", "01.2.3", "1.2.x", "1.2.3-", "1.2.3-01", "1.2.3+", "-1.2.3"}) {
        INFO(bad);
        CHECK_FALSE(Version::parse(bad).has_value());
    }
}

TEST_CASE("Ordre semver 2.0.0", "[version]") {
    // Exemple de la regle 11 de semver.org
    const char* ordered[] = {"1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.beta", "1.0.0-beta",
                             "1.0.0-beta.2", "1.0.0-beta.11", "1.0.0-rc.1", "1.0.0", "1.0.1", "1.1.0", "2.0.0"};
    for (std::size_t i = 0; i + 1 < std::size(ordered); ++i) {
        INFO(ordered[i] << " < " << ordered[i + 1]);
        CHECK(v(ordered[i]) < v(ordered[i + 1]));
    }
    CHECK(v("1.0.0+a") == v("1.0.0+b"));
}
