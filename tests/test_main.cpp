#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <string_view>

TEST_CASE("version macro is defined") {
    constexpr std::string_view ver = NULLEX_VERSION;
    CHECK(!ver.empty());
}
