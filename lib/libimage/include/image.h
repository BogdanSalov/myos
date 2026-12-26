#ifndef IMAGE_H
#define IMAGE_H

/* Pictures (lib/libimage). Decode one into RGBA8 pixels. PNG through libpng: every color
 * type and bit depth, Adam7. The file's gamma is not applied; of 16-bit samples the
 * high byte is kept */

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

enum {
    IMAGE_OK      =  0,
    IMAGE_EINVAL  = -1,
    IMAGE_EFORMAT = -2,   /* not a picture of this format */
    IMAGE_EDATA   = -3,   /* corrupt data */
    IMAGE_EINPUT  = -4,   /* truncated input */
    IMAGE_ESIZE   = -5,   /* over IMAGE_MAX_DIM or IMAGE_MAX_PIXELS */
    IMAGE_ENOMEM  = -6,
    IMAGE_EWRITE  = -7    /* the file can't be written (errno) */
};

#define IMAGE_MAX_DIM    16384u
#define IMAGE_MAX_PIXELS (64u * 1024u * 1024u)

typedef struct {
    uint32_t width;
    uint32_t height;
    uint8_t *rgba;   /* width * height * 4 bytes, rows top to bottom; NULL = no picture */
} image_t;

/* On an error `out` holds no picture */
int image_decode_png(const void *data, size_t size, image_t *out);
/* An RGB PNG of width x height XRGB8888 pixels, stride of them from row to row.
 * The caller closes the file (and checks that) */
int image_write_png(FILE *file, const uint32_t *xrgb, uint32_t width, uint32_t height, uint32_t stride);
void image_free(image_t *image);
const char *image_strerror(int code);

#endif
