#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <sharedbox/codegen.h>

/* Reads one line of hex digits per sample from stdin and prints 1 when sbx_utf8_valid accepts its bytes, else 0.
 */
int main(void) {
    char line[160];
    while (fgets(line, sizeof line, stdin) != NULL) {
        unsigned char bytes[80];
        uint32_t n = 0;
        for (const char *p = line; isxdigit((unsigned char)p[0]) && isxdigit((unsigned char)p[1]); p += 2) {
            const char pair[3] = {p[0], p[1], '\0'};
            bytes[n++] = (unsigned char)strtoul(pair, NULL, 16);
        }
        printf("%d\n", sbx_utf8_valid((const char *)bytes, n));
    }
    return 0;
}
