/*
 * dyntest: a dynamically linked musl program. The kernel loads it and its
 * interpreter (PT_INTERP /system/libs/ld-musl-x86_64.so.1 = musl's libc.so); the
 * linker maps libc and libdyntest.so (/system/libs, its only default path) with mmap,
 * relocates them and runs the constructors. Checks calls both ways, data, TLS of the
 * program and of a library (also in a new thread), dlopen/dlsym/dladdr, the
 * auxiliary vector, fork + exec of a dynamic program and PNG decoding (libimage →
 * libpng16.so.16 → libz.so.1).
 * Prints "dyntest: N failed" (systest looks for "dyntest: 0 failed")
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dlfcn.h>
#include <pthread.h>
#include <sys/auxv.h>
#include <sys/wait.h>
#include <image.h>

extern int dyn_counter;
extern __thread int dyn_tls;
int dyn_ctor_value(void);
int dyn_add(int a, int b);
int dyn_get_counter(void);
int *dyn_tls_addr(void);
char *dyn_upper(const char *s);

static int failed;
static __thread int main_tls = 3;

static void check(const char *what, int ok) {
    if(!ok) {
        printf("FAIL %s\n", what);
        failed++;
    }
}

static int cmp_int(const void *a, const void *b) {
    return *(const int *) a - *(const int *) b;
}

static void *thread_fn(void *arg) {
    (void) arg;
    // A new thread gets the initial values, not the main thread's
    int ok = dyn_tls == 7 && main_tls == 3 && dyn_tls_addr() == &dyn_tls;
    dyn_tls = 100;
    main_tls = 200;
    return (void *) (long) ok;
}

static void test_image(void) {
    // 3x2 RGBA8: row 0 filter None, row 1 filter Sub
    static const unsigned char png[] = {
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
        0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x02, 0x08, 0x06, 0x00, 0x00, 0x00, 0x9d, 0x74, 0x66,
        0x1a, 0x00, 0x00, 0x00, 0x1b, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0x63, 0xf8, 0xcf, 0xc0, 0xf0,
        0x1f, 0x08, 0x1b, 0x40, 0x14, 0x23, 0x97, 0x88, 0x9c, 0x06, 0x23, 0x10, 0x30, 0x01, 0x01, 0x00,
        0x5e, 0xeb, 0x04, 0xee, 0x8a, 0x76, 0x6f, 0x2e, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44,
        0xae, 0x42, 0x60, 0x82
    };
    static const unsigned char want[24] = {
        255, 0, 0, 255, 0, 255, 0, 128, 0, 0, 255, 0,
        10, 20, 30, 40, 11, 21, 31, 41, 13, 23, 33, 43
    };
    image_t img;
    check("png: 3x2 RGBA with filters", image_decode_png(png, sizeof(png), &img) == IMAGE_OK && img.width == 3 &&
          img.height == 2 && memcmp(img.rgba, want, sizeof(want)) == 0);
    image_free(&img);
    unsigned char broken[sizeof(png)];
    memcpy(broken, png, sizeof(png));
    broken[50] ^= 0x40;     // inside IDAT: its CRC no longer matches
    check("png: chunk CRC is checked", image_decode_png(broken, sizeof(broken), &img) == IMAGE_EDATA && !img.rgba);
    // Written, then read back: the middle column of rows four pixels apart
    static const uint32_t xrgb[] = {1, 0x112233, 3, 4, 5, 0xFF8001, 7, 8};
    static const unsigned char rgba[] = {0x11, 0x22, 0x33, 0xFF, 0xFF, 0x80, 0x01, 0xFF};
    unsigned char file[256];
    FILE *f = tmpfile();
    int written = f && image_write_png(f, xrgb + 1, 1, 2, 4) == IMAGE_OK;
    if(f)
        rewind(f);
    size_t size = written ? fread(file, 1, sizeof(file), f) : 0;
    check("png: a written file", image_decode_png(file, size, &img) == IMAGE_OK && img.width == 1 &&
          img.height == 2 && memcmp(img.rgba, rgba, sizeof(rgba)) == 0);
    image_free(&img);
    if(f)
        fclose(f);
    check("png: a truncated file", image_decode_png(png, 60, &img) == IMAGE_EINPUT && !img.rgba);
}

int main(int argc, char **argv) {
    if(argc > 1 && strcmp(argv[1], "code") == 0)
        return dyn_add(3, 4);   // exit code 7, nothing printed
    if(argc > 1 && strcmp(argv[1], "child") == 0) {
        printf("dyntest child %d\n", dyn_add(20, 22));
        return 0;
    }

    check("call into a library", dyn_add(2, 3) == 5);
    check("constructor of a library", dyn_ctor_value() == 42);
    check("library data from the program", dyn_counter == 5);
    dyn_counter = 9;
    check("program writes library data", dyn_get_counter() == 9);

    // TLS: the program's (static TLS) and the library's
    check("TLS initial values", main_tls == 3 && dyn_tls == 7);
    dyn_tls = 8;
    main_tls = 4;
    check("TLS address from the library", dyn_tls_addr() == &dyn_tls && *dyn_tls_addr() == 8);
    pthread_t t;
    void *res = NULL;
    int pc = pthread_create(&t, NULL, thread_fn, NULL);
    check("pthread_create", pc == 0);
    if(pc == 0) {
        pthread_join(t, &res);
        check("TLS in a new thread", res == (void *) 1L);
    }
    check("TLS of the main thread kept", dyn_tls == 8 && main_tls == 4);

    // libc calls back into the program; malloc shared with the library
    int v[5] = { 4, 1, 5, 2, 3 };
    qsort(v, 5, sizeof(int), cmp_int);
    check("qsort calls back", v[0] == 1 && v[4] == 5);
    char *u = dyn_upper("myos");
    check("malloc in a library, free in the program", u && strcmp(u, "MYOS") == 0);
    free(u);
    errno = 0;
    check("errno (TLS of libc)", open("/no/such/file", O_RDONLY) < 0 && errno == ENOENT);

    // The auxiliary vector: AT_BASE is the dynamic linker = libc.so
    unsigned long base = getauxval(AT_BASE);
    check("AT_BASE", base != 0);
    Dl_info info;
    check("dladdr: printf is in the linker (libc.so)",
          dladdr((void *) printf, &info) && (unsigned long) info.dli_fbase == base);
    check("AT_ENTRY in the program", dladdr((void *) getauxval(AT_ENTRY), &info) &&
          (unsigned long) info.dli_fbase != base);

    // dlopen: a library that needs libdyntest.so (already there)
    void *h = dlopen("libdynplug.so", RTLD_NOW);
    check("dlopen libdynplug.so", h != NULL);
    if(h == NULL)
        printf("  dlerror: %s\n", dlerror());
    if(h) {
        int (*plug)(void) = (int (*)(void)) dlsym(h, "plug_value");
        check("dlsym + call", plug && plug() == 42);
        check("dlsym of a dependency gives the same function",
              dlsym(RTLD_DEFAULT, "dyn_add") == (void *) dyn_add);
        check("dlclose", dlclose(h) == 0);
    }
    check("dlopen of a missing library fails", dlopen("libnothere.so", RTLD_NOW) == NULL && dlerror() != NULL);

    test_image();

    // fork + exec of a dynamic program, output through a pipe
    int p[2];
    if(pipe(p) == 0) {
        fflush(stdout);
        pid_t pid = fork();
        if(pid == 0) {
            dup2(p[1], 1);
            close(p[0]);
            close(p[1]);
            execl(argv[0], argv[0], "child", (char *) NULL);
            _exit(99);
        }
        close(p[1]);
        char buf[64] = "";
        int got = 0, k;
        while(got < (int) sizeof(buf) - 1 && (k = read(p[0], buf + got, sizeof(buf) - 1 - got)) > 0)
            got += k;
        buf[got] = 0;
        close(p[0]);
        int status = -1;
        waitpid(pid, &status, 0);
        check("fork + exec of a dynamic program", WIFEXITED(status) && WEXITSTATUS(status) == 0 &&
              strcmp(buf, "dyntest child 42\n") == 0);
    }

    printf("dyntest: %d failed\n", failed);
    return failed != 0;
}
