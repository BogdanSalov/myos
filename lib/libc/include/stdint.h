#ifndef LIB_STDINT_H
#define LIB_STDINT_H

/*
 * <stdint.h> of the in-tree C library: the fixed-width types are those of
 * types.h (uint64_t = unsigned long long), so headers written for any C
 * library (libsys's <libsys.h>) agree with the rest of a program
 */
#include <types.h>

#define INT8_MAX    127
#define INT16_MAX   32767
#define INT32_MAX   2147483647
#define INT64_MAX   9223372036854775807LL
#define INT8_MIN    (-INT8_MAX - 1)
#define INT16_MIN   (-INT16_MAX - 1)
#define INT32_MIN   (-INT32_MAX - 1)
#define INT64_MIN   (-INT64_MAX - 1)
#define UINT8_MAX   255
#define UINT16_MAX  65535
#define UINT32_MAX  4294967295U
#define UINT64_MAX  18446744073709551615ULL
#define SIZE_MAX    18446744073709551615UL
#define INTPTR_MAX  9223372036854775807L
#define UINTPTR_MAX 18446744073709551615UL
#define INTMAX_MAX  INT64_MAX
#define INTMAX_MIN  INT64_MIN
#define UINTMAX_MAX UINT64_MAX

typedef int64_t intmax_t;
typedef uint64_t uintmax_t;

#endif
