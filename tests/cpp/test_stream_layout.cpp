// Format 2.0 of a stream: the header, the offsets open computes, and refusing a segment of another
// kind.
#include <doctest/doctest.h>
#include <sharedbox/sharedbox.hpp>

#include "stream_shape.hpp"
#include "table_builder.hpp"
#include "unique.hpp"

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>

using namespace sharedbox;

namespace {

// A uint8 array of n bytes: an item aligned to 64.
table_builder bytes_array(std::uint64_t n) {
    table_builder t;
    t.head(kind_array, 0, static_cast<std::uint32_t>(n));
    t.put(dl_dtype{1, 8, 1});
    t.put(std::uint8_t{1});
    t.put(std::uint8_t{0});
    t.put(std::uint16_t{0});
    t.put(n);
    t.pad();
    return t;
}

// A uint16 array of at most 4 x 3 elements, its shape stored with each value.
table_builder max_array_item() {
    table_builder t;
    t.head(kind_max_array, 0, 128);
    t.put(dl_dtype{1, 16, 1});
    t.put(std::uint8_t{2});
    t.put(std::uint8_t{0});
    t.put(std::uint16_t{0});
    t.put(std::uint64_t{4});
    t.put(std::uint64_t{3});
    return t;
}

stream_header &header_of(const stream &s) { return *static_cast<stream_header *>(s.base()); }

status open_status(const std::string &name) {
    const auto opened = stream::open(name, seconds(0.2));
    return opened ? status::ok : opened.error().code;
}

} // namespace

TEST_CASE("a new stream is format 2.0, and opens with the same shape") {
    const std::string name = unique("stream-new");
    auto made = stream::create(name, {}, entry_of(kind_int, 8), 4, 2, 0x5EED);
    REQUIRE(made);
    const stream_header &h = header_of(*made);
    CHECK(h.common.magic == stream_magic);
    CHECK(h.common.layout_major == layout_major);
    CHECK(h.common.layout_minor == 0);
    CHECK(h.common.waiter_slots == 3);
    CHECK(h.slot_size == 64);
    CHECK((h.item.offset == 0 && h.item.size == 8 && h.item.kind == kind_int && h.item.align_log2 == 3));
    CHECK((h.item.reserved == 0 && h.item.extra == 0));
    auto opened = stream::open(name, seconds(1.0));
    REQUIRE(opened);
    CHECK(opened->create_id() == made->create_id());
    CHECK(opened->schema_hash() == 0x5EED);
    CHECK(opened->capacity() == 4);
    CHECK(opened->max_readers() == 2);
    CHECK(opened->item_size() == 8);
    CHECK(opened->item_type().kind() == kind_int);
    static_cast<void>(unlink(name));
}

TEST_CASE("open computes the reader table, slots and types offsets") {
    const std::string name = unique("stream-computed");
    auto made = stream::create(name, {}, entry_of(kind_int, 8), 4, 3, 1);
    REQUIRE(made);
    auto sender = made->sender();
    auto reader = made->reader(read_mode::lossless, start_at::oldest);
    REQUIRE((sender && reader));
    const std::int64_t value = 7;
    REQUIRE(sender->send(std::as_bytes(std::span{&value, 1}), seconds(1.0)));
    std::int64_t got = 0;
    REQUIRE(reader->receive(std::as_writable_bytes(std::span{&got, 1}), seconds(1.0)));
    CHECK(got == value);
    const auto *bytes = static_cast<const std::byte *>(made->base());
    for (std::size_t i = 96; i < 104; ++i)
        CHECK(bytes[i] == std::byte{0});
    for (std::size_t i = 108; i < 112; ++i)
        CHECK(bytes[i] == std::byte{0});
    std::uint64_t first_seq = 0;
    std::memcpy(&first_seq, bytes + 576, sizeof first_seq);
    CHECK(first_seq != 0);
    const auto opened = stream::open(name, seconds(1.0));
    REQUIRE(opened);
    CHECK(opened->capacity() == 4);
    static_cast<void>(unlink(name));
}

TEST_CASE("a stream without metadata keeps its metadata bytes zero") {
    const std::string name = unique("stream-no-meta");
    auto made = stream::create(name, {}, entry_of(kind_int, 8), 4, 2, 1);
    REQUIRE(made);
    const stream_header &h = header_of(*made);
    CHECK(h.metadata_size == 0);
    CHECK(h.metadata == 0);
    CHECK(h.metadata_head == 0);
    CHECK(h.common.size == detail::round_up(shape_of(h).types + h.types_size, page_size));
    CHECK(made->size() == h.common.size);
    CHECK(made->metadata_head() == 0);
    static_cast<void>(unlink(name));
}

TEST_CASE("a stream of float32 items opens") {
    const std::string name = unique("stream-float32");
    auto made = stream::create(name, {}, entry_of(kind_float32, 4), 4, 2, 0x5EED);
    REQUIRE(made);
    auto opened = stream::open(name, seconds(1.0));
    REQUIRE(opened);
    CHECK(opened->item_size() == 4);
    CHECK(opened->item_type().kind() == kind_float32);
    static_cast<void>(unlink(name));
}

TEST_CASE("an item aligned to 64 bytes starts 64 bytes into its slot") {
    const std::string name = unique("stream-align");
    const table_builder t = bytes_array(32);
    auto made = stream::create(name, t.span(), entry_of(kind_array, 0), 4, 2, 1);
    REQUIRE(made);
    // 64 for the seq and padding, 32 for the item, rounded up to 64.
    CHECK(header_of(*made).slot_size == 128);
    static_cast<void>(unlink(name));
}

TEST_CASE("a stream opened as a box, and a box as a stream, is a kind mismatch naming what was found") {
    const std::string stream_name = unique("stream-as-box");
    auto st = stream::create(stream_name, {}, entry_of(kind_int, 8), 4, 2, 1);
    REQUIRE(st);
    const auto as_box = handle::open(stream_name, seconds(0.2));
    REQUIRE_FALSE(as_box);
    CHECK(as_box.error().code == status::kind_mismatch);
    CHECK(as_box.error().found == stream_magic);

    const std::string box_name = unique("box-as-stream");
    constexpr field_spec fields[1] = {{0, 8, kind_int}};
    auto box = handle::create(box_name, fields, 8, 1, 4, {});
    REQUIRE(box);
    const auto as_stream = stream::open(box_name, seconds(0.2));
    REQUIRE_FALSE(as_stream);
    CHECK(as_stream.error().code == status::kind_mismatch);
    CHECK(as_stream.error().found == box_magic);
    static_cast<void>(unlink(stream_name));
    static_cast<void>(unlink(box_name));
}

TEST_CASE("a stream header that does not match its mapping is refused") {
    const std::string name = unique("stream-forged");
    auto made = stream::create(name, {}, entry_of(kind_int, 8), 4, 2, 1);
    REQUIRE(made);
    stream_header &h = header_of(*made);
    const auto with = [&](auto &field, auto bad) {
        const auto saved = field;
        field = bad;
        const status rc = open_status(name);
        field = saved;
        return rc;
    };
    CHECK(open_status(name) == status::ok);
    CHECK(with(h.capacity, std::uint64_t{1}) == status::corrupt);
    CHECK(with(h.slot_size, std::uint64_t{63}) == status::corrupt);
    CHECK(with(h.slot_size, std::uint64_t{128}) == status::corrupt);
    CHECK(with(h.max_readers, std::uint32_t{0}) == status::corrupt);
    CHECK(with(h.common.waiter_slots, std::uint16_t{2}) == status::corrupt);
    CHECK(with(h.types_size, std::uint32_t{4}) == status::corrupt);
    CHECK(with(h.item, entry_of(13, 8)) == status::corrupt);
    CHECK(with(h.item.offset, 8u) == status::corrupt);
    CHECK(with(h.common.layout_major, std::uint16_t{3}) == status::layout);
    static_cast<void>(unlink(name));
}

// Creates a stream of item and sends 7, then lets forge change the segment as a newer writer would have
// made it; open and from_capsule take the stream, a reader receives the 7, and a sender is refused.
template <class Forge>
void check_opaque_item(const std::string &name, std::span<const std::byte> types, const stored_field &item,
                       Forge forge) {
    auto made = stream::create(name, types, item, 4, 2, 1);
    REQUIRE(made);
    auto sender = made->sender();
    REQUIRE(sender);
    const std::int64_t value = 7;
    REQUIRE(sender->send(std::as_bytes(std::span{&value, 1}), seconds(1.0)));
    forge(*made);
    auto opened = stream::open(name, seconds(1.0));
    REQUIRE(opened);
    auto reader = opened->reader(read_mode::lossless, start_at::oldest);
    REQUIRE(reader);
    std::int64_t got = 0;
    REQUIRE(reader->receive(std::as_writable_bytes(std::span{&got, 1}), seconds(1.0)));
    CHECK(got == value);
    const auto refused = opened->sender();
    REQUIRE_FALSE(refused);
    CHECK(refused.error().code == status::range);
    auto copy = opened->duplicate();
    REQUIRE(copy);
    sbx_handle *capsule = std::move(*copy).to_capsule();
    REQUIRE(capsule != nullptr);
    {
        auto taken = stream::from_capsule(capsule);
        CHECK(taken.has_value());
        if (!taken)
            capsule->release(capsule);
    }
    delete capsule;
    static_cast<void>(unlink(name));
}

TEST_CASE("a stream whose item is or holds a kind this header does not know opens and refuses a sender") {
    SUBCASE("the item") {
        check_opaque_item(unique("stream-opaque"), {}, entry_of(kind_int, 8),
                          [](stream &s) { header_of(s).item.kind = unknown_kind; });
    }
    SUBCASE("a member of the item") {
        table_builder record;
        record.head(kind_record, 1, 8);
        const std::size_t member = record.entry(0, kind_int, 8);
        record.name("a");
        record.pad();
        check_opaque_item(unique("stream-opaque-member"), record.span(), entry_of(kind_record, 0),
                          [member](stream &s) {
                              static_cast<std::byte *>(
                                  s.base())[shape_of(header_of(s)).types + member + offsetof(stored_field, kind)] =
                                  std::byte{unknown_kind};
                          });
    }
}

TEST_CASE("create refuses a stream it cannot lay out") {
    const std::string name = unique("stream-refused");
    const auto refused = [&](const stored_field &entry, std::uint64_t capacity, std::uint32_t readers,
                             std::span<const std::byte> types = {}) {
        const auto made = stream::create(name, types, entry, capacity, readers, 1);
        return made ? status::ok : made.error().code;
    };
    CHECK(refused(entry_of(kind_int, 8), 1, 2) == status::range);
    CHECK(refused(entry_of(kind_int, 8), 4, 0) == status::range);
    CHECK(refused(entry_of(kind_int, 8), 4, max_stream_readers + 1) == status::range);
    CHECK(refused(entry_of(13, 8), 4, 2) == status::range);
    CHECK(refused(entry_of(kind_int, 8, 8), 4, 2) == status::range);
    table_builder unknown_member;
    unknown_member.head(kind_record, 1, 8);
    unknown_member.entry(0, unknown_kind, 8);
    unknown_member.name("a");
    unknown_member.pad();
    CHECK(refused(entry_of(kind_record, 0), 4, 2, unknown_member.span()) == status::range);
    const table_builder big = bytes_array(std::uint64_t{1} << 20);
    CHECK(refused(entry_of(kind_array, 0), std::uint64_t{1} << 30, 2, big.span()) == status::range);
    const auto bad_name = stream::create("bad.name", {}, entry_of(kind_int, 8), 4, 2, 1);
    CHECK(bad_name.error().code == status::range);
}

TEST_CASE("a ring that ends past 4 GiB passes the geometry check") {
    stream_header h{};
    h.capacity = 160;
    h.slot_size = std::uint64_t{32} << 20;
    h.max_readers = 8;
    h.common.waiter_slots = 9;
    detail::stream_shape shape;
    REQUIRE(detail::stream_shape_of(h.capacity, h.slot_size, h.max_readers, 0, shape));
    CHECK(shape.size > std::uint64_t{4} << 30);
    CHECK(detail::stream_layout::check_geometry(h, shape.size) == status::ok);
}

TEST_CASE("a stream mapping smaller than a page is refused before its header is read") {
    const auto small = std::make_unique<std::byte[]>(64);
    const auto opened = detail::open_header<detail::stream_layout>(small.get(), 64);
    REQUIRE_FALSE(opened);
    CHECK(opened.error().code == status::corrupt);
}

TEST_CASE("a stream of a max_array item is created at the current layout and opens") {
    const std::string name = unique("stream-max-array");
    const table_builder t = max_array_item();
    auto made = stream::create(name, t.span(), entry_of(kind_max_array, 0), 4, 2, 0x5EED);
    REQUIRE(made);
    const stream_header &h = header_of(*made);
    CHECK(h.common.layout_minor == layout_minor);
    CHECK(h.slot_size == detail::round_up(detail::item_start(64) + 128, 64));
    CHECK((h.item.size == 128 && h.item.align_log2 == 6 && h.item.extra == 0));
    auto opened = stream::open(name, seconds(1.0));
    REQUIRE(opened);
    CHECK(opened->item_type().kind() == kind_max_array);
    static_cast<void>(unlink(name));
}

TEST_CASE("a sent item's mark is stamped before it is published") {
    const std::string name = unique("stream-timed");
    const table_builder t = timed(kind_int, 8);
    auto made = stream::create(name, t.span(), entry_of(kind_timed, 0), 4, 2, 0x5EED);
    REQUIRE(made);
    auto sender = made->sender();
    REQUIRE(sender);
    auto reader = made->reader(read_mode::lossless, start_at::oldest);
    REQUIRE(reader);
    const auto send = [&](std::int64_t stamp) {
        std::byte item[16] = {};
        std::memcpy(item + 8, &stamp, sizeof stamp);
        REQUIRE(sender->send(item, seconds(1.0)));
    };
    const auto receive = [&] {
        std::byte item[16] = {};
        REQUIRE(reader->receive(item, seconds(1.0)));
        std::int64_t stamp = 0;
        std::memcpy(&stamp, item + 8, sizeof stamp);
        return stamp;
    };
    const std::int64_t before = detail::wall_ns();
    send(timed_mark);
    send(77);
    const std::int64_t first = receive();
    const std::int64_t second = receive();
    const std::int64_t after = detail::wall_ns();
    CHECK((first >= before && first <= after));
    CHECK(second == 77);
    static_cast<void>(unlink(name));
}
