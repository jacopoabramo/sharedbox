// Must not compile: an enum member takes only its enumerators.
#include "codegen_types.h"

void wrong(codegen_types::choices &value) { value.color = 1; }
