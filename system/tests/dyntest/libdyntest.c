/*
 * libdyntest.so: a shared library for system/tests/dyntest (installed in /system/libs,
 * found by the dynamic linker's default path). Data, TLS, a constructor and
 * memory from malloc shared with the program
 */
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

int dyn_counter = 5;            // the program reads and writes it (GOT / copy relocation)
__thread int dyn_tls = 7;       // TLS of a library: a block per thread
static int ctor_value;

__attribute__((constructor)) static void dyn_init(void) {
    ctor_value = 42;
}

int dyn_ctor_value(void) {
    return ctor_value;
}

int dyn_add(int a, int b) {
    return a + b;
}

int dyn_get_counter(void) {
    return dyn_counter;
}

int *dyn_tls_addr(void) {
    return &dyn_tls;
}

// The program frees the string: one malloc for everybody (libc.so)
char *dyn_upper(const char *s) {
    char *r = strdup(s);
    for(char *c = r; c && *c; c++)
        *c = toupper((unsigned char) *c);
    return r;
}
