/*
 * <types.h> for programs and libraries built with musl (lib/musl/build.mk puts
 * lib/libmyos/compat first). The MyOS headers of kernel/include/shared include
 * <types.h> for the fixed-size integers; kernel/include/shared/types.h defines them
 * itself (uint64_t = unsigned long long), which conflicts with musl's (unsigned
 * long). Here they come from the C library, under the same header guard
 */
#ifndef TYPES_H
#define TYPES_H

#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <sys/types.h>

#endif
