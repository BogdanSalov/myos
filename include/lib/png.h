#ifndef PNG_H
#define PNG_H

#include <stdint.h>
#include <stddef.h>

enum {
    PNG_OK         =  0,
    PNG_EINVAL     = -1,
    PNG_EINPUT     = -2,   /* обрізаний вхід */
    PNG_EFORMAT    = -3,   /* структурна помилка PNG */
    PNG_ECRC       = -4,   /* невірна CRC чанку */
    PNG_EUNSUP     = -5,   /* непідтримуваний варіант */
    PNG_EOOM       = -6,   /* не вистачило пам'яті */
    PNG_EZLIB      = -7,   /* помилка декомпресії */
    PNG_EBADFILTER = -8    /* невірний filter type */
};

typedef struct {
    uint32_t width;
    uint32_t height;
    uint8_t *rgba;   /* width * height * 4 байти, рядки зверху вниз, RGBA8 */
} PngImage;

int png_decode(const uint8_t *src, size_t src_size, PngImage *out);
void png_free(PngImage *img);
const char *png_strerror(int code);

#endif
