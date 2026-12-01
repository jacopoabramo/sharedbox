#include "codegen_types.h"

/* A packed struct would have the alignment 1 and could hold a member at an address unaligned for it. */
_Static_assert(_Alignof(struct scalars) == _Alignof(int64_t), "struct scalars is not aligned for its members");
