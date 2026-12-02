// Usage: roundtrip expect|fill|corrupt|level|note|mark|update|update-throws|update-length|stream <type> <name>
// [<field>]. Exit status 0 when every value matches, 1 on the first that differs, 2 when the box or stream cannot
// be opened, read or written, 3 when check refuses it. corrupt writes a scalars whose bool holds 2, a collections
// whose first flag holds 2, a choices whose <field> breaks a rule, or an encoded that breaks the rule named
// <field>, and prints what validate returns for it. level prints the integer a choices' level casts to. note
// prints the length and the bytes of a choices' note, read through value(). mark writes a collections whose
// reading has SBX_TIMED_MARK as its timestamp. update adds 1 to a scalars' count and
// prints the count it returns; update-throws throws from the change, checks that count is still 1 and then writes
// the values fill writes. update-length makes an encoded update set the length of its str, then of its bytes,
// above the capacity, checks that each returns status::range and stores nothing, and then writes the values fill
// writes.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string_view>
#include <type_traits>

#include "codegen_types.h"

namespace types = codegen_types;

#define EXPECT(condition)                                                                                         \
    if (!(condition)) {                                                                                           \
        std::printf("differs: %s\n", #condition);                                                                 \
        return 1;                                                                                                 \
    }

static int expect_scalars(const types::scalars &v) {
    EXPECT(v.flag);
    EXPECT(v.count == -123456789012);
    EXPECT(v.rate == 2.5);
    EXPECT(v.phase.real == 1.5 && v.phase.imag == -2.0);
    EXPECT(v.i8 == -8);
    EXPECT(v.i16 == -1600);
    EXPECT(v.i32 == -320000);
    EXPECT(v.u8 == 200);
    EXPECT(v.u16 == 60000);
    EXPECT(v.u32 == 4000000000u);
    EXPECT(v.u64 == 9223372036854775813ull);
    EXPECT(v.f16 == 0x3E00);
    EXPECT(v.f32 == 0.25f);
    EXPECT(v.c64.real == 0.5f && v.c64.imag == -0.25f);
    EXPECT(v.stamp == 1234567890123);
    return 0;
}

static void fill_scalars(types::scalars &v) {
    v.flag = true;
    v.count = -123456789012;
    v.rate = 2.5;
    v.phase.real = 1.5;
    v.phase.imag = -2.0;
    v.i8 = -8;
    v.i16 = -1600;
    v.i32 = -320000;
    v.u8 = 200;
    v.u16 = 60000;
    v.u32 = 4000000000u;
    v.u64 = 9223372036854775813ull;
    v.f16 = 0x3E00;
    v.f32 = 0.25f;
    v.c64.real = 0.5f;
    v.c64.imag = -0.25f;
    v.stamp = 1234567890123;
}

static int expect_grid(const types::grid &v) {
    for (int i = 0; i < GRID_IMAGE_DIM0; ++i)
        for (int j = 0; j < GRID_IMAGE_DIM1; ++j)
            EXPECT(v.image[i][j] == static_cast<float>(i * 3 + j + 1));
    EXPECT(v.count == 7);
    EXPECT(v.mask[0] && !v.mask[1] && v.mask[2]);
    return 0;
}

static void fill_grid(types::grid &v) {
    for (int i = 0; i < GRID_IMAGE_DIM0; ++i)
        for (int j = 0; j < GRID_IMAGE_DIM1; ++j)
            v.image[i][j] = static_cast<float>(i * 3 + j + 1);
    v.count = 7;
    v.mask[0] = true;
    v.mask[2] = true;
}

static int expect_nested(const types::nested &v) {
    EXPECT(v.point.x == 1.25 && v.point.y == -3);
    EXPECT(v.tagged._0 == -4);
    EXPECT(v.tagged._1.x == 2.5 && v.tagged._1.y == 9);
    return 0;
}

static void fill_nested(types::nested &v) {
    v.point.x = 1.25;
    v.point.y = -3;
    v.tagged._0 = -4;
    v.tagged._1.x = 2.5;
    v.tagged._1.y = 9;
}

static int expect_encoded(const types::encoded &v) {
    using namespace std::string_view_literals;
    EXPECT(v.label_len == 3 && types::label(v) == "abc");
    EXPECT(v.small_ == -8);
    EXPECT(v.medium == -1600);
    EXPECT(types::blob(v) == "\0\xff"sv);
    EXPECT(v.day == 738945);
    EXPECT(v.clock.micros == 49530250000 && v.clock.offset_minutes == 0 &&
           v.clock.flags == (SBX_TIME_NAIVE | SBX_TIME_FOLD));
    EXPECT(v.moment.micros == 1796131800000000 && v.moment.offset_minutes == -300 && v.moment.flags == 0);
    EXPECT(v.span.days == -1 && v.span.seconds == 5 && v.span.microseconds == 7);
    for (int i = 0; i < 16; ++i)
        EXPECT(v.ident[i] == (0x12345678u >> (24 - 8 * (i % 4)) & 0xff));
    EXPECT(types::tagged_name(v) == "xyz" && v.tagged.a == -2 && v.tagged.b == 300);
    types::encoded longer = v;
    longer.label_len = 99;
    EXPECT(types::label(longer).size() == ENCODED_LABEL_CAPACITY);
    return 0;
}

static void fill_encoded(types::encoded &v) {
    v.label_len = 3;
    std::memcpy(v.label, "abc", 3);
    v.small_ = -8;
    v.medium = -1600;
    v.blob_len = 2;
    std::memcpy(v.blob, "\0\xff", 2);
    v.day = 738945;
    v.clock.micros = 49530250000;
    v.clock.flags = SBX_TIME_NAIVE | SBX_TIME_FOLD;
    v.moment.micros = 1796131800000000;
    v.moment.offset_minutes = -300;
    v.span.days = -1;
    v.span.seconds = 5;
    v.span.microseconds = 7;
    for (int i = 0; i < 16; ++i)
        v.ident[i] = static_cast<std::uint8_t>(0x12345678u >> (24 - 8 * (i % 4)));
    v.tagged.name_len = 3;
    std::memcpy(v.tagged.name, "xyz", 3);
    v.tagged.a = -2;
    v.tagged.b = 300;
}

static void corrupt_encoded(types::encoded &v, std::string_view rule) {
    if (rule == "label_len")
        v.label_len = ENCODED_LABEL_CAPACITY + 1;
    else if (rule == "label_utf8") {
        v.label_len = 3;
        std::memcpy(v.label, "\xe9\x74\xe9", 3);
    } else if (rule == "record_len")
        v.tagged.name_len = ENCODED_TAGGED_NAME_CAPACITY + 1;
    else if (rule == "date_low")
        v.day = 0;
    else if (rule == "date_high")
        v.day = 3652060;
    else if (rule == "time_negative")
        v.clock.micros = -1;
    else if (rule == "time_day")
        v.clock.micros = 86400000000;
    else if (rule == "time_flags")
        v.clock.flags = 4 | SBX_TIME_NAIVE;
    else if (rule == "time_naive_offset")
        v.clock.offset_minutes = 60;
    else if (rule == "time_offset") {
        v.clock.flags = 0;
        v.clock.offset_minutes = 1440;
    } else if (rule == "datetime_flags")
        v.moment.flags = 8;
    else if (rule == "datetime_range")
        v.moment.micros = INT64_MAX;
    else if (rule == "datetime_micros_low")
        v.moment.micros = INT64_MIN;
    else if (rule == "datetime_wall_high") {
        v.moment.micros = INT64_C(253402300799999999);
        v.moment.offset_minutes = 60;
    } else if (rule == "datetime_wall_low") {
        v.moment.micros = INT64_C(-62135596800000000);
        v.moment.offset_minutes = -60;
    } else if (rule == "timedelta_days")
        v.span.days = 1000000000;
    else if (rule == "timedelta_seconds")
        v.span.seconds = 86400;
    else if (rule == "timedelta_micros")
        v.span.microseconds = -1;
}

static int expect_choices(const types::choices &v) {
    EXPECT(v.color == types::Color::BLUE);
    EXPECT(v.level == types::Level::HIGH);
    EXPECT(v.access == (CHOICES_ACCESS_READ | CHOICES_ACCESS_WRITE));
    EXPECT(v.mode == types::choices_mode::_4);
    EXPECT(v.maybe.value() != nullptr && v.maybe.value()->x == 1.5 && v.maybe.value()->y == -2);
    EXPECT(v.samples.present == 0 && v.samples.value() == nullptr);
    EXPECT(v.shape.tag == CHOICES_SHAPE_POINT && v.shape.as_point() != nullptr);
    EXPECT(v.shape.as_point()->x == 2.5 && v.shape.as_point()->y == 3);
    EXPECT(v.shape.as_color() == nullptr && v.shape.as_int8() == nullptr);
    EXPECT(v.other.as_color() != nullptr && *v.other.as_color() == types::Color::GREEN);
    EXPECT(v.other.as_point() == nullptr && v.other.as_int8() == nullptr);
    EXPECT(v.pick.color.value() != nullptr && v.pick.color.data == types::Color::RED);
    EXPECT(v.pick.tail == -5);
    EXPECT(v.after == 9);
    EXPECT(v.word.as_str() != nullptr && v.word.as_int8() == nullptr);
    EXPECT(std::string_view(v.word.as_str()->data, v.word.as_str()->data_len) == "hey");
    EXPECT(v.byte.as_int8() != nullptr && *v.byte.as_int8() == -7 && v.byte.as_str() == nullptr);
    EXPECT(v.perms == (CHOICES_PERMS_READ | CHOICES_PERMS_WRITE | 8));
    EXPECT(types::word_str(v) == std::optional<std::string_view>("hey"));
    EXPECT(!types::byte_str(v));
    EXPECT(types::note(v) == std::optional<std::string_view>("ok"));
    return 0;
}

static void fill_choices(types::choices &v) {
    v.color = types::Color::BLUE;
    v.level = types::Level::HIGH;
    v.access = CHOICES_ACCESS_READ | CHOICES_ACCESS_WRITE;
    v.mode = types::choices_mode::_4;
    v.maybe.present = 1;
    v.maybe.data.x = 1.5;
    v.maybe.data.y = -2;
    v.samples.present = 0;
    v.shape.tag = CHOICES_SHAPE_POINT;
    v.shape.point.x = 2.5;
    v.shape.point.y = 3;
    v.other.tag = CHOICES_OTHER_COLOR;
    v.other.color = types::Color::GREEN;
    v.pick.color.present = 1;
    v.pick.color.data = types::Color::RED;
    v.pick.tail = -5;
    v.after = 9;
    v.word.tag = CHOICES_WORD_STR;
    v.word.str.data_len = 3;
    std::memcpy(v.word.str.data, "hey", 3);
    v.byte.tag = CHOICES_BYTE_INT8;
    v.byte.int8 = -7;
    v.perms = CHOICES_PERMS_READ | CHOICES_PERMS_WRITE | 8;
    v.note.present = 1;
    v.note.data.data_len = 2;
    std::memcpy(v.note.data.data, "ok", 2);
}

static void corrupt_scalars(types::scalars &v, std::string_view) { v.flag.byte = 2; }

static void corrupt_choices(types::choices &v, std::string_view field) {
    if (field == "color")
        v.color = static_cast<types::Color>(3);
    else if (field == "level")
        v.level = static_cast<types::Level>(2);
    else if (field == "access")
        v.access = 2;
    else if (field == "mode")
        v.mode = static_cast<types::choices_mode>(6);
    else if (field == "maybe")
        v.maybe.present = 2;
    else if (field == "samples")
        v.samples.present = 2;
    else if (field == "shape")
        v.shape.tag = 3;
    else if (field == "other")
        v.other.color = static_cast<types::Color>(3);
    else if (field == "pick")
        v.pick.color.data = static_cast<types::Color>(3);
    else if (field == "word")
        v.word.str.data_len = 6;
}

static int expect_collections(const types::collections &v) {
    const auto points = types::points(v);
    EXPECT(points.size() == 2);
    EXPECT(points[0].x == 1.5 && points[0].y == -2);
    EXPECT(points[1].x == -0.25 && points[1].y == 7);
    const std::span<const sbx_bool> flags = types::flags(v);
    EXPECT(flags.size() == 3 && flags[0] && !flags[1] && flags[2]);
    const auto ids = types::ids(v);
    EXPECT(ids.size() == 2);
    EXPECT((ids[0] == 3 && ids[1] == -5) || (ids[0] == -5 && ids[1] == 3));
    const auto marks = types::marks(v);
    EXPECT(marks.size() == 2);
    EXPECT(marks[0].key == -300 && marks[0].value && marks[1].key == 12 && !marks[1].value);
    types::collections over = v;
    over.flags.length = COLLECTIONS_FLAGS_CAPACITY + 3;
    EXPECT(types::flags(over).size() == COLLECTIONS_FLAGS_CAPACITY);
    const auto names = types::names(v);
    EXPECT(names.size() == 2);
    EXPECT(std::string_view(names[0].name, names[0].name_len) == "ab");
    EXPECT(names[0].a == 1 && names[0].b == -2);
    EXPECT(std::string_view(names[1].name, names[1].name_len) == "cdefg");
    EXPECT(names[1].a == 3 && names[1].b == 4);
    const auto lookup = types::lookup(v);
    EXPECT(lookup.size() == 2);
    EXPECT(std::string_view(lookup[0].key, lookup[0].key_len) == "hi" && lookup[0].value == 5);
    EXPECT(std::string_view(lookup[1].key, lookup[1].key_len) == "abcde" && lookup[1].value == -6);
    const auto spare = types::spare(v);
    EXPECT(spare && spare->size() == 2 && (*spare)[0] == 4 && (*spare)[1] == -5);
    EXPECT(!types::either_bounded_list(v) && v.either.as_int8() && *v.either.as_int8() == 3);
    const auto words = types::words(v);
    EXPECT(words.size() == 2);
    EXPECT(std::string_view(words[0].value, words[0].value_len) == "ab");
    EXPECT(std::string_view(words[1].value, words[1].value_len) == "cdefg");
    EXPECT(v.reading.value == 2.5 && v.reading.timestamp_ns == 123);
    EXPECT(v.pair._0 == -4 && v.pair._1.value && v.pair._1.timestamp_ns == 456);
    return 0;
}

static void fill_collections(types::collections &v) {
    v.points.length = 2;
    v.points.items[0].x = 1.5;
    v.points.items[0].y = -2;
    v.points.items[1].x = -0.25;
    v.points.items[1].y = 7;
    v.flags.length = 3;
    v.flags.items[0] = true;
    v.flags.items[1] = false;
    v.flags.items[2] = true;
    v.ids.length = 2;
    v.ids.items[0] = 3;
    v.ids.items[1] = -5;
    v.marks.length = 2;
    v.marks.items[0].key = -300;
    v.marks.items[0].value = true;
    v.marks.items[1].key = 12;
    v.marks.items[1].value = false;
    v.names.length = 2;
    v.names.items[0].name_len = 2;
    std::memcpy(v.names.items[0].name, "ab", 2);
    v.names.items[0].a = 1;
    v.names.items[0].b = -2;
    v.names.items[1].name_len = 5;
    std::memcpy(v.names.items[1].name, "cdefg", 5);
    v.names.items[1].a = 3;
    v.names.items[1].b = 4;
    v.lookup.length = 2;
    v.lookup.items[0].key_len = 2;
    std::memcpy(v.lookup.items[0].key, "hi", 2);
    v.lookup.items[0].value = 5;
    v.lookup.items[1].key_len = 5;
    std::memcpy(v.lookup.items[1].key, "abcde", 5);
    v.lookup.items[1].value = -6;
    v.spare.present = 1;
    v.spare.data.length = 2;
    v.spare.data.items[0] = 4;
    v.spare.data.items[1] = -5;
    v.either.tag = COLLECTIONS_EITHER_INT8;
    v.either.int8 = 3;
    v.words.length = 2;
    v.words.items[0].value_len = 2;
    std::memcpy(v.words.items[0].value, "ab", 2);
    v.words.items[1].value_len = 5;
    std::memcpy(v.words.items[1].value, "cdefg", 5);
    v.reading.value = 2.5;
    v.reading.timestamp_ns = 123;
    v.pair._0 = -4;
    v.pair._1.value = true;
    v.pair._1.timestamp_ns = 456;
}

static void corrupt_collections(types::collections &v, std::string_view) { v.flags.items[0].byte = 2; }

template <class T>
static int run(std::string_view mode, sharedbox::handle &box, int (*validate)(const T *), int (*expect)(const T &),
               void (*fill)(T &), void (*corrupt)(T &, std::string_view) = nullptr, std::string_view field = {}) {
    if (!types::check<T>(box)) {
        std::puts("check refused");
        return 3;
    }
    if (mode == "fill") {
        T value{};
        fill(value);
        return types::write(box, value) ? 0 : 2;
    }
    if (mode == "corrupt") {
        if (corrupt == nullptr)
            return 2;
        T value{};
        fill(value);
        corrupt(value, field);
        std::printf("%d\n", validate(&value));
        return types::write(box, value) ? 0 : 2;
    }
    if constexpr (std::is_same_v<T, types::scalars>) {
        if (mode == "update") {
            const sharedbox::result<T> updated = types::update<T>(box, [](T &v) { v.count += 1; });
            if (!updated)
                return 2;
            std::printf("%lld\n", static_cast<long long>(updated->count));
            return 0;
        }
        if (mode == "update-throws") {
            bool thrown = false;
            try {
                (void)types::update<T>(box, [](T &v) {
                    v.count = 99;
                    throw std::runtime_error("refused");
                });
            } catch (const std::runtime_error &) {
                thrown = true;
            }
            EXPECT(thrown);
            const sharedbox::result<T> after = types::read<T>(box);
            if (!after)
                return 2;
            EXPECT(after->count == 1);
            T value{};
            fill(value);
            return types::write(box, value) ? 0 : 2;
        }
    }
    if constexpr (std::is_same_v<T, types::encoded>) {
        if (mode == "update-length") {
            T oversized{};
            fill(oversized);
            oversized.label_len = ENCODED_LABEL_CAPACITY + 1;
            oversized.blob_len = ENCODED_BLOB_CAPACITY + 1;
            const auto values = types::record_values(oversized);
            EXPECT(values[0].bytes.size() == ENCODED_LABEL_CAPACITY);
            EXPECT(values[3].bytes.size() == ENCODED_BLOB_CAPACITY);
            const auto refused = [&](void (*oversize)(T &)) {
                const sharedbox::result<T> updated = types::update<T>(box, oversize);
                return !updated && updated.error().code == sharedbox::status::range;
            };
            EXPECT(refused([](T &v) { v.label_len = ENCODED_LABEL_CAPACITY + 1; }));
            EXPECT(refused([](T &v) { v.blob_len = ENCODED_BLOB_CAPACITY + 1; }));
            const sharedbox::result<T> after = types::read<T>(box);
            if (!after)
                return 2;
            EXPECT(after->label_len == 1 && after->blob_len == 0);
            T value{};
            fill(value);
            return types::write(box, value) ? 0 : 2;
        }
    }
    const sharedbox::result<T> value = types::read<T>(box);
    if (!value)
        return 2;
    EXPECT(validate(&*value) == 0);
    return expect(*value);
}

static int print_level(sharedbox::handle &box) {
    if (!types::check<types::choices>(box)) {
        std::puts("check refused");
        return 3;
    }
    const sharedbox::result<types::choices> value = types::read<types::choices>(box);
    if (!value)
        return 2;
    std::printf("%lld\n", static_cast<long long>(static_cast<std::int64_t>(value->level)));
    return 0;
}

static int print_note(sharedbox::handle &box) {
    if (!types::check<types::choices>(box)) {
        std::puts("check refused");
        return 3;
    }
    const sharedbox::result<types::choices> value = types::read<types::choices>(box);
    if (!value)
        return 2;
    const auto *note = value->note.value();
    if (note == nullptr)
        return 1;
    std::printf("%u %.*s\n", static_cast<unsigned>(note->data_len), static_cast<int>(note->data_len), note->data);
    return 0;
}

static int write_mark(sharedbox::handle &box) {
    if (!types::check<types::collections>(box)) {
        std::puts("check refused");
        return 3;
    }
    const sharedbox::result<types::collections> value = types::read<types::collections>(box);
    if (!value)
        return 2;
    types::collections marked = *value;
    marked.reading.timestamp_ns = SBX_TIMED_MARK;
    return types::write(box, marked) ? 0 : 2;
}

static int check_stream(std::string_view type, const char *name) {
    sharedbox::result<sharedbox::stream> stream = sharedbox::stream::open(name, sharedbox::seconds(5.0));
    if (!stream)
        return 2;
    const bool same = type == "point"      ? types::check<types::point>(*stream)
                      : type == "pair"     ? types::check<types::pair>(*stream)
                      : type == "labelled" ? types::check<types::labelled>(*stream)
                      : type == "tagged"   ? types::check<types::tagged>(*stream)
                      : type == "pick"     ? types::check<types::pick>(*stream)
                      : type == "either"   ? types::check<types::either>(*stream)
                      : type == "burst"    ? types::check<types::burst>(*stream)
                      : type == "reading"  ? types::check<types::reading>(*stream)
                                           : types::check<types::cleaned>(*stream);
    std::puts(same ? "check passed" : "check refused");
    return same ? 0 : 3;
}

int main(int argc, char **argv) {
    if (argc != 4 && argc != 5)
        return 2;
    const std::string_view mode = argv[1];
    const std::string_view type = argv[2];
    if (mode == "stream")
        return check_stream(type, argv[3]);
    sharedbox::result<sharedbox::handle> box = sharedbox::handle::open(argv[3], sharedbox::seconds(5.0));
    if (!box)
        return 2;
    if (mode == "level")
        return print_level(*box);
    if (mode == "note")
        return print_note(*box);
    if (mode == "mark")
        return write_mark(*box);
    if (type == "scalars")
        return run<types::scalars>(mode, *box, types::scalars_validate, expect_scalars, fill_scalars,
                                   corrupt_scalars);
    if (type == "collections")
        return run<types::collections>(mode, *box, types::collections_validate, expect_collections,
                                       fill_collections, corrupt_collections);
    if (type == "grid")
        return run<types::grid>(mode, *box, types::grid_validate, expect_grid, fill_grid);
    if (type == "encoded")
        return run<types::encoded>(mode, *box, types::encoded_validate, expect_encoded, fill_encoded,
                                   corrupt_encoded, argc == 5 ? argv[4] : "");
    if (type == "choices")
        return run<types::choices>(mode, *box, types::choices_validate, expect_choices, fill_choices,
                                   corrupt_choices, argc == 5 ? argv[4] : "");
    return run<types::nested>(mode, *box, types::nested_validate, expect_nested, fill_nested);
}
