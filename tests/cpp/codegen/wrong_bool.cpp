// Must not compile: a boolean member takes only a bool.
#include "codegen_types.h"

void wrong(scalars &value) { value.flag = 7; }
