/* Native Clang driver: MyOS has no /usr/include or /usr/lib.
 * Keep the SDK headers in /system/sdk and the link files elsewhere.
 * The actual compiler is shared by clang and clang++ even on FAT.
 */
#define _POSIX_C_SOURCE 200809L
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef REAL_CLANG
#define REAL_CLANG "/system/libexec/clang"
#endif
#define SDK "/system/sdk"
#define DEVLIB "/system/libdev"
#define RTDIR "/system/libs/clang"

int main(int argc, char **argv)
{
    const char *name = strrchr(argv[0], '/');
    name = name ? name + 1 : argv[0];
    bool cxx = strcmp(name, "clang++") == 0;
    bool noinc = false, nostd = false, nobuiltin = false, nocxx = false;
    bool static_link = false, static_pie = false, shared = false;
    bool relocatable = false, no_pie = false, compile_only = false;
    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (!strcmp(a, "--")) break;
        if (!strcmp(a, "-cc1") || !strcmp(a, "-cc1as")) {
            execv(REAL_CLANG, argv);
            perror(REAL_CLANG);
            return 127;
        }
        if (!strcmp(a, "-nostdinc")) noinc = true;
        if (!strcmp(a, "-nostdlibinc")) nostd = true;
        if (!strcmp(a, "-nobuiltininc")) nobuiltin = true;
        if (!strcmp(a, "-nostdinc++")) nocxx = true;
        if (!strcmp(a, "-static")) static_link = true;
        if (!strcmp(a, "-static-pie")) static_pie = true;
        if (!strcmp(a, "-shared")) shared = true;
        if (!strcmp(a, "-r")) relocatable = true;
        if (!strcmp(a, "-no-pie") || !strcmp(a, "-nopie")) no_pie = true;
        if (!strcmp(a, "-pie")) no_pie = false;
        if (!strcmp(a, "-c") || !strcmp(a, "-S") || !strcmp(a, "-E") ||
            !strcmp(a, "-M") || !strcmp(a, "-MM") || !strcmp(a, "-fsyntax-only"))
            compile_only = true;
    }

    char **args = calloc((size_t)argc + 48, sizeof(*args));
    if (!args) { perror("clang"); return 1; }
    size_t n = 0;
#define ADD(s) (args[n++] = (char *)(s))
    ADD(REAL_CLANG);
    ADD("--start-no-unused-arguments");
    ADD("--no-default-config");
    ADD("--target=x86_64-linux-musl");
    if (cxx) ADD("--driver-mode=g++");
    ADD("--sysroot=/system");
    ADD("--gcc-toolchain=" DEVLIB);
    ADD("-B" DEVLIB);
    ADD("-L" DEVLIB);
    ADD("-L/system/libs");
    ADD("-resource-dir=" RTDIR);
    ADD("--rtlib=compiler-rt");
    ADD("--unwindlib=libunwind");
    ADD("-stdlib=libc++");
    ADD("--ld-path=/system/bin/ld.lld");
    /* The C++ driver adds its headers before these internal C include paths.
     * Explicit internal paths keep Clang's builtin headers in the SDK,
     * separate from the compiler-rt archives in its resource directory.
     */
    ADD("-nostdlibinc");
    ADD("-nobuiltininc");
    if (!noinc && !nocxx)
        ADD("-stdlib++-isystem" SDK "/c++/v1");
    if (!noinc && !nobuiltin) {
        ADD("-Xclang"); ADD("-internal-isystem");
        ADD("-Xclang"); ADD(SDK "/clang");
    }
    if (!noinc && !nostd) {
        ADD("-Xclang"); ADD("-internal-isystem");
        ADD("-Xclang"); ADD(SDK);
    }
    if (!compile_only && !shared && !relocatable) {
        if (!static_link && !static_pie)
            ADD("-Wl,-dynamic-linker,/system/libs/ld-musl-x86_64.so.1");
        if (!static_pie && (static_link || no_pie))
            ADD("-Wl,--image-base=0x800000");
    }
    ADD("--end-no-unused-arguments");
    for (int i = 1; i < argc; ++i) ADD(argv[i]);
    args[n] = NULL;
    execv(REAL_CLANG, args);
    perror(REAL_CLANG);
    free(args);
    return 127;
}
