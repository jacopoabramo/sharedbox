// The description table: valid tables parse into the types type_view shows, forged ones are refused.
#include <doctest/doctest.h>
#include <sharedbox/sharedbox.hpp>

#include "table_builder.hpp"
#include "unique.hpp"

#include <string>
#include <vector>

using sharedbox::handle;
using sharedbox::seconds;
using sharedbox::status;
using sharedbox::detail::type_table;
using namespace sharedbox;

namespace {

// enum Colour { RED, GREEN }: one description at offset 0.
table_builder colour() {
    table_builder t;
    t.head(kind_enum, 2, 2);
    t.name("RED");
    t.name("GREEN");
    t.pad();
    return t;
}

// record { a: int, b: list[int] of 3 }: the record at 0, its list after it.
table_builder record_with_list() {
    table_builder t;
    t.head(kind_record, 2, 40);
    t.entry(0, kind_int, 8);
    const std::size_t list_entry = t.entry(8, kind_list, 0);
    t.name("a");
    t.name("b");
    t.pad();
    const std::uint32_t list = t.head(kind_list, 1, 32);
    t.capacity(3);
    t.entry(8, kind_int, 8);
    t.pad();
    t.patch_extra(list_entry, list);
    return t;
}

// Parses t as a creator does, filling in the span of entry.
status parse(const table_builder &t, stored_field entry) {
    type_table table;
    return table.parse_filling(t.span(), {&entry, 1});
}

// A record of the given entries, named a, b and so on, of size bytes.
table_builder record_of(std::vector<stored_field> members, std::uint32_t size) {
    table_builder t;
    t.head(kind_record, static_cast<std::uint16_t>(members.size()), size);
    for (const stored_field &m : members)
        t.put(m);
    for (std::size_t i = 0; i < members.size(); ++i)
        t.name(std::string(1, static_cast<char>('a' + i)));
    t.pad();
    return t;
}

// A chain of n optionals around an int, each description after the one that refers to it. Level k from the
// inside takes 8 + 8k bytes: a presence byte padded to 8, then the level below.
table_builder optionals(int n) {
    table_builder t;
    std::uint32_t size = 8 + 8 * static_cast<std::uint32_t>(n);
    for (int i = 0; i < n; ++i) {
        const std::uint32_t at = t.head(kind_optional, 1, size);
        const bool last = i == n - 1;
        t.entry(8, last ? kind_int : kind_optional, last ? 8 : at + 24);
        size -= 8;
    }
    return t;
}

} // namespace

TEST_CASE("an enum field opens with its names") {
    const table_builder t = colour();
    const std::string name = unique("types-enum");
    const field_spec fields[1] = {{0, 0, kind_enum}};
    auto owner = handle::create(name, fields, 8, 1, 4, {}, t.span());
    REQUIRE(owner.has_value());
    auto other = handle::open(name, seconds(1.0));
    REQUIRE(other.has_value());
    CHECK(other->field(0).capacity == 2);
    const type_view view = other->field_type(0);
    CHECK((view.kind() == kind_enum && view.count() == 2 && view.size() == 2 && view.alignment() == 2));
    CHECK(view.name(1) == "GREEN");
    CHECK(other->types_table().size() == t.bytes.size());
    auto copy = other->duplicate();
    REQUIRE(copy.has_value());
    CHECK(copy->field_type(0).name(0) == "RED");
    static_cast<void>(unlink(name));
}

TEST_CASE("a record holding a list shows its members") {
    type_table table;
    const table_builder t = record_with_list();
    stored_field entry = entry_of(kind_record, 0);
    REQUIRE(table.parse_filling(t.span(), {&entry, 1}) == status::ok);
    CHECK((entry.size == 40 && entry.align_log2 == 3 && entry.extra == 0));
    const detail::type_ref &record = table.field(0);
    CHECK((record.kind == kind_record && record.size == 40 && record.alignment == 8));
    const detail::type_node &node = table.node(record.node);
    CHECK(node.count == 2);
    const detail::type_member &list = table.member(node.members + 1);
    CHECK((list.offset == 8 && list.type.kind == kind_list && list.type.size == 32));
    const detail::type_node &list_node = table.node(list.type.node);
    CHECK((list_node.capacity == 3 && list_node.slots == 8 && list_node.stride == 8));
    CHECK(table.name(node.names + 1) == "b");
}

TEST_CASE("type_view gives empty values for another kind or an index past count") {
    const table_builder t = record_with_list();
    const std::string name = unique("types-view");
    const field_spec fields[1] = {{0, 0, kind_record}};
    auto box = handle::create(name, fields, 40, 1, 4, {}, t.span());
    REQUIRE(box.has_value());
    const type_view record = box->field_type(0);
    const type_view list = record.member(1);
    CHECK((list.kind() == kind_list && record.member_offset(1) == 8 && record.name(1) == "b"));
    CHECK((!record.member(2).described() && record.member(2).size() == 0));
    CHECK(record.member_offset(2) == 0);
    CHECK(record.name(2).empty());
    CHECK(record.flag_bits(0) == 0);
    CHECK((record.literal(0).tag == 0 && record.literal(0).text.empty()));
    CHECK(list.member(0).kind() == kind_int);
    CHECK(list.member(1).size() == 0);
    CHECK(list.name(0).empty());
    CHECK(record.member(0).member(0).size() == 0);
    static_cast<void>(unlink(name));
}

TEST_CASE("forged tables are refused") {
    SUBCASE("a child that points back at its parent") {
        table_builder t;
        t.head(kind_optional, 1, 16);
        t.entry(8, kind_optional, 0);
        CHECK(parse(t, entry_of(kind_optional, 0)) == status::corrupt);
    }
    SUBCASE("two fields sharing one description") {
        const table_builder t = colour();
        stored_field entries[2] = {entry_of(kind_enum, 0), entry_of(kind_enum, 0)};
        type_table table;
        CHECK(table.parse_filling(t.span(), entries) == status::corrupt);
    }
    SUBCASE("nesting deeper than 16") {
        CHECK(parse(optionals(16), entry_of(kind_optional, 0)) == status::ok);
        CHECK(parse(optionals(17), entry_of(kind_optional, 0)) == status::corrupt);
    }
    SUBCASE("a union of 256 members") {
        table_builder t;
        t.head(kind_union, 256, 16);
        for (int i = 0; i < 256; ++i)
            t.entry(8, kind_int, 8);
        CHECK(parse(t, entry_of(kind_union, 0)) == status::corrupt);
    }
    SUBCASE("array dimensions whose product overflows") {
        table_builder t;
        t.head(kind_array, 0, 64);
        t.put(dl_dtype{2, 32, 1});
        t.put(std::uint8_t{2});
        t.put(std::uint8_t{0});
        t.put(std::uint16_t{0});
        t.put(std::uint64_t{1} << 20);
        t.put(std::uint64_t{1} << 20);
        CHECK(parse(t, entry_of(kind_array, 0)) == status::corrupt);
    }
    SUBCASE("a list whose size does not match its capacity") {
        table_builder t;
        t.head(kind_list, 1, 40);
        t.capacity(3);
        t.entry(8, kind_int, 8);
        t.pad();
        CHECK(parse(t, entry_of(kind_list, 0)) == status::corrupt);
    }
    SUBCASE("flags that are not zero") {
        table_builder t = colour();
        t.bytes[1] = std::byte{1};
        CHECK(parse(t, entry_of(kind_enum, 0)) == status::corrupt);
    }
    SUBCASE("a reference inside a record") {
        table_builder t;
        t.head(kind_record, 1, 256);
        t.entry(0, kind_ref, 256);
        t.name("r");
        t.pad();
        CHECK(parse(t, entry_of(kind_record, 0)) == status::corrupt);
    }
    SUBCASE("an array as a list element") {
        table_builder t;
        t.head(kind_list, 1, 64 + 64);
        t.capacity(1);
        t.entry(64, kind_array, 32);
        t.pad();
        t.head(kind_array, 0, 64);
        t.put(dl_dtype{2, 32, 1});
        t.put(std::uint8_t{1});
        t.put(std::uint8_t{0});
        t.put(std::uint16_t{0});
        t.put(std::uint64_t{16});
        CHECK(parse(t, entry_of(kind_list, 0)) == status::corrupt);
    }
    SUBCASE("record members that overlap") {
        table_builder t;
        t.head(kind_record, 2, 16);
        t.entry(0, kind_int, 8);
        t.entry(4, kind_date, 4);
        t.name("a");
        t.name("b");
        t.pad();
        CHECK(parse(t, entry_of(kind_record, 0)) == status::corrupt);
    }
    SUBCASE("a list stride that wraps past 32 bits") {
        table_builder t;
        t.head(kind_list, 1, 4);
        t.capacity(1);
        const std::size_t outer = t.entry(4, kind_list, 0);
        t.pad();
        const std::uint32_t inner = t.head(kind_list, 1, 0xFFFFFFFEu);
        t.capacity(10);
        const std::size_t inner_entry = t.entry(4, kind_record, 0);
        t.pad();
        const std::uint32_t rec = t.head(kind_record, 1, 429496729);
        t.entry(0, kind_bool, 1);
        t.name("x");
        t.pad();
        t.patch_extra(outer, inner);
        t.patch_extra(inner_entry, rec);
        CHECK(parse(t, entry_of(kind_list, 0)) == status::corrupt);
    }
    SUBCASE("an enum name that is not UTF-8") {
        table_builder t;
        t.head(kind_enum, 1, 2);
        t.put(std::uint16_t{2});
        t.put(std::uint8_t{0xC0});
        t.put(std::uint8_t{0x80});
        t.pad();
        CHECK(parse(t, entry_of(kind_enum, 0)) == status::corrupt);
    }
    SUBCASE("a description that is not 8-aligned") {
        const table_builder t = colour();
        CHECK(parse(t, entry_of(kind_enum, 4)) == status::corrupt);
    }
    SUBCASE("a table whose size is not a multiple of 8") {
        table_builder t = colour();
        t.bytes.push_back(std::byte{0});
        CHECK(parse(t, entry_of(kind_enum, 0)) == status::corrupt);
    }
}

TEST_CASE("a described kind this header does not know opens as opaque bytes") {
    const table_builder t = colour();
    const std::string name = unique("types-opaque");
    const field_spec fields[1] = {{0, 0, kind_enum}};
    auto owner = handle::create(name, fields, 8, 1, 4, {}, t.span());
    REQUIRE(owner.has_value());
    auto *bytes = static_cast<std::byte *>(owner->base());
    stored_field stored;
    std::memcpy(&stored, bytes + header_size, sizeof stored);
    // The enum's span stays; its description is never read.
    stored.kind = unknown_described_kind;
    std::memcpy(bytes + header_size, &stored, sizeof stored);
    auto other = handle::open(name, seconds(1.0));
    REQUIRE(other.has_value());
    CHECK((other->field(0).kind == unknown_described_kind && other->field(0).capacity == 2));
    CHECK_FALSE(other->field_type(0).described());
    static_cast<void>(unlink(name));
}

TEST_CASE("an empty type_view holds no unknown kind") {
    CHECK_FALSE(type_view{}.holds_unknown());
    const std::string name = unique("types-empty-view");
    const field_spec fields[1] = {{0, 8, kind_int}};
    auto box = handle::create(name, fields, 8, 1, 4, {});
    REQUIRE(box.has_value());
    CHECK_FALSE(box->field_type(0).member(0).holds_unknown());
    static_cast<void>(unlink(name));
}

TEST_CASE("an unknown member kind opens as opaque bytes") {
    type_table table;
    stored_field entry = entry_of(kind_record, 0);
    const table_builder t = record_of({entry_of(kind_int32, 4), entry_of(unknown_kind, 8, 8, 3)}, 16);
    REQUIRE(table.parse_filling(t.span(), {&entry, 1}) == status::ok);
    CHECK(table.unknown_kind() == unknown_kind);
    const detail::type_node &record = table.node(table.field(0).node);
    const detail::type_member &member = table.member(record.members + 1);
    CHECK((member.type.kind == unknown_kind && member.type.size == 8 && member.type.alignment == 8));
    CHECK(member.type.node == detail::no_node);
    CHECK(record.holds_unknown);
}

TEST_CASE("a kind this header does not know opens as opaque bytes at any depth") {
    table_builder t = record_with_list();
    const auto opaque = [&](std::uint8_t kind) {
        type_table table;
        stored_field entry = entry_of(kind_record, 0);
        REQUIRE(table.parse_filling(t.span(), {&entry, 1}) == status::ok);
        CHECK(table.unknown_kind() == kind);
        CHECK(table.node(table.field(0).node).holds_unknown);
    };
    // The record's entries, a and b, and the list element's entry; the list's description starts at 48.
    const std::size_t a = t.entries[0], b = t.entries[1], element = t.entries[2];
    SUBCASE("a record member below 64") {
        t.patch_kind(a, unknown_kind);
        opaque(unknown_kind);
    }
    SUBCASE("a described record member, whose description is not read") {
        t.patch_kind(b, unknown_described_kind);
        // span() fills in only a known kind's span, so b gets the list's 32 bytes at alignment 8 here.
        t.patch(b + offsetof(stored_field, size), 32);
        t.bytes[b + offsetof(stored_field, align_log2)] = std::byte{3};
        t.bytes[48] = std::byte{0xFF};
        opaque(unknown_described_kind);
    }
    SUBCASE("a list element") {
        t.patch_kind(element, unknown_kind);
        opaque(unknown_kind);
        type_table table;
        stored_field entry = entry_of(kind_record, 0);
        REQUIRE(table.parse_filling(t.span(), {&entry, 1}) == status::ok);
        const detail::type_ref &list = table.member(table.node(table.field(0).node).members + 1).type;
        CHECK(table.node(list.node).holds_unknown);
    }
}

TEST_CASE("an opaque span is checked where it sits") {
    SUBCASE("a misaligned span is corrupt") {
        CHECK(parse(record_of({entry_of(unknown_kind, 8, 4, 3)}, 16), entry_of(kind_record, 0)) ==
              status::corrupt);
    }
    SUBCASE("overlapping spans are corrupt") {
        CHECK(parse(record_of({entry_of(unknown_kind, 8), entry_of(unknown_described_kind, 8, 4)}, 12),
                    entry_of(kind_record, 0)) == status::corrupt);
    }
    SUBCASE("an alignment above 64 is corrupt") {
        CHECK(parse(record_of({entry_of(unknown_kind, 128, 0, 7)}, 128), entry_of(kind_record, 0)) ==
              status::corrupt);
    }
    SUBCASE("a span past its parent is corrupt") {
        CHECK(parse(record_of({entry_of(unknown_kind, 16, 8, 3)}, 16), entry_of(kind_record, 0)) ==
              status::corrupt);
    }
    SUBCASE("an empty span is corrupt") {
        CHECK(parse(record_of({entry_of(unknown_kind, 0)}, 8), entry_of(kind_record, 0)) == status::corrupt);
    }
}

TEST_CASE("a known kind's entry must match its encoding") {
    SUBCASE("a known kind whose span differs is corrupt") {
        CHECK(parse(record_of({{0, 4, kind_int, 3, 0, 0}}, 8), entry_of(kind_record, 0)) == status::corrupt);
        CHECK(parse(record_of({{0, 8, kind_int, 2, 0, 0}}, 8), entry_of(kind_record, 0)) == status::corrupt);
        type_table table;
        const table_builder t = colour();
        const stored_field narrow{0, 2, kind_enum, 0, 0, 0};
        CHECK(table.parse(t.span(), {&narrow, 1}) == status::corrupt);
        const stored_field exact{0, 2, kind_enum, 1, 0, 0};
        CHECK(table.parse(t.span(), {&exact, 1}) == status::ok);
    }
    SUBCASE("a nonzero extra on a fixed kind is corrupt") {
        CHECK(parse(record_of({{0, 8, kind_int, 3, 0, 8}}, 8), entry_of(kind_record, 0)) == status::corrupt);
    }
    SUBCASE("a nonzero reserved word is corrupt") {
        CHECK(parse(record_of({{0, 8, kind_int, 3, 1, 0}}, 8), entry_of(kind_record, 0)) == status::corrupt);
    }
    SUBCASE("a str whose span does not follow its capacity is corrupt") {
        CHECK(parse(record_of({{0, 8, kind_str, 2, 0, 4}}, 8), entry_of(kind_record, 0)) == status::ok);
        CHECK(parse(record_of({{0, 12, kind_str, 2, 0, 4}}, 12), entry_of(kind_record, 0)) == status::corrupt);
    }
    SUBCASE("a list whose capacity padding is not zero is corrupt") {
        table_builder t;
        t.head(kind_list, 1, 32);
        t.put(std::uint32_t{3});
        t.put(std::uint32_t{1});
        t.entry(8, kind_int, 8);
        CHECK(parse(t, entry_of(kind_list, 0)) == status::corrupt);
    }
}

TEST_CASE("create refuses a table that does not check") {
    table_builder t = colour();
    t.bytes[1] = std::byte{1};
    const field_spec fields[1] = {{0, 0, kind_enum}};
    const auto created = handle::create(unique("types-bad"), fields, 8, 1, 4, {}, t.span());
    REQUIRE_FALSE(created);
    CHECK(created.error().code == status::range);
}

TEST_CASE("an optional over an array opens") {
    table_builder t;
    t.head(kind_optional, 1, 128);
    t.entry(64, kind_array, 24);
    t.head(kind_array, 0, 64);
    t.put(dl_dtype{2, 32, 1});
    t.put(std::uint8_t{1});
    t.put(std::uint8_t{0});
    t.put(std::uint16_t{0});
    t.put(std::uint64_t{16});
    CHECK(parse(t, entry_of(kind_optional, 0)) == status::ok);
}

TEST_CASE("a list whose slots end before its alignment is padded to it") {
    for (const auto &[size, expected] :
         {std::pair{8u, status::ok}, {6u, status::corrupt}, {12u, status::corrupt}}) {
        table_builder t;
        t.head(kind_list, 1, size);
        t.capacity(2);
        t.entry(4, kind_bool, 1);
        t.pad();
        CHECK(parse(t, entry_of(kind_list, 0)) == expected);
    }
}

namespace {

// record { a: int8 at 0, b: uint16 at b_offset, c: float32 at 4, d: complex64 at 8, e: datetime64 at 16 }.
table_builder new_kinds(std::uint32_t b_offset) {
    table_builder t;
    t.head(kind_record, 5, 24);
    t.entry(0, kind_int8, 1);
    t.entry(b_offset, kind_uint16, 2);
    t.entry(4, kind_float32, 4);
    t.entry(8, kind_complex64, 8);
    t.entry(16, kind_datetime64, 8);
    for (const char *name : {"a", "b", "c", "d", "e"})
        t.name(name);
    t.pad();
    return t;
}

} // namespace

TEST_CASE("a record holding the new kinds as members opens") {
    const table_builder t = new_kinds(2);
    const std::string name = unique("types-new-kinds");
    const field_spec fields[1] = {{0, 0, kind_record}};
    auto owner = handle::create(name, fields, 24, 1, 4, {}, t.span());
    REQUIRE(owner.has_value());
    auto other = handle::open(name, seconds(1.0));
    REQUIRE(other.has_value());
    const type_view record = other->field_type(0);
    CHECK((record.size() == 24 && record.alignment() == 8));
    const std::uint8_t kinds[] = {kind_int8, kind_uint16, kind_float32, kind_complex64, kind_datetime64};
    for (std::uint16_t i = 0; i < 5; ++i)
        CHECK(record.member(i).kind() == kinds[i]);
    static_cast<void>(unlink(name));
}

TEST_CASE("a misaligned member of a new kind is refused") {
    CHECK(parse(new_kinds(1), entry_of(kind_record, 0)) == status::corrupt);
}

TEST_CASE("a max_array opens as a field and as a record member of one") {
    table_builder t;
    max_array(t);
    type_table table;
    stored_field entry = entry_of(kind_max_array, 0);
    REQUIRE(table.parse_filling(t.span(), {&entry, 1}) == status::ok);
    CHECK(table.field(0).alignment == 64);
    CHECK(table.field(0).size == 64 + 2048 * 2048 * 2);
    CHECK(parse(around_max_array(kind_record), entry_of(kind_record, 0)) == status::ok);
    CHECK(parse(around_max_array(kind_tuple), entry_of(kind_tuple, 0)) == status::ok);
}

TEST_CASE("a max_array is refused under an optional or a list") {
    CHECK(parse(around_max_array(kind_optional), entry_of(kind_optional, 0)) == status::corrupt);
    CHECK(parse(around_max_array(kind_list), entry_of(kind_list, 0)) == status::corrupt);
}

TEST_CASE("a forged max_array description is refused") {
    for (const auto &dims :
         {std::vector<std::uint64_t>{0, 3}, std::vector<std::uint64_t>{}, std::vector<std::uint64_t>(9, 2)}) {
        table_builder t;
        max_array(t, dims, 64 + 8);
        CHECK(parse(t, entry_of(kind_max_array, 0)) == status::corrupt);
    }
    table_builder no_line;
    max_array(no_line, {2048, 2048}, 2048 * 2048 * 2);
    CHECK(parse(no_line, entry_of(kind_max_array, 0)) == status::corrupt);
    table_builder reserved;
    max_array(reserved, {2048, 2048}, 0, 1);
    CHECK(parse(reserved, entry_of(kind_max_array, 0)) == status::corrupt);
}

TEST_CASE("max_array_bytes refuses a dimension above its maximum") {
    table_builder t;
    t.head(kind_max_array, 0, 128);
    t.put(dl_dtype{1, 32, 1});
    t.put(std::uint8_t{2});
    t.put(std::uint8_t{0});
    t.put(std::uint16_t{0});
    t.put(std::uint64_t{4});
    t.put(std::uint64_t{3});
    type_table table;
    stored_field entry = entry_of(kind_max_array, 0);
    REQUIRE(table.parse_filling(t.span(), {&entry, 1}) == status::ok);
    auto bytes_of = [&](std::uint64_t a, std::uint64_t b) {
        std::uint64_t line[8] = {a, b};
        return detail::max_array_bytes(table, table.field(0), reinterpret_cast<const std::byte *>(line));
    };
    CHECK(bytes_of(4, 3) == 48);
    CHECK(bytes_of(0, 3) == 0);
    CHECK(bytes_of(2, 3) == 24);
    CHECK(bytes_of(5, 3) == UINT64_MAX);
    CHECK(bytes_of(4, UINT64_MAX) == UINT64_MAX);
}

TEST_CASE("a timed description holds one value and its timestamp") {
    const auto parsed = [](const table_builder &t, type_table &table) {
        stored_field entry = entry_of(kind_timed, 0);
        return table.parse_filling(t.span(), {&entry, 1});
    };
    type_table table;
    REQUIRE(parsed(timed(kind_int, 8), table) == status::ok);
    CHECK((table.field(0).kind == kind_timed && table.field(0).size == 16 && table.field(0).alignment == 8));
    CHECK(table.node(table.field(0).node).timed);
    const detail::type_member &member = table.member(table.node(table.field(0).node).members);
    CHECK((member.offset == 0 && member.type.kind == kind_int));

    type_table small;
    REQUIRE(parsed(timed(kind_uint8, 1), small) == status::ok);
    CHECK((small.field(0).size == 16 && small.field(0).alignment == 8));
    CHECK(small.member(small.node(small.field(0).node).members).offset == 0);

    table_builder record;
    timed_around(record, kind_record);
    type_table around_record;
    REQUIRE(parsed(record, around_record) == status::ok);
    CHECK(around_record.field(0).size == 16);

    table_builder array;
    timed_around(array, kind_max_array);
    type_table around_array;
    REQUIRE(parsed(array, around_array) == status::ok);
    CHECK((around_array.field(0).alignment == 64 && around_array.field(0).size == 64 + 2048 * 2048 * 2 + 64));
}

TEST_CASE("a node reaching a timed is marked, and one that does not is not") {
    table_builder t;
    t.head(kind_list, 1, 24);
    t.capacity(1);
    t.entry(8, kind_timed, 32);
    t.pad();
    const table_builder inner = timed(kind_int, 8);
    t.bytes.insert(t.bytes.end(), inner.bytes.begin(), inner.bytes.end());
    type_table table;
    stored_field entry = entry_of(kind_list, 0);
    REQUIRE(table.parse_filling(t.span(), {&entry, 1}) == status::ok);
    CHECK(table.node(table.field(0).node).timed);
    type_table plain;
    const table_builder lone = record_with_list();
    stored_field record = entry_of(kind_record, 0);
    REQUIRE(plain.parse_filling(lone.span(), {&record, 1}) == status::ok);
    CHECK_FALSE(plain.node(plain.field(0).node).timed);
}

TEST_CASE("a forged timed description is refused") {
    SUBCASE("a size that is not the member rounded up plus a timestamp") {
        CHECK(parse(timed(kind_int, 8, 12), entry_of(kind_timed, 0)) == status::corrupt);
    }
    SUBCASE("two members") { CHECK(parse(timed(kind_int, 8, 0, 2), entry_of(kind_timed, 0)) == status::corrupt); }
    SUBCASE("a member that does not start at 0") {
        CHECK(parse(timed(kind_int, 8, 0, 1, 4), entry_of(kind_timed, 0)) == status::corrupt);
    }
    SUBCASE("a max_array under an optional") {
        table_builder t;
        t.head(kind_optional, 1, 64 + 64 + 2048 * 2048 * 2 + 64);
        t.entry(64, kind_timed, 24);
        timed_around(t, kind_max_array);
        CHECK(parse(t, entry_of(kind_optional, 0)) == status::corrupt);
    }
    SUBCASE("a record whose member is kind 76") {
        table_builder t;
        t.head(kind_record, 1, 8);
        t.entry(0, 76, 32);
        t.name("a");
        t.pad();
        t.head(76, 0, 8);
        CHECK(parse(t, entry_of(kind_record, 0)) == status::corrupt);
    }
}

TEST_CASE("type_view shows the member of a timed, and the timestamp sits after the member") {
    SUBCASE("an int") {
        const table_builder t = timed(kind_int, 8);
        const std::string name = unique("types-timed-view");
        const field_spec fields[1] = {{0, 0, kind_timed}};
        auto box = handle::create(name, fields, 16, 1, 4, {}, t.span());
        REQUIRE(box.has_value());
        const type_view view = box->field_type(0);
        CHECK((view.count() == 1 && view.member(0).kind() == kind_int && view.member_offset(0) == 0));
        CHECK(!view.member(1).described());
        static_cast<void>(unlink(name));
    }
    SUBCASE("a max_array, which is aligned to 64") {
        table_builder t;
        timed_around(t, kind_max_array);
        const std::uint32_t data = 64 + 2048 * 2048 * 2;
        const std::string name = unique("types-timed-max-array");
        const field_spec fields[1] = {{0, 0, kind_timed}};
        auto box = handle::create(name, fields, data + 64, 1, 4, {}, t.span());
        REQUIRE(box.has_value());
        const type_view view = box->field_type(0);
        CHECK((view.member(0).kind() == kind_max_array && view.member(0).size() == data));
        CHECK((view.member_offset(0) == 0 && view.size() == data + 64));
        CHECK(detail::round_up(view.member(0).size(), 8) == data);
        static_cast<void>(unlink(name));
    }
}
