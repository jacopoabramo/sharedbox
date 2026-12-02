// Usage: roundtrip expect|fill|corrupt|break:<rule>|update|update-throws|update-length|stream <type> <name>. Exit
// status 0 when every value matches, 1 on the first that differs, 2 when the box or stream cannot be opened, read
// or written, 3 when check refuses it. corrupt writes a scalars whose bool holds 2 and prints what validate
// returns for it; break:<rule> does the same for an encoded that breaks the rule named. update adds 1 to a
// scalars' count and prints the count it returns; update-throws throws from the change, checks that count is still
// 1 and then writes the values fill writes. update-length makes an encoded update set the length of its str, then
// of its bytes, above the capacity, checks that each returns status::range and stores nothing, and then writes the
// values fill writes.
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
    EXPECT(v.small == -8);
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
    v.small = -8;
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

static bool break_encoded(types::encoded &v, std::string_view rule) {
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
    else
        return false;
    return true;
}

template <class T>
static int run(std::string_view mode, sharedbox::handle &box, int (*validate)(const T *), int (*expect)(const T &),
               void (*fill)(T &)) {
    if (!types::check<T>(box)) {
        std::puts("check refused");
        return 3;
    }
    if (mode == "fill") {
        T value{};
        fill(value);
        return types::write(box, value) ? 0 : 2;
    }
    if constexpr (std::is_same_v<T, types::scalars>) {
        if (mode == "corrupt") {
            T value{};
            fill(value);
            value.flag.byte = 2;
            std::printf("%d\n", validate(&value));
            return types::write(box, value) ? 0 : 2;
        }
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
        if (mode.starts_with("break:")) {
            T value{};
            fill(value);
            if (!break_encoded(value, mode.substr(6)))
                return 2;
            std::printf("%d\n", validate(&value));
            return types::write(box, value) ? 0 : 2;
        }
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

static int check_stream(std::string_view type, const char *name) {
    sharedbox::result<sharedbox::stream> stream = sharedbox::stream::open(name, sharedbox::seconds(5.0));
    if (!stream)
        return 2;
    const bool same = type == "point"      ? types::check<types::point>(*stream)
                      : type == "pair"     ? types::check<types::pair>(*stream)
                      : type == "labelled" ? types::check<types::labelled>(*stream)
                      : type == "tagged"   ? types::check<types::tagged>(*stream)
                                           : types::check<types::cleaned>(*stream);
    std::puts(same ? "check passed" : "check refused");
    return same ? 0 : 3;
}

int main(int argc, char **argv) {
    if (argc != 4)
        return 2;
    const std::string_view mode = argv[1];
    const std::string_view type = argv[2];
    if (mode == "stream")
        return check_stream(type, argv[3]);
    sharedbox::result<sharedbox::handle> box = sharedbox::handle::open(argv[3], sharedbox::seconds(5.0));
    if (!box)
        return 2;
    if (type == "scalars")
        return run<types::scalars>(mode, *box, types::scalars_validate, expect_scalars, fill_scalars);
    if (type == "grid")
        return run<types::grid>(mode, *box, types::grid_validate, expect_grid, fill_grid);
    if (type == "encoded")
        return run<types::encoded>(mode, *box, types::encoded_validate, expect_encoded, fill_encoded);
    return run<types::nested>(mode, *box, types::nested_validate, expect_nested, fill_nested);
}
