/*
 * libdynplug.so: loaded by system/tests/dyntest with dlopen; it needs libdyntest.so
 * (already loaded) and its own data must be relocated
 */
extern int dyn_add(int a, int b);

static int base = 40;
static int (*add)(int, int) = dyn_add;  // a relocated pointer in the data

int plug_value(void) {
    return add(base, 2);
}
