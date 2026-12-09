// Layout 3.0: the common first line every kind shares, the box's line 1 after it, and refusing what
// this build cannot read.
#include <doctest/doctest.h>
#include <sharedbox/sharedbox.hpp>

#include "table_builder.hpp"
#include "unique.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace sharedbox;

namespace {

static_assert(sizeof(common_header) == 64 && alignof(common_header) == 8);
static_assert(sizeof(header) == 128 && header_size == 128);

constexpr field_spec fields[2] = {{0, 8, kind_int}, {8, 16, kind_bytes}};

header &header_of(const handle &h) { return *static_cast<header *>(h.base()); }

status open_status(const std::string &name) {
    const auto opened = handle::open(name, seconds(0.2));
    return opened ? status::ok : opened.error().code;
}

} // namespace

TEST_CASE("a new box is format 2.0") {
    const std::string name = unique("layout3");
    auto owner = handle::create(name, fields, 32, 0x5EED, 4, {});
    REQUIRE(owner);
    const header &h = header_of(*owner);
    CHECK(h.common.magic == box_magic);
    CHECK(h.common.layout_major == 2);
    CHECK(h.common.layout_minor == 0);
    CHECK(h.common.reserved0 == 0);
    CHECK(h.reserved2 == 0);
    CHECK(owner->major_version() == 2);
    auto other = handle::open(name, seconds(1.0));
    REQUIRE(other);
    CHECK(other->create_id() == owner->create_id());
    static_cast<void>(unlink(name));
}

TEST_CASE("a format major this build does not read is refused with the version found") {
    const std::string name = unique("format3");
    auto owner = handle::create(name, fields, 32, 1, 4, {});
    REQUIRE(owner);
    header_of(*owner).common.layout_major = 3;
    auto other = handle::open(name, seconds(0.2));
    REQUIRE_FALSE(other);
    CHECK(other.error().code == status::layout);
    CHECK(other.error().found == (3u << 16 | layout_minor));
    header_of(*owner).common.layout_major = 1;
    other = handle::open(name, seconds(0.2));
    REQUIRE_FALSE(other);
    CHECK(other.error().code == status::layout);
    CHECK(other.error().found == (1u << 16 | 0));
    static_cast<void>(unlink(name));
}

TEST_CASE("another kind is a kind mismatch and an unknown magic is foreign") {
    const std::string name = unique("magic");
    auto owner = handle::create(name, fields, 32, 1, 4, {});
    REQUIRE(owner);
    header_of(*owner).common.magic = stream_magic;
    auto other = handle::open(name, seconds(0.2));
    REQUIRE_FALSE(other);
    CHECK(other.error().code == status::kind_mismatch);
    CHECK(other.error().found == stream_magic);
    constexpr std::uint64_t old_box = 0x3158424445524853;
    header_of(*owner).common.magic = old_box;
    other = handle::open(name, seconds(0.2));
    REQUIRE_FALSE(other);
    CHECK(other.error().code == status::foreign);
    CHECK(other.error().found == old_box);
    static_cast<void>(unlink(name));
}

TEST_CASE("from_capsule refuses what open refuses") {
    const std::string name = unique("capsule-refused");
    auto owner = handle::create(name, fields, 32, 1, 4, {});
    REQUIRE(owner);
    header &h = header_of(*owner);
    const auto taken_status = [&] {
        auto copy = owner->duplicate();
        REQUIRE(copy);
        sbx_handle *capsule = std::move(*copy).to_capsule();
        REQUIRE(capsule != nullptr);
        auto taken = handle::from_capsule(capsule);
        const status rc = taken ? status::ok : taken.error().code;
        if (!taken)
            capsule->release(capsule);
        delete capsule;
        return rc;
    };
    CHECK(taken_status() == status::ok);
    h.common.magic = 0x3158424445524853;
    CHECK(taken_status() == status::foreign);
    h.common.magic = 0x1234;
    CHECK(taken_status() == status::foreign);
    h.common.magic = stream_magic;
    CHECK(taken_status() == status::kind_mismatch);
    h.common.magic = box_magic;
    h.common.layout_major = 3;
    CHECK(taken_status() == status::layout);
    h.common.layout_major = 2;
    CHECK(taken_status() == status::ok);
    static_cast<void>(unlink(name));
}

TEST_CASE("the box geometry checks") {
    const std::string name = unique("geometry");
    auto owner = handle::create(name, fields, 32, 1, 4, {});
    REQUIRE(owner);
    header &h = header_of(*owner);
    h.types_size = 4;
    CHECK(open_status(name) == status::corrupt);
    h.types_size = 64;
    CHECK(open_status(name) == status::corrupt);
    h.types_size = 0;
    h.common.size += 4096;
    CHECK(open_status(name) == status::corrupt);
    h.common.size -= 4096;
    CHECK(open_status(name) == status::ok);
    static_cast<void>(unlink(name));
}

TEST_CASE("the record limit") {
    header h{};
    h.common.waiter_slots = 1;
    h.field_count = 1;
    h.record = 320;
    h.record_size = static_cast<std::uint32_t>(max_mapping_size - 320);
    CHECK(detail::box_layout::check_geometry(h, max_mapping_size) == status::ok);
    CHECK(detail::box_layout::check_geometry(h, max_mapping_size + page_size) == status::corrupt);
    h.record_size += 8;
    CHECK(detail::box_layout::check_geometry(h, max_mapping_size) == status::corrupt);
}

TEST_CASE("each write count has its own line") {
    const std::string name = unique("counts");
    constexpr field_spec three[3] = {{0, 8, kind_int}, {8, 8, kind_int}, {16, 8, kind_int}};
    auto box = handle::create(name, three, 24, 1, 64, {});
    REQUIRE(box);
    const std::int64_t number = 5;
    std::byte bytes[8];
    std::memcpy(bytes, &number, sizeof bytes);
    const value v{1, bytes};
    REQUIRE(box->write({&v, 1}, seconds(1.0)).has_value());
    const auto count_at = [&](std::size_t offset) {
        std::uint64_t count = 0;
        std::memcpy(&count, static_cast<const std::byte *>(box->base()) + offset, sizeof count);
        return count;
    };
    CHECK((count_at(192) == 0 && count_at(192 + 64) == 1 && count_at(192 + 128) == 0));
    CHECK(header_of(*box).record >= 384 + 64 * sizeof(waiter_slot));
    CHECK(box->version(1) == 1);
    static_cast<void>(unlink(name));
}

TEST_CASE("kinds 6 to 12 are fixed kinds with their sizes") {
    using namespace sharedbox;
    CHECK(detail::fixed_capacity(kind_complex) == 16);
    CHECK(detail::fixed_capacity(kind_date) == 4);
    CHECK(detail::fixed_capacity(kind_time) == 16);
    CHECK(detail::fixed_capacity(kind_datetime) == 16);
    CHECK(detail::fixed_capacity(kind_timedelta) == 12);
    CHECK(detail::fixed_capacity(kind_uuid) == 16);
    CHECK(detail::prefixed(kind_decimal));
    CHECK(detail::kind_alignment(kind_datetime) == 8);
    CHECK(detail::kind_alignment(kind_timedelta) == 4);
    CHECK(detail::kind_alignment(kind_uuid) == 1);
    CHECK(detail::kind_known(kind_array));
    CHECK_FALSE(detail::kind_known(24));
    CHECK(detail::kind_known(kind_max_array));
    CHECK(detail::kind_known(77));
    CHECK_FALSE(detail::kind_known(78));
    const std::string name = unique("l3-kinds");
    const field_spec typed[3] = {{0, 16, kind_datetime}, {16, 12, kind_timedelta}, {28, 10, kind_decimal}};
    CHECK(handle::create(name, typed, 48, 1, 4, {}).has_value());
    static_cast<void>(unlink(name));
}

TEST_CASE("create refuses a fixed kind whose field_spec gives a size of 0 or another size than the kind's") {
    using namespace sharedbox;
    const std::string name = unique("l3-fixed-size");
    for (const std::uint32_t size : {0u, 4u, 16u}) {
        const field_spec spec[1] = {{0, size, kind_int}};
        const auto made = handle::create(name, spec, 16, 1, 4, {});
        REQUIRE_FALSE(made);
        CHECK(made.error().code == status::range);
    }
}

TEST_CASE("a record that, with the tail before it, passes the mapping limit is refused") {
    const std::string name = unique("l3-big");
    const auto made =
        handle::create(name, fields, static_cast<std::uint32_t>(sharedbox::max_mapping_size - 8), 1, 64, {});
    REQUIRE_FALSE(made.has_value());
    CHECK(made.error().code == status::range);
    CHECK(open_status(name) == status::not_found);
}

TEST_CASE("a mapping smaller than a page is refused before its header is read") {
    // 64 bytes on the heap: copying the 128-byte header from them would read past the end, which the
    // sanitizer build of CI reports.
    const auto small = std::make_unique<std::byte[]>(64);
    const auto opened = detail::open_header<detail::box_layout>(small.get(), 64);
    REQUIRE_FALSE(opened);
    CHECK(opened.error().code == status::corrupt);
}

TEST_CASE("a box without metadata keeps its metadata bytes zero") {
    const std::string name = unique("l3-no-meta");
    auto owner = handle::create(name, fields, 32, 0x5EED, 4, {}, {}, metadata_spec{});
    REQUIRE(owner);
    const header &h = header_of(*owner);
    CHECK(h.common.layout_minor == 0);
    CHECK(h.metadata_size == 0);
    CHECK(h.metadata == 0);
    CHECK(h.metadata_head == 0);
    const auto *bytes = static_cast<const std::byte *>(owner->base());
    for (std::size_t i = offsetof(header, metadata_size); i < sizeof(header); ++i)
        CHECK(bytes[i] == std::byte{0});
    CHECK(owner->size() == detail::round_up(std::uint64_t{h.record} + h.record_size, page_size));
    header reference{};
    reference.common = {box_magic,
                        layout_major,
                        layout_minor,
                        0,
                        0x5EED,
                        h.common.create_id,
                        h.common.creator_start,
                        h.common.creator_pidns,
                        h.common.creator_pid,
                        4,
                        0,
                        owner->size()};
    reference.field_count = 2;
    reference.record_size = 32;
    reference.record = 448;
    CHECK(std::memcmp(&reference, owner->base(), sizeof reference) == 0);
    std::vector<std::byte> tail(reference.record - header_size);
    const stored_field table[2] = {{0, 8, kind_int, 3, 0, 0}, {8, 20, kind_bytes, 2, 0, 16}};
    std::memcpy(tail.data(), table, sizeof table);
    CHECK(std::memcmp(tail.data(), bytes + header_size, tail.size()) == 0);
    CHECK(owner->metadata_head() == 0);
    const std::byte doc[1] = {std::byte{0x01}};
    const std::uint64_t generation = owner->generation();
    const auto added = owner->add_metadata(doc, seconds(1.0));
    REQUIRE_FALSE(added);
    CHECK(added.error().code == status::metadata_full);
    CHECK(owner->generation() == generation);
    CHECK(owner->writer_pid() == 0);
    CHECK(owner->metadata_length(1).error().code == status::not_found);
    auto other = handle::open(name, seconds(1.0));
    REQUIRE(other);
    CHECK(other->metadata_head() == 0);
    static_cast<void>(unlink(name));
}

TEST_CASE("segment_status reports a missing name, a running creator and an exited one") {
    const std::string name = unique("status");
    CHECK(segment_status(name).value() == segment_state::missing);
    auto owner = handle::create(name, fields, 32, 1, 4, {});
    REQUIRE(owner);
    CHECK(segment_status(name).value() == segment_state::running);
    // This pid with another start time is a process that has exited and whose pid was reused.
    header_of(*owner).common.creator_start = 1;
    CHECK(segment_status(name).value() == segment_state::creator_exited);
    static_cast<void>(unlink(name));
}

TEST_CASE("segment_status counts an unpublished segment as missing once the wait ends") {
    const std::string name = unique("status-unpublished");
    auto owner = handle::create_unpublished(name, fields, 32, 1, 4, {});
    REQUIRE(owner);
    CHECK(segment_status(name, seconds(0.05)).value() == segment_state::missing);
    REQUIRE(owner->publish());
    CHECK(segment_status(name, seconds(0.05)).value() == segment_state::running);
    static_cast<void>(unlink(name));
}

TEST_CASE("segment_status judges an unknown magic by its creator and refuses another format major") {
    const std::string name = unique("status-format");
    auto owner = handle::create(name, fields, 32, 1, 4, {});
    REQUIRE(owner);
    header_of(*owner).common.magic = 0x3158424445524853;
    CHECK(segment_status(name).value() == segment_state::running);
    header_of(*owner).common.layout_major = 3;
    const auto refused = segment_status(name);
    REQUIRE_FALSE(refused);
    CHECK(refused.error().code == status::layout);
    CHECK((refused.error().found >> 16) == 3);
    static_cast<void>(unlink(name));
}

TEST_CASE("segment_status refuses a name sharedbox does not accept") {
    const auto refused = segment_status("a.b");
    REQUIRE_FALSE(refused);
    CHECK(refused.error().code == status::range);
}

TEST_CASE("segment_status waits for a segment its creator publishes during the wait") {
    const std::string name = unique("status-publishing");
    auto owner = handle::create_unpublished(name, fields, 32, 1, 4, {});
    REQUIRE(owner);
    std::thread publisher([&owner] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        static_cast<void>(owner->publish());
    });
    const auto found = segment_status(name, seconds(2.0));
    publisher.join();
    CHECK(found.value() == segment_state::running);
    static_cast<void>(unlink(name));
}

TEST_CASE("segment_status refuses a wait open would refuse") {
    CHECK(segment_status(unique("status-wait"), seconds(std::nan(""))).error().code == status::range);
    CHECK(segment_status(unique("status-wait"), seconds(-1.0)).error().code == status::range);
    CHECK(segment_status(unique("status-wait"), seconds(1e300)).error().code == status::range);
}

TEST_CASE("a box opens with a max_array field and a record holding one") {
    const std::uint32_t data = 64 + 2048 * 2048 * 2;
    for (const std::uint8_t kind : {kind_max_array, kind_record}) {
        table_builder t;
        if (kind == kind_max_array)
            max_array(t);
        else
            t = around_max_array(kind);
        const std::string name = unique("l3-max-array");
        const field_spec spec[1] = {{0, 0, kind}};
        auto owner = handle::create(name, spec, data, 1, 4, {}, t.span());
        REQUIRE(owner);
        auto other = handle::open(name, seconds(1.0));
        CHECK(other.has_value());
        static_cast<void>(unlink(name));
    }
    for (const std::uint8_t kind : {kind_optional, kind_list}) {
        const table_builder t = around_max_array(kind);
        const field_spec spec[1] = {{0, 0, kind}};
        const auto made = handle::create(unique("l3-max-array-refused"), spec, 2 * data, 1, 4, {}, t.span());
        REQUIRE_FALSE(made);
        CHECK(made.error().code == status::range);
    }
}

TEST_CASE("a max_array value is its shape line and its stored elements") {
    table_builder t;
    t.head(kind_max_array, 0, 128);
    t.put(dl_dtype{1, 32, 1});
    t.put(std::uint8_t{2});
    t.put(std::uint8_t{0});
    t.put(std::uint16_t{0});
    t.put(std::uint64_t{4});
    t.put(std::uint64_t{3});
    const std::string name = unique("l3-max-array-value");
    const field_spec spec[1] = {{0, 0, kind_max_array}};
    auto box = handle::create(name, spec, 128, 1, 4, {}, t.span());
    REQUIRE(box);
    auto value_of = [](std::uint64_t rows, std::uint64_t cols, std::size_t size) {
        std::vector<std::byte> bytes(size);
        const std::uint64_t line[2] = {rows, cols};
        std::memcpy(bytes.data(), line, sizeof line);
        for (std::size_t i = 64; i < size; ++i)
            bytes[i] = static_cast<std::byte>(i);
        return bytes;
    };
    const auto write = [&](const std::vector<std::byte> &bytes) {
        const value v{0, bytes};
        return box->write({&v, 1}, seconds(1.0));
    };
    const std::vector<std::byte> good = value_of(2, 3, 64 + 2 * 3 * 4);
    REQUIRE(write(good).has_value());
    std::vector<std::byte> out(128);
    const auto read = box->read(0, out);
    REQUIRE(read);
    CHECK(std::memcmp(out.data(), good.data(), good.size()) == 0);
    // read_used copies the shape line and the elements in use, and leaves the rest of the buffer alone.
    std::vector<std::byte> used(out.size(), std::byte{0xEE});
    const auto partial = box->read_used(0, used);
    REQUIRE(partial);
    CHECK((partial->len == good.size() && std::memcmp(used.data(), good.data(), good.size()) == 0));
    CHECK(std::all_of(used.begin() + static_cast<std::ptrdiff_t>(good.size()), used.end(),
                      [](std::byte b) { return b == std::byte{0xEE}; }));
    // The split read puts the shape line in head and the elements in use at the start of rest.
    std::array<std::byte, 64> head{};
    std::vector<std::byte> rest(4 * 3 * 4, std::byte{0xEE});
    const auto split = box->read_used(0, head, rest);
    REQUIRE(split);
    CHECK((split->len == good.size() && std::memcmp(head.data(), good.data(), 64) == 0));
    CHECK(std::memcmp(rest.data(), good.data() + 64, good.size() - 64) == 0);
    CHECK(rest[good.size() - 64] == std::byte{0xEE});
    CHECK(box->read_used(0, std::span(head).first(8), rest).error().code == status::range);
    const std::uint64_t generation = box->generation();
    CHECK(write(value_of(2, 3, 64 + 4)).error().code == status::range);
    CHECK(write(value_of(5, 3, 64 + 5 * 3 * 4)).error().code == status::range);
    CHECK(write(value_of(2, 5, 64 + 2 * 5 * 4)).error().code == status::range);
    CHECK(write(value_of(2, 3, 64 + 4 * 3 * 4 + 4)).error().code == status::range);
    CHECK(box->generation() == generation);
    std::vector<std::byte> after(out.size());
    REQUIRE(box->read(0, after));
    CHECK(after == out);
    static_cast<void>(unlink(name));
}

namespace {

template <class T> void put_at(std::vector<std::byte> &bytes, std::size_t offset, T value) {
    std::memcpy(bytes.data() + offset, &value, sizeof value);
}

template <class T> T get_at(const std::vector<std::byte> &bytes, std::size_t offset) {
    T value;
    std::memcpy(&value, bytes.data() + offset, sizeof value);
    return value;
}

// A timed(int) value of 16 bytes: the number, then the timestamp.
std::vector<std::byte> timed_int(std::int64_t number, std::int64_t stamp) {
    std::vector<std::byte> bytes(16);
    put_at(bytes, 0, number);
    put_at(bytes, 8, stamp);
    return bytes;
}

} // namespace

TEST_CASE("a write stamps a timed field's mark under the lock") {
    const table_builder t = timed(kind_int, 8);
    const field_spec spec[1] = {{0, 0, kind_timed}};
    const std::string name = unique("l3-timed");
    auto box = handle::create(name, spec, 16, 1, 4, {}, t.span());
    REQUIRE(box);
    const auto stored = [&] {
        std::vector<std::byte> out(16);
        REQUIRE(box->read(0, out));
        return out;
    };
    for (const bool large : {false, true}) {
        const auto write = [&](const std::vector<std::byte> &bytes) {
            const value v{0, bytes};
            const auto done = large ? box->write_large({&v, 1}, seconds(1.0)) : box->write({&v, 1}, seconds(1.0));
            REQUIRE(done.has_value());
        };
        const std::int64_t before = detail::wall_ns();
        write(timed_int(5, timed_mark));
        const std::int64_t after = detail::wall_ns();
        const std::vector<std::byte> marked = stored();
        CHECK(get_at<std::int64_t>(marked, 0) == 5);
        CHECK((get_at<std::int64_t>(marked, 8) >= before && get_at<std::int64_t>(marked, 8) <= after));
        write(timed_int(6, 123));
        CHECK(get_at<std::int64_t>(stored(), 8) == 123);
    }
    const std::vector<std::byte> mark = timed_int(1, timed_mark);
    const value initial{0, mark};
    const std::int64_t before = detail::wall_ns();
    const std::string initial_name = unique("l3-timed-initial");
    auto created = handle::create(initial_name, spec, 16, 1, 4, {&initial, 1}, t.span());
    REQUIRE(created);
    std::vector<std::byte> out(16);
    REQUIRE(created->read(0, out));
    CHECK((get_at<std::int64_t>(out, 8) >= before && get_at<std::int64_t>(out, 8) <= detail::wall_ns()));
    static_cast<void>(unlink(initial_name));
    static_cast<void>(unlink(name));
}

TEST_CASE("a write stamps the marks a value holds wherever they sit") {
    SUBCASE("a list of timed values") {
        table_builder t;
        t.head(kind_list, 1, 40);
        t.capacity(2);
        t.entry(8, kind_timed, 32);
        t.pad();
        const table_builder inner = timed(kind_int, 8);
        t.bytes.insert(t.bytes.end(), inner.bytes.begin(), inner.bytes.end());
        const field_spec spec[1] = {{0, 0, kind_list}};
        const std::string name = unique("l3-timed-list");
        auto box = handle::create(name, spec, 40, 1, 4, {}, t.span());
        REQUIRE(box);
        const auto write = [&](std::uint32_t length, std::int64_t first, std::int64_t second) {
            std::vector<std::byte> bytes(8 + length * 16);
            put_at(bytes, 0, length);
            put_at(bytes, 16, first);
            if (length > 1)
                put_at(bytes, 32, second);
            const value v{0, bytes};
            REQUIRE(box->write({&v, 1}, seconds(1.0)));
            std::vector<std::byte> out(40);
            REQUIRE(box->read(0, out));
            return out;
        };
        const std::int64_t before = detail::wall_ns();
        std::vector<std::byte> out = write(2, timed_mark, 9);
        std::int64_t stamp = get_at<std::int64_t>(out, 16);
        CHECK((stamp >= before && stamp <= detail::wall_ns()));
        CHECK(get_at<std::int64_t>(out, 32) == 9);
        out = write(2, timed_mark, timed_mark);
        stamp = get_at<std::int64_t>(out, 16);
        CHECK((stamp != timed_mark && get_at<std::int64_t>(out, 32) == stamp));
        static_cast<void>(unlink(name));
    }
    SUBCASE("the values of a dict") {
        table_builder t;
        t.head(kind_dict, 2, 56);
        t.capacity(2);
        t.entry(0, kind_int, 8);
        t.entry(8, kind_timed, 48);
        t.pad();
        const table_builder inner = timed(kind_int, 8);
        t.bytes.insert(t.bytes.end(), inner.bytes.begin(), inner.bytes.end());
        const field_spec spec[1] = {{0, 0, kind_dict}};
        const std::string name = unique("l3-timed-dict");
        auto box = handle::create(name, spec, 56, 1, 4, {}, t.span());
        REQUIRE(box);
        std::vector<std::byte> bytes(32);
        put_at(bytes, 0, std::uint32_t{1});
        put_at(bytes, 24, timed_mark);
        const value v{0, bytes};
        const std::int64_t before = detail::wall_ns();
        REQUIRE(box->write({&v, 1}, seconds(1.0)).has_value());
        std::vector<std::byte> out(56);
        REQUIRE(box->read(0, out));
        CHECK((get_at<std::int64_t>(out, 24) >= before && get_at<std::int64_t>(out, 24) <= detail::wall_ns()));
        static_cast<void>(unlink(name));
    }
    SUBCASE("a present optional in a record") {
        table_builder t;
        t.head(kind_record, 1, 24);
        t.entry(0, kind_optional, 32);
        t.name("a");
        t.pad();
        t.head(kind_optional, 1, 24);
        t.entry(8, kind_timed, 56);
        const table_builder inner = timed(kind_int, 8);
        t.bytes.insert(t.bytes.end(), inner.bytes.begin(), inner.bytes.end());
        const field_spec spec[1] = {{0, 0, kind_record}};
        const std::string name = unique("l3-timed-optional");
        auto box = handle::create(name, spec, 24, 1, 4, {}, t.span());
        REQUIRE(box);
        const auto write = [&](std::uint8_t present) {
            std::vector<std::byte> bytes(24);
            put_at(bytes, 0, present);
            put_at(bytes, 16, timed_mark);
            const value v{0, bytes};
            REQUIRE(box->write({&v, 1}, seconds(1.0)));
            std::vector<std::byte> out(24);
            REQUIRE(box->read(0, out));
            return get_at<std::int64_t>(out, 16);
        };
        const std::int64_t before = detail::wall_ns();
        const std::int64_t present = write(1);
        CHECK((present >= before && present <= detail::wall_ns()));
        CHECK(write(0) == timed_mark);
        static_cast<void>(unlink(name));
    }
    SUBCASE("a union whose tagged member is timed") {
        table_builder t;
        t.head(kind_union, 2, 24);
        t.entry(8, kind_int, 8);
        t.entry(8, kind_timed, 40);
        const table_builder inner = timed(kind_int, 8);
        t.bytes.insert(t.bytes.end(), inner.bytes.begin(), inner.bytes.end());
        const field_spec spec[1] = {{0, 0, kind_union}};
        const std::string name = unique("l3-timed-union");
        auto box = handle::create(name, spec, 24, 1, 4, {}, t.span());
        REQUIRE(box);
        const auto write = [&](std::uint8_t tag) {
            std::vector<std::byte> bytes(24);
            put_at(bytes, 0, tag);
            put_at(bytes, 16, timed_mark);
            const value v{0, bytes};
            REQUIRE(box->write({&v, 1}, seconds(1.0)));
            std::vector<std::byte> out(24);
            REQUIRE(box->read(0, out));
            return get_at<std::int64_t>(out, 16);
        };
        const std::int64_t before = detail::wall_ns();
        const std::int64_t tagged = write(1);
        CHECK((tagged >= before && tagged <= detail::wall_ns()));
        CHECK(write(0) == timed_mark);
        static_cast<void>(unlink(name));
    }
}

TEST_CASE("a write through a duplicated handle stamps a timed field's mark") {
    const table_builder t = timed(kind_int, 8);
    const field_spec spec[1] = {{0, 0, kind_timed}};
    const std::string name = unique("l3-timed-duplicate");
    auto owner = handle::create(name, spec, 16, 1, 4, {}, t.span());
    REQUIRE(owner);
    auto copy = owner->duplicate();
    REQUIRE(copy);
    const std::vector<std::byte> bytes = timed_int(5, timed_mark);
    const value v{0, bytes};
    const std::int64_t before = detail::wall_ns();
    REQUIRE(copy->write({&v, 1}, seconds(1.0)).has_value());
    const std::int64_t after = detail::wall_ns();
    std::vector<std::byte> out(16);
    REQUIRE(owner->read(0, out));
    CHECK((get_at<std::int64_t>(out, 8) >= before && get_at<std::int64_t>(out, 8) <= after));
    static_cast<void>(unlink(name));
}

TEST_CASE("a write stamps a timed that is a tuple member or holds a timed") {
    SUBCASE("a tuple member") {
        table_builder t;
        t.head(kind_tuple, 1, 16);
        t.entry(0, kind_timed, 24);
        const table_builder inner = timed(kind_int, 8);
        t.bytes.insert(t.bytes.end(), inner.bytes.begin(), inner.bytes.end());
        const field_spec spec[1] = {{0, 0, kind_tuple}};
        const std::string name = unique("l3-timed-tuple");
        auto box = handle::create(name, spec, 16, 1, 4, {}, t.span());
        REQUIRE(box);
        const std::vector<std::byte> bytes = timed_int(5, timed_mark);
        const value v{0, bytes};
        const std::int64_t before = detail::wall_ns();
        REQUIRE(box->write({&v, 1}, seconds(1.0)).has_value());
        std::vector<std::byte> out(16);
        REQUIRE(box->read(0, out));
        CHECK((get_at<std::int64_t>(out, 8) >= before && get_at<std::int64_t>(out, 8) <= detail::wall_ns()));
        static_cast<void>(unlink(name));
    }
    SUBCASE("a timed inside a timed") {
        table_builder t;
        t.head(kind_timed, 1, 24);
        t.entry(0, kind_timed, 24);
        const table_builder inner = timed(kind_int, 8);
        t.bytes.insert(t.bytes.end(), inner.bytes.begin(), inner.bytes.end());
        const field_spec spec[1] = {{0, 0, kind_timed}};
        const std::string name = unique("l3-timed-timed");
        auto box = handle::create(name, spec, 24, 1, 4, {}, t.span());
        REQUIRE(box);
        std::vector<std::byte> bytes(24);
        put_at(bytes, 0, std::int64_t{5});
        put_at(bytes, 8, timed_mark);
        put_at(bytes, 16, std::int64_t{77});
        const value v{0, bytes};
        const std::int64_t before = detail::wall_ns();
        REQUIRE(box->write({&v, 1}, seconds(1.0)).has_value());
        std::vector<std::byte> out(24);
        REQUIRE(box->read(0, out));
        CHECK((get_at<std::int64_t>(out, 8) >= before && get_at<std::int64_t>(out, 8) <= detail::wall_ns()));
        CHECK(get_at<std::int64_t>(out, 16) == 77);
        static_cast<void>(unlink(name));
    }
}

TEST_CASE("a box field holding an unknown member reads and refuses a write") {
    // record { a: int32 at 0, b: int at 8 }, whose b becomes an unknown kind of the same span once created.
    table_builder t;
    t.head(kind_record, 2, 16);
    t.entry(0, kind_int32, 4);
    const std::size_t b = t.entry(8, kind_int, 8);
    t.name("a");
    t.name("b");
    t.pad();
    const field_spec spec[1] = {{0, 0, kind_record}};
    const std::string name = unique("l3-unknown-member");
    std::vector<std::byte> bytes(16);
    put_at(bytes, 0, std::int32_t{7});
    put_at(bytes, 8, std::int64_t{9});
    const value initial{0, bytes};
    auto owner = handle::create(name, spec, 16, 1, 4, {&initial, 1}, t.span());
    REQUIRE(owner);
    static_cast<std::byte *>(owner->base())[detail::tail_end(1, 4) + b + offsetof(stored_field, kind)] =
        std::byte{unknown_kind};
    auto other = handle::open(name, seconds(1.0));
    REQUIRE(other);
    std::vector<std::byte> out(16);
    REQUIRE(other->read(0, out));
    CHECK(out == bytes);
    const auto written = other->write({&initial, 1}, seconds(1.0));
    REQUIRE_FALSE(written);
    CHECK(written.error().code == status::range);
    static_cast<void>(unlink(name));
}

TEST_CASE("create refuses a description holding an unknown member kind") {
    table_builder t;
    t.head(kind_record, 2, 16);
    t.entry(0, kind_int32, 4);
    t.entry(8, unknown_kind, 8);
    t.name("a");
    t.name("b");
    t.pad();
    const field_spec spec[1] = {{0, 0, kind_record}};
    const auto created = handle::create(unique("l3-create-unknown-member"), spec, 16, 1, 4, {}, t.span());
    REQUIRE_FALSE(created);
    CHECK(created.error().code == status::range);
}
