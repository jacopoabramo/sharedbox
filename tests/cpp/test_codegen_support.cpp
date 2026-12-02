// sharedbox/codegen.h: the boolean C++ code writes in a generated struct and the C check of bool bytes.
#include <doctest/doctest.h>

#include <cstdint>
#include <type_traits>

#include <sharedbox/codegen.h>

static_assert(std::is_trivially_copyable_v<sharedbox::boolean>);
static_assert(std::is_same_v<sbx_bool, sharedbox::boolean>);

TEST_CASE("a boolean stores true as the byte 1") {
    sharedbox::boolean b = true;
    CHECK(b.byte == 1);
    b = false;
    CHECK(b.byte == 0);
}

TEST_CASE("a boolean holding the byte 2 converts to true") {
    sharedbox::boolean b = false;
    b.byte = 2;
    CHECK(static_cast<bool>(b));
}

TEST_CASE("sbx_bools_valid accepts only the bytes 0 and 1") {
    const std::uint8_t valid[] = {0, 1, 1};
    const std::uint8_t invalid[] = {0, 2};
    CHECK(sbx_bools_valid(valid, sizeof valid) == 1);
    CHECK(sbx_bools_valid(invalid, sizeof invalid) == 0);
}
