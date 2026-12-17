#ifndef PNG_H
#define PNG_H

/* PNG decoder for programs (lib/libpng/png.c): every color type, bit depth 1-16,
 * Adam7; output is RGBA8 (16-bit samples keep the high byte) */

#include <stdint.h>
#include <stddef.h>

enum {
    PNG_OK         =  0,
    PNG_EINVAL     = -1,
    PNG_EINPUT     = -2,   /* truncated input */
    PNG_EFORMAT    = -3,   /* bad PNG structure */
    PNG_ECRC       = -4,   /* chunk CRC mismatch */
    PNG_EUNSUP     = -5,   /* unsupported variant */
    PNG_EOOM       = -6,   /* out of memory */
    PNG_EZLIB      = -7,   /* inflate failed */
    PNG_EBADFILTER = -8    /* bad filter type */
};

typedef struct {
    uint32_t width;
    uint32_t height;
    uint8_t *rgba;   /* width * height * 4 bytes, rows top to bottom, RGBA8 */
} PngImage;

int png_decode(const uint8_t *src, size_t src_size, PngImage *out);
void png_free(PngImage *img);
const char *png_strerror(int code);

#endif
