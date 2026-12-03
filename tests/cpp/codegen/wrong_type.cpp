// Must not compile: the header defines no check for int.
#include "codegen_types.h"

bool wrong(const sharedbox::handle &box) { return codegen_types::check<int>(box); }
