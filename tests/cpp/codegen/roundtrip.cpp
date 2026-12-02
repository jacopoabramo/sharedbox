// Usage: roundtrip expect|fill|corrupt|update|update-throws|stream <type> <name>. Exit status 0 when every value
// matches, 1 on the first that differs, 2 when the box or stream cannot be opened, read or written, 3 when check
// refuses it. corrupt writes a scalars whose bool holds 2 and prints what validate returns for it. update adds 1
// to a scalars' count and prints the count it returns; update-throws throws from the change, checks that count is
// still 1 and then writes the values fill writes.
#include <cstdio>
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
    const bool same = type == "point"  ? types::check<types::point>(*stream)
                      : type == "pair" ? types::check<types::pair>(*stream)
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
    return run<types::nested>(mode, *box, types::nested_validate, expect_nested, fill_nested);
}
