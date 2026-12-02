#include <stdio.h>
#include <string.h>

#include "codegen_types.h"

int main(void) {
    struct scalars value;
    struct grid grid;
    struct choices choices;
    memset(&value, 0, sizeof value);
    printf("%d ", scalars_validate(&value));
    value.flag = 2;
    printf("%d\n", scalars_validate(&value));
    memset(&grid, 0, sizeof grid);
    printf("%d ", grid_validate(&grid));
    grid.mask[1] = 2;
    printf("%d\n", grid_validate(&grid));
    memset(&choices, 0, sizeof choices);
    choices.color = COLOR_BLUE;
    choices.mode = CHOICES_MODE_RED;
    printf("%d ", choices_validate(&choices));
    choices.color = COLOR_BLUE + 1;
    printf("%d ", choices_validate(&choices));
    choices.color = COLOR_RED;
    choices.mode = CHOICES_MODE_RED + 1;
    printf("%d\n", choices_validate(&choices));
    choices.mode = CHOICES_MODE_RED;
    choices.perms = CHOICES_PERMS_ADMIN | CHOICES_PERMS_READ;
    printf("%d ", choices_validate(&choices));
    choices.perms = 16;
    printf("%d\n", choices_validate(&choices));
    return 0;
}
