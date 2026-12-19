#ifndef LIB_INTTYPES_H
#define LIB_INTTYPES_H

/*
 * <inttypes.h>: printf formats of the <stdint.h> types (64 bit = long long)
 */
#include <stdint.h>

#define PRId8   "d"
#define PRId16  "d"
#define PRId32  "d"
#define PRId64  "lld"
#define PRIi64  "lld"
#define PRIu8   "u"
#define PRIu16  "u"
#define PRIu32  "u"
#define PRIu64  "llu"
#define PRIx32  "x"
#define PRIx64  "llx"
#define PRIX64  "llX"
#define PRIdMAX "lld"
#define PRIuMAX "llu"

#endif
