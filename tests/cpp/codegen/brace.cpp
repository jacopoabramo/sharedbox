// Brace initialisation fills the members in the order the Python class declares them.
#include "codegen_types.h"

constexpr codegen_types::spaced value{1, 2, 3};
static_assert(value.a == 1 && value.b == 2 && value.c == 3);
