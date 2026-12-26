#ifndef VIDEO_PICTURE_H
#define VIDEO_PICTURE_H

#include <libavutil/frame.h>
#include <libswscale/swscale.h>
#include <stdint.h>

/* A decoded frame made ready for the screen: scaled, turned, XRGB8888. */
typedef struct {
    uint32_t *pixels;
    size_t capacity;            /* of pixels, in bytes */
    int width, height;
    int64_t time;               /* when it is due, microseconds */
    unsigned serial;            /* changes with every picture; 0: nothing here */
    AVFrame *source;            /* to make it again in another size */
} picture_t;

typedef struct {
    struct SwsContext *scaler;
    AVFrame *flat;              /* scaled, not turned yet */
    AVFrame *out;
} converter_t;

int converter_init(converter_t *);
void converter_free(converter_t *);

/* The size the frame is to be seen in: with its pixel shape, turned by
 * quarters * 90 degrees clockwise. */
void picture_natural_size(const AVFrame *, int quarters, int *width, int *height);
/* The largest size of these proportions inside the area. */
void picture_fit(int width, int height, int area_width, int area_height, int *out_width, int *out_height);
/* Fills pixels, width and height. 0, or an AVERROR. */
int picture_convert(converter_t *, picture_t *out, const AVFrame *, int quarters, int width, int height);
void picture_free(picture_t *);

#endif
