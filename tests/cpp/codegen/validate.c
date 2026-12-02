#include <stdio.h>
#include <string.h>

#include "codegen_types.h"

int main(void) {
    struct scalars value;
    struct grid grid;
    memset(&value, 0, sizeof value);
    printf("%d ", scalars_validate(&value));
    value.flag = 2;
    printf("%d\n", scalars_validate(&value));
    memset(&grid, 0, sizeof grid);
    printf("%d ", grid_validate(&grid));
    grid.mask[1] = 2;
    printf("%d\n", grid_validate(&grid));
    return 0;
}
