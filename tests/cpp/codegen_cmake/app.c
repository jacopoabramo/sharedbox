#include "app_types.h"

int main(void) {
    struct settings value = {0};
    return settings_validate(&value);
}
