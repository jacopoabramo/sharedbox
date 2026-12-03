// Usage: odr_main <box of odr_a.h> <box of odr_b.h>. Exit status 0 when both boxes are written and read back, 2
// when a box cannot be opened, read or written, 3 when check refuses it.
int run_a(const char *name);
int run_b(const char *name);

int main(int argc, char **argv) {
    if (argc != 3)
        return 2;
    const int a = run_a(argv[1]);
    return a != 0 ? a : run_b(argv[2]);
}
