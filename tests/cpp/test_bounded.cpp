// The set and dict helpers of bounded.hpp: canonical elements, refusals, order after an erase.
#include <doctest/doctest.h>
#include <sharedbox/sharedbox.hpp>

#include "table_builder.hpp"
#include "unique.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace sharedbox;

namespace {

template <class T> void refused_range(const result<T> &r) {
    REQUIRE_FALSE(r);
    CHECK(r.error().code == status::range);
}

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

// A box of one set or dict field described by t, and a zeroed copy of that field to change. A forged kind
// other than 0 replaces the kind byte at kind_at of the stored table, and the box is opened again to read it,
// since create refuses a kind this header does not know.
struct collection_box {
    std::string name;
    handle box;
    type_view type;
    std::vector<std::byte> field;

    collection_box(const char *tag, std::uint8_t kind, const table_builder &t, std::uint32_t size,
                   std::size_t kind_at = 0, std::uint8_t forged = 0)
        : name(unique(tag)) {
        const field_spec spec[1] = {{0, 0, kind}};
        auto created = handle::create(name, spec, size, 1, 4, {}, t.span());
        REQUIRE(created);
        box = std::move(*created);
        if (forged != 0) {
            static_cast<std::byte *>(box.base())[detail::tail_end(1, 4) + kind_at] = std::byte{forged};
            auto opened = handle::open(name, seconds(1.0));
            REQUIRE(opened);
            box = std::move(*opened);
        }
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
    t.capacity(capacity);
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
    t.capacity(2);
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
    t.patch(entry + 12, record);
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
    t.capacity(3);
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

TEST_CASE("a set or dict holding a kind this header does not know refuses every helper") {
    // set[int8] whose element, the entry after the 8-byte head and the capacity, becomes kind 30.
    collection_box set("bounded-unknown-set", kind_set, set_of(kind_int8, 1, 2), 8,
                       16 + offsetof(stored_field, kind), 30);
    CHECK(set.type.holds_unknown());
    const std::int8_t three = 3;
    refused_range(set_add(set.field, set.type, bytes_of(three)));
    refused_range(set_contains(set.field, set.type, bytes_of(three)));
    refused_range(set_erase(set.field, set.type, bytes_of(three)));

    // dict[int8, int] whose value, the second entry, becomes kind 30 of the same span.
    table_builder t;
    t.head(kind_dict, 2, 56);
    t.capacity(3);
    t.entry(0, kind_int8, 1);
    t.entry(8, kind_int, 8);
    t.pad();
    collection_box dict("bounded-unknown-dict", kind_dict, t, 56, 32 + offsetof(stored_field, kind), 30);
    CHECK(dict.type.holds_unknown());
    const std::int64_t value = 30;
    refused_range(dict_put(dict.field, dict.type, bytes_of(three), bytes_of(value)));
    refused_range(dict_find(dict.field, dict.type, bytes_of(three)));
    refused_range(dict_erase(dict.field, dict.type, bytes_of(three)));
    CHECK((set.length() == 0 && dict.length() == 0));
}

namespace {

static_assert(noexcept(set_add(std::declval<std::span<std::byte>>(), std::declval<const type_view &>(),
                               std::declval<std::span<const std::byte>>())));
static_assert(noexcept(set_contains(std::declval<std::span<const std::byte>>(), std::declval<const type_view &>(),
                                    std::declval<std::span<const std::byte>>())));
static_assert(noexcept(set_erase(std::declval<std::span<std::byte>>(), std::declval<const type_view &>(),
                                 std::declval<std::span<const std::byte>>())));
static_assert(noexcept(dict_put(std::declval<std::span<std::byte>>(), std::declval<const type_view &>(),
                                std::declval<std::span<const std::byte>>(),
                                std::declval<std::span<const std::byte>>())));
static_assert(noexcept(dict_find(std::declval<std::span<const std::byte>>(), std::declval<const type_view &>(),
                                 std::declval<std::span<const std::byte>>())));
static_assert(noexcept(dict_erase(std::declval<std::span<std::byte>>(), std::declval<const type_view &>(),
                                  std::declval<std::span<const std::byte>>())));

// set[inner] of capacity 2, inner a description of the given size and alignment written after the set's.
table_builder set_around(const table_builder &inner, std::uint8_t kind, std::uint32_t size,
                         std::uint32_t alignment) {
    table_builder t;
    const std::uint32_t a = alignment > 4 ? alignment : 4;
    const std::uint32_t stride = static_cast<std::uint32_t>(detail::round_up(size, alignment));
    t.head(kind_set, 1, static_cast<std::uint32_t>(detail::round_up(a + 2 * stride, a)));
    t.capacity(2);
    const std::size_t entry = t.bytes.size();
    t.entry(a, kind, 0);
    t.pad();
    const auto at = static_cast<std::uint32_t>(t.bytes.size());
    t.bytes.insert(t.bytes.end(), inner.bytes.begin(), inner.bytes.end());
    t.patch(entry + 12, at);
    return t;
}

// optional[member], the member of the given kind, size or capacity, and alignment.
table_builder optional_of(std::uint8_t kind, std::uint32_t low, std::uint32_t alignment, std::uint32_t size) {
    table_builder t;
    t.head(kind_optional, 1, static_cast<std::uint32_t>(detail::round_up(alignment + size, alignment)));
    t.entry(alignment, kind, low);
    t.pad();
    return t;
}

void refused(const result<bool> &r) {
    REQUIRE_FALSE(r);
    CHECK(r.error().code == status::range);
}

} // namespace

TEST_CASE("a set of optional times ignores the fold, refuses an aware time and zeroes an absent one") {
    // set[optional[time]] of capacity 2: slots of 24 from 8, the time at 8 in its optional.
    collection_box c("bounded-opttime", kind_set,
                     set_around(optional_of(kind_time, 16, 8, 16), kind_optional, 24, 8), 56);
    std::byte element[24] = {};
    element[0] = std::byte{1};
    const std::int64_t noon = 43200000000;
    std::memcpy(element + 8, &noon, sizeof noon);
    element[8 + 10] = std::byte{1 | 2};
    CHECK(value_of(set_add(c.field, c.type, element)));
    CHECK(c.field[8 + 8 + 10] == std::byte{1});
    element[8 + 10] = std::byte{1};
    CHECK_FALSE(value_of(set_add(c.field, c.type, element)));
    // A Python writer stores the fold as given; such a slot still matches.
    c.field[8 + 8 + 10] = std::byte{1 | 2};
    CHECK(value_of(set_contains(c.field, c.type, element)));

    std::byte aware[24] = {};
    aware[0] = std::byte{1};
    std::memcpy(aware + 8, &noon, sizeof noon);
    const std::int16_t offset = 60;
    std::memcpy(aware + 8 + 8, &offset, sizeof offset);
    refused(set_add(c.field, c.type, aware));

    std::byte none[24];
    std::memset(none, 0xab, sizeof none);
    none[0] = std::byte{0};
    CHECK(value_of(set_add(c.field, c.type, none)));
    for (std::size_t i = 8 + 24; i < 8 + 48; ++i)
        CHECK(c.field[i] == std::byte{0});
}

TEST_CASE("a set refuses an element Python's encoder cannot write") {
    SUBCASE("a union tag out of range") {
        // set[int8 | bool]: a tag byte, then the member at 1.
        table_builder u;
        u.head(kind_union, 2, 2);
        u.entry(1, kind_int8, 1);
        u.entry(1, kind_bool, 1);
        u.pad();
        collection_box c("bounded-union", kind_set, set_around(u, kind_union, 2, 1), 8);
        const std::byte element[2] = {std::byte{2}, std::byte{0}};
        refused(set_add(c.field, c.type, element));
        CHECK(c.length() == 0);
    }
    SUBCASE("an optional's presence byte of 2") {
        collection_box c("bounded-presence", kind_set,
                         set_around(optional_of(kind_int8, 1, 1, 1), kind_optional, 2, 1), 8);
        const std::byte element[2] = {std::byte{2}, std::byte{0}};
        refused(set_add(c.field, c.type, element));
    }
    SUBCASE("a bool of 2") {
        collection_box c("bounded-bool", kind_set, set_of(kind_bool, 1, 2), 8);
        const std::byte element[1] = {std::byte{2}};
        refused(set_add(c.field, c.type, element));
    }
    SUBCASE("a str longer than its capacity") {
        // set[str of capacity 3]: slots of 8 from 4.
        table_builder t;
        t.head(kind_set, 1, 20);
        t.capacity(2);
        t.entry(4, kind_str, 3);
        t.pad();
        collection_box c("bounded-str", kind_set, t, 20);
        std::byte element[8] = {std::byte{4}, {}, {}, {}, std::byte{'a'}, std::byte{'b'}, std::byte{'c'}, {}};
        refused(set_add(c.field, c.type, element));
        element[0] = std::byte{3};
        CHECK(value_of(set_add(c.field, c.type, element)));
    }
}

TEST_CASE("a dict refuses a value Python's encoder cannot write") {
    // dict[int8, optional[int8]] of capacity 2: the value at 1, slots of 3 from 4.
    table_builder t;
    t.head(kind_dict, 2, 12);
    t.capacity(2);
    t.entry(0, kind_int8, 1);
    const std::size_t entry = t.bytes.size();
    t.entry(1, kind_optional, 0);
    t.pad();
    const auto inner = static_cast<std::uint32_t>(t.bytes.size());
    const table_builder optional = optional_of(kind_int8, 1, 1, 1);
    t.bytes.insert(t.bytes.end(), optional.bytes.begin(), optional.bytes.end());
    t.patch(entry + 12, inner);
    collection_box c("bounded-dictvalue", kind_dict, t, 12);
    const std::int8_t key = 1;
    const std::byte bad[2] = {std::byte{2}, std::byte{7}};
    const auto put = dict_put(c.field, c.type, bytes_of(key), bad);
    REQUIRE_FALSE(put);
    CHECK(put.error().code == status::range);
    CHECK(c.length() == 0);
    const std::byte good[2] = {std::byte{1}, std::byte{7}};
    CHECK(dict_put(c.field, c.type, bytes_of(key), good));
}

TEST_CASE("the extension's key plan and the helpers' key walk agree on every key kind") {
    // set[record {f: float, c: complex, t: time, dt: datetime, n: datetime64, o: optional[time],
    // p: tuple[float32]}] of capacity 2: the record is 96 bytes, its slots from 8.
    table_builder t;
    t.head(kind_set, 1, 8 + 2 * 96);
    t.capacity(2);
    const std::size_t set_entry = t.bytes.size();
    t.entry(8, kind_record, 0);
    t.pad();
    const auto record = static_cast<std::uint32_t>(t.bytes.size());
    t.head(kind_record, 7, 96);
    t.entry(0, kind_float, 8);
    t.entry(8, kind_complex, 16);
    t.entry(24, kind_time, 16);
    t.entry(40, kind_datetime, 16);
    t.entry(56, kind_datetime64, 8);
    const std::size_t optional_entry = t.bytes.size();
    t.entry(64, kind_optional, 0);
    const std::size_t tuple_entry = t.bytes.size();
    t.entry(88, kind_tuple, 0);
    for (const char *name : {"f", "c", "t", "dt", "n", "o", "p"})
        t.name(name);
    t.pad();
    const auto optional = static_cast<std::uint32_t>(t.bytes.size());
    t.head(kind_optional, 1, 24);
    t.entry(8, kind_time, 16);
    t.pad();
    const auto tuple = static_cast<std::uint32_t>(t.bytes.size());
    t.head(kind_tuple, 1, 4);
    t.entry(0, kind_float32, 4);
    t.pad();
    t.patch(set_entry + 12, record);
    t.patch(optional_entry + 12, optional);
    t.patch(tuple_entry + 12, tuple);
    collection_box c("bounded-keys", kind_set, t, 8 + 2 * 96);
    const type_view key = c.type.member(0);
    REQUIRE(key.size() == 96);
    const detail::key_plan plan = detail::plan_of(key);

    using bytes = std::vector<std::byte>;
    const auto put = [](bytes &k, std::size_t at, auto value) {
        std::memcpy(k.data() + at, &value, sizeof value);
    };
    // A naive time or datetime: microseconds, offset 0, the flags byte naive.
    const auto naive = [&](bytes &k, std::size_t at, std::uint8_t flags = 1) {
        put(k, at, std::int64_t{43200000000});
        k[at + 10] = std::byte{flags};
    };
    bytes base(96, std::byte{0});
    put(base, 0, 1.5);
    put(base, 8, 1.0);
    put(base, 16, 2.0);
    naive(base, 24);
    naive(base, 40);
    put(base, 56, std::int64_t{5});
    base[64] = std::byte{1};
    naive(base, 72);
    put(base, 88, 0.5f);

    const double nan = std::numeric_limits<double>::quiet_NaN();
    const auto with = [&](auto change) {
        bytes k = base;
        change(k);
        return k;
    };
    const std::vector<bytes> keys = {
        base,
        with([&](bytes &k) { put(k, 0, 0.0); }),
        with([&](bytes &k) { put(k, 0, -0.0); }),
        with([&](bytes &k) { put(k, 0, nan); }),
        with([&](bytes &k) { put(k, 8, -0.0); }),
        with([&](bytes &k) { put(k, 8, 0.0); }),
        with([&](bytes &k) { put(k, 16, nan); }),
        with([&](bytes &k) { k[24 + 10] = std::byte{1 | 2}; }),
        with([&](bytes &k) { k[24 + 10] = std::byte{0}; }),
        with([&](bytes &k) { k[40 + 10] = std::byte{1 | 2}; }),
        with([&](bytes &k) {
            put(k, 40 + 8, std::int16_t{60});
            k[40 + 10] = std::byte{0};
        }),
        with([&](bytes &k) { put(k, 56, (std::numeric_limits<std::int64_t>::min)()); }),
        with([&](bytes &k) { k[72 + 10] = std::byte{1 | 2}; }),
        with([&](bytes &k) { k[72 + 10] = std::byte{0}; }),
        with([&](bytes &k) { std::fill(k.begin() + 64, k.begin() + 88, std::byte{0}); }),
        with([&](bytes &k) { put(k, 88, -0.0f); }),
        with([&](bytes &k) { put(k, 88, 0.0f); }),
        with([&](bytes &k) { put(k, 88, std::numeric_limits<float>::quiet_NaN()); }),
    };

    std::vector<bytes> planned, walked;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        CAPTURE(i);
        bytes a = keys[i], b = keys[i];
        const bool refused = detail::canonical(plan, a.data()) != nullptr;
        CHECK(refused == !detail::canonical_key(key, b.data()));
        if (refused)
            continue;
        // The plan leaves the fold bit in place and masks it; the walk clears it.
        for (std::size_t j = 0; j < a.size(); ++j) {
            const std::byte mask = plan.mask.empty() ? std::byte{0xff} : plan.mask[j];
            CHECK((a[j] & mask) == b[j]);
        }
        planned.push_back(a);
        walked.push_back(b);
    }
    CHECK(planned.size() == 11);
    for (std::size_t i = 0; i < planned.size(); ++i)
        for (std::size_t j = 0; j < planned.size(); ++j) {
            CAPTURE(i);
            CAPTURE(j);
            CHECK(detail::same(plan, planned[i].data(), planned[j].data()) ==
                  detail::same_key(key, walked[i].data(), walked[j].data()));
        }
}
