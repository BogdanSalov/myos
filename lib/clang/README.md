# Native LLVM / Clang for MyOS (initial port)

The optional port uses the same pinned LLVM revision as libc++ and compiler-rt.
The first build requires host CMake, Python 3, Clang (at least the libc++ minimum),
a native host C++ toolchain for TableGen, and sufficient disk space and RAM.
Failed/interrupted builds of this port retain the object directory for a retry
with the same build inputs. Logs: build/ports/clang/configure.log and make.log.

Host-only tests (no LLVM checkout or QEMU required):

    sh test/native-clang-host.sh

    make clang -j4
    make image IMAGE_SIZE=4096
    make run IMAGE_SIZE=4096 MEM=2G

LLVM builds for the existing x86_64-linux-musl compatibility ABI, not a new
target triple. Only X86, Clang, ELF LLD and a small tool set are built.
Subsequent image/USB builds include the cached port.

Layout inside MyOS:

* /system/bin/clang, clang++, ld.lld, llvm-* — commands
* /system/libexec/clang — shared compiler executable
* /system/sdk/ — musl, C++, installed port and MyOS public headers
* /system/sdk/clang/ — Clang builtin headers
* /system/libs/ — all runtime shared libraries, CRT, static archives and link names
* /system/libs/clang/ — compiler-rt resources (under the same library directory)

On FAT, unversioned linker aliases are text linker scripts referring to the
versioned shared libraries, not duplicate ELF binaries. Headers stay in the SDK.

Smoke test on the target (create the source files with the editor or copy them
from this directory):

    clang --version
    ld.lld --version
    clang smoke.c -o smoke
    ./smoke
    clang++ smoke.cpp -o smoke-cxx
    ./smoke-cxx
    clang -static smoke.c -o smoke-static
    ./smoke-static
    clang -c smoke.c -o smoke.o
    llvm-ar rcs libsmoke.a smoke.o
    llvm-readelf -h smoke.o

The launcher supplies the MyOS paths; direct -cc1/-cc1as calls bypass its
driver defaults. Other target triples, sanitizers, LTO validation, native
LLVM self-hosting and comprehensive kernel ABI testing are not part of this
initial port. Response-file options which change link mode or header suppression
are not interpreted by the launcher yet.
