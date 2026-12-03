// The set and dict helpers of bounded.hpp: canonical elements, refusals, order after an erase.
#include <doctest/doctest.h>
#include <sharedbox/sharedbox.hpp>

#include "table_builder.hpp"
#include "unique.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <vector>

using namespace sharedbox;

namespace {

template <class T> std::span<const std::byte> bytes_of(const T &value) {
    return std::as_bytes(std::span(&value, 1));
}

template <class T> T value_of(result<T> r) {
    REQUIRE(r);
    return *r;
}

template <class T> T at(const std::vector<std::byte> &bytes, std::size_t offset) {
    T value;
    std::memcpy(&value, bytes.data() + offset, sizeof value);
    return value;
}

// A box of one set or dict field described by t, and a zeroed copy of that field to change.
struct collection_box {
    std::string name;
    handle box;
    type_view type;
    std::vector<std::byte> field;

    collection_box(const char *tag, std::uint8_t kind, const table_builder &t, std::uint32_t size)
        : name(unique(tag)) {
        const field_spec spec[1] = {{0, 0, kind}};
        auto created = handle::create(name, spec, size, 1, 4, {}, t.span());
        REQUIRE(created);
        box = std::move(*created);
        type = box.field_type(0);
        REQUIRE(type.size() == size);
        field.assign(size, std::byte{0});
    }
    ~collection_box() { static_cast<void>(unlink(name)); }
    std::uint32_t length() const { return at<std::uint32_t>(field, 0); }
};

// set[element] of capacity 2 or 4, its element of the given kind and size, the slots aligned to 4 or 8.
table_builder set_of(std::uint8_t kind, std::uint32_t size, std::uint32_t capacity) {
    table_builder t;
    const std::uint32_t slots = size >= 8 ? 8 : 4;
    t.head(kind_set, 1, static_cast<std::uint32_t>(detail::round_up(slots + capacity * size, slots)));
    t.put(capacity);
    t.entry(slots, kind, size);
    t.pad();
    return t;
}

} // namespace

TEST_CASE("a set adds an element once and refuses one past its capacity") {
    collection_box c("bounded-int8", kind_set, set_of(kind_int8, 1, 2), 8);
    const std::int8_t three = 3, four = 4, five = 5;
    CHECK(value_of(set_add(c.field, c.type, bytes_of(three))));
    CHECK_FALSE(value_of(set_add(c.field, c.type, bytes_of(three))));
    CHECK(value_of(set_add(c.field, c.type, bytes_of(four))));
    CHECK(c.length() == 2);
    const auto full = set_add(c.field, c.type, bytes_of(five));
    REQUIRE_FALSE(full);
    CHECK(full.error().code == status::range);
    CHECK(value_of(set_contains(c.field, c.type, bytes_of(four))));
    CHECK(value_of(set_erase(c.field, c.type, bytes_of(three))));
    CHECK_FALSE(value_of(set_erase(c.field, c.type, bytes_of(three))));
    CHECK_FALSE(value_of(set_contains(c.field, c.type, bytes_of(three))));
    CHECK((c.length() == 1 && at<std::int8_t>(c.field, 4) == 4 && at<std::int8_t>(c.field, 5) == 0));
}

TEST_CASE("a set of floats stores -0.0 as 0.0 and refuses a nan") {
    collection_box c("bounded-float", kind_set, set_of(kind_float, 8, 4), 40);
    const double negative_zero = -0.0, zero = 0.0, nan = std::numeric_limits<double>::quiet_NaN();
    CHECK(value_of(set_add(c.field, c.type, bytes_of(negative_zero))));
    CHECK_FALSE(value_of(set_add(c.field, c.type, bytes_of(zero))));
    CHECK(at<std::uint64_t>(c.field, 8) == 0);
    const auto refused = set_add(c.field, c.type, bytes_of(nan));
    REQUIRE_FALSE(refused);
    CHECK(refused.error().code == status::range);
    CHECK(c.length() == 1);
}

TEST_CASE("a set stores a record element with zero padding") {
    // set[record {a: int8, b: float}] of capacity 2: b at 0, a at 8, then 7 bytes of padding.
    table_builder t;
    t.head(kind_set, 1, 40);
    t.put(std::uint32_t{2});
    const std::size_t entry = t.bytes.size();
    t.entry(8, kind_record, 0);
    t.pad();
    const auto record = static_cast<std::uint32_t>(t.bytes.size());
    t.head(kind_record, 2, 16);
    t.entry(8, kind_int8, 1);
    t.entry(0, kind_float, 8);
    t.name("a");
    t.name("b");
    t.pad();
    t.patch(entry + 4, entry_of(kind_record, record));
    collection_box c("bounded-record", kind_set, t, 40);

    std::byte element[16];
    std::memset(element, 0xab, sizeof element);
    const double b = 1.5;
    std::memcpy(element, &b, sizeof b);
    element[8] = std::byte{7};
    CHECK(value_of(set_add(c.field, c.type, element)));
    for (std::size_t i = 8 + 9; i < 8 + 16; ++i)
        CHECK(c.field[i] == std::byte{0});
    std::memset(element + 9, 0x5c, 7);
    CHECK_FALSE(value_of(set_add(c.field, c.type, element)));
    CHECK(value_of(set_contains(c.field, c.type, element)));
}

TEST_CASE("a dict replaces the value of an equal key and keeps insertion order on erase") {
    // dict[int8, int] of capacity 3: the key at 0, the value at 8, slots of 16 from 8.
    table_builder t;
    t.head(kind_dict, 2, 56);
    t.put(std::uint32_t{3});
    t.entry(0, kind_int8, 1);
    t.entry(8, kind_int, 8);
    t.pad();
    collection_box c("bounded-dict", kind_dict, t, 56);

    for (std::int8_t key = 1; key <= 3; ++key) {
        const std::int64_t value = key * 10;
        REQUIRE(dict_put(c.field, c.type, bytes_of(key), bytes_of(value)));
    }
    const std::int8_t one = 1, two = 2, four = 4;
    const std::int64_t replaced = 22, forty = 40;
    REQUIRE(dict_put(c.field, c.type, bytes_of(two), bytes_of(replaced)));
    CHECK(c.length() == 3);
    const auto found = dict_find(c.field, c.type, bytes_of(two));
    REQUIRE(found);
    REQUIRE(found->has_value());
    CHECK(**found == 1);
    CHECK(at<std::int64_t>(c.field, 8 + 16 + 8) == 22);
    const auto full = dict_put(c.field, c.type, bytes_of(four), bytes_of(forty));
    REQUIRE_FALSE(full);
    CHECK(full.error().code == status::range);

    CHECK(value_of(dict_erase(c.field, c.type, bytes_of(one))));
    CHECK_FALSE(value_of(dict_erase(c.field, c.type, bytes_of(one))));
    CHECK(c.length() == 2);
    CHECK((at<std::int8_t>(c.field, 8) == 2 && at<std::int64_t>(c.field, 16) == 22));
    CHECK((at<std::int8_t>(c.field, 24) == 3 && at<std::int64_t>(c.field, 32) == 30));
    for (std::size_t i = 40; i < 56; ++i)
        CHECK(c.field[i] == std::byte{0});
    const auto gone = dict_find(c.field, c.type, bytes_of(one));
    REQUIRE(gone);
    CHECK_FALSE(gone->has_value());
}
