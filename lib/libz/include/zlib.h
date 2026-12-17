#ifndef INFLATE_H
#define INFLATE_H

/* DEFLATE decompression for programs (lib/libz/zlib.c), one call for a whole
 * buffer: the caller knows (or bounds) the output size. Not the zlib API */

#include <stdint.h>
#include <stddef.h>

enum {
    INFLATE_OK        =  0,
    INFLATE_EINVAL    = -1,
    INFLATE_EINPUT    = -2,
    INFLATE_EOUTPUT   = -3,
    INFLATE_EHUFFMAN  = -4,
    INFLATE_EDATA     = -5,
    INFLATE_ECHECKSUM = -6,
    INFLATE_EDICT     = -7
};

const char *inflate_strerror(int code);

/* RAW DEFLATE (RFC 1951) */
int inflate_raw(const uint8_t *src, size_t src_size,
                uint8_t *dst, size_t dst_capacity,
                size_t *src_used, size_t *dst_used);

/* zlib wrapper (RFC 1950): header + raw DEFLATE + Adler-32 */
int inflate_zlib(const uint8_t *src, size_t src_size,
                 uint8_t *dst, size_t dst_capacity,
                 size_t *src_used, size_t *dst_used);

#endif
