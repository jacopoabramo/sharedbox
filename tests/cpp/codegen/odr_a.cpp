// Writes 42 to the struct motor of odr_a.h, reads it back and prints it. odr_b.h defines another struct motor.
#include <cstdio>

#include "odr_a.h"

namespace types = odr_a;

int run_a(const char *name) {
    sharedbox::result<sharedbox::handle> box = sharedbox::handle::open(name, sharedbox::seconds(5.0));
    if (!box || !types::check<types::motor>(*box))
        return 3;
    types::motor value{};
    value.speed = 42;
    if (!types::write(*box, value))
        return 2;
    const sharedbox::result<types::motor> read = types::read<types::motor>(*box);
    if (!read)
        return 2;
    std::printf("%lld\n", static_cast<long long>(read->speed));
    return 0;
}
