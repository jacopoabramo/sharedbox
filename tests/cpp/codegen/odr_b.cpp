// Writes 1, 2 and 3 to the struct motor of odr_b.h, reads them back and prints them. odr_a.h defines another
// struct motor.
#include <cstdio>

#include "odr_b.h"

namespace types = odr_b;

int run_b(const char *name) {
    sharedbox::result<sharedbox::handle> box = sharedbox::handle::open(name, sharedbox::seconds(5.0));
    if (!box || !types::check<types::motor>(*box))
        return 3;
    types::motor value{};
    value.a = 1;
    value.b = 2;
    value.c = 3;
    if (!types::write(*box, value))
        return 2;
    const sharedbox::result<types::motor> read = types::read<types::motor>(*box);
    if (!read)
        return 2;
    std::printf("%lld %lld %lld\n", static_cast<long long>(read->a), static_cast<long long>(read->b),
                static_cast<long long>(read->c));
    return 0;
}
