#include <stdio.h>
#include <string.h>

#include "codegen_types.h"

int main(void) {
    struct scalars value;
    memset(&value, 0, sizeof value);
    printf("%d ", scalars_validate(&value));
    value.flag = 2;
    printf("%d\n", scalars_validate(&value));
    return 0;
}
