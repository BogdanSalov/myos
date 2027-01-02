#ifndef MYOS_GD_RGBA_H
#define MYOS_GD_RGBA_H
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { uint32_t width,height; uint8_t *rgba; } gd_rgba_t;
/* PNG, JPEG, WebP, first GIF frame, BMP. Detect by signature; enforce dimensions
 * before invoking a codec. Photos come turned the way their EXIF data says. */
int gd_rgba_decode(const void *data,size_t size,gd_rgba_t *out);
int gd_rgba_decode_limit(const void *data,size_t size,size_t max_pixels,gd_rgba_t *out);
void gd_rgba_free(gd_rgba_t *);
/* "image/jpeg" (on black) or "image/webp" (without loss at 100), quality 0..100; to be freed with free(). */
void *gd_rgba_encode(const gd_rgba_t *,const char *type,int quality,size_t *size);
#ifdef __cplusplus
}
#endif
#endif
