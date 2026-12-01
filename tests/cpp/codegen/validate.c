// Usage: validate scalars|collections. Prints what validate returns for a zeroed value and for each rule broken
// on purpose, each time starting from a zeroed value; scalars does so for a scalars, a grid and then a choices.
#include <stdio.h>
#include <string.h>

#include "codegen_types.h"

static void bad_scalars(void) {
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
}

static void bad_collections(void) {
    struct collections value;
    memset(&value, 0, sizeof value);
    printf("%d ", collections_validate(&value));
    value.points.length = COLLECTIONS_POINTS_CAPACITY + 1;
    printf("%d ", collections_validate(&value));
    memset(&value, 0, sizeof value);
    value.flags.length = COLLECTIONS_FLAGS_CAPACITY + 1;
    printf("%d ", collections_validate(&value));
    memset(&value, 0, sizeof value);
    value.flags.length = 2;
    value.flags.items[1].value = 2;
    printf("%d ", collections_validate(&value));
    memset(&value, 0, sizeof value);
    value.ids.length = COLLECTIONS_IDS_CAPACITY + 1;
    printf("%d ", collections_validate(&value));
    memset(&value, 0, sizeof value);
    value.marks.length = COLLECTIONS_MARKS_CAPACITY + 1;
    printf("%d ", collections_validate(&value));
    memset(&value, 0, sizeof value);
    value.marks.length = 1;
    value.marks.items[0].value = 2;
    printf("%d ", collections_validate(&value));
    memset(&value, 0, sizeof value);
    value.frame.shape[1] = COLLECTIONS_FRAME_MAX_DIM1 + 1;
    printf("%d ", collections_validate(&value));
    memset(&value, 0, sizeof value);
    value.flags.items[3].value = 2;
    printf("%d\n", collections_validate(&value));
}

int main(int argc, char **argv) {
    if (argc != 2)
        return 2;
    if (strcmp(argv[1], "scalars") == 0)
        bad_scalars();
    else
        bad_collections();
    return 0;
}
