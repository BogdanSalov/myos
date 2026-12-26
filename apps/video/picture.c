#include "picture.h"

#include <libavutil/avutil.h>
#include <libavutil/mem.h>

#define ALIGN 64                /* what the assembly of swscale likes best */

int converter_init(converter_t *c) {
    c->scaler = sws_alloc_context();
    c->flat = av_frame_alloc();
    c->out = av_frame_alloc();
    if(!c->scaler || !c->flat || !c->out) {
        converter_free(c);
        return AVERROR(ENOMEM);
    }
    c->scaler->flags = SWS_BILINEAR;
    /* HDR: what a usual screen can show stays as it is, brighter parts become white.
     * The other ways make all of a film dark when it doesn't say how bright it gets */
    c->scaler->intent = SWS_INTENT_RELATIVE_COLORIMETRIC;
    c->scaler->threads = 0;     /* as many as there are processors */
    return 0;
}

void converter_free(converter_t *c) {
    sws_free_context(&c->scaler);
    av_frame_free(&c->flat);
    av_frame_free(&c->out);
}

void picture_natural_size(const AVFrame *f, int quarters, int *width, int *height) {
    AVRational shape = f->sample_aspect_ratio;
    int64_t w = f->width, h = f->height;
    /* The longer side grows: nothing of the picture is lost */
    if(shape.num > 0 && shape.den > 0) {
        if(shape.num > shape.den)
            w = av_rescale(w, shape.num, shape.den);
        else
            h = av_rescale(h, shape.den, shape.num);
    }
    w = av_clip64(w, 1, 1 << 16);
    h = av_clip64(h, 1, 1 << 16);
    *width = (int)(quarters & 1 ? h : w);
    *height = (int)(quarters & 1 ? w : h);
}

void picture_fit(int width, int height, int area_width, int area_height, int *out_width, int *out_height) {
    int64_t w = area_width, h = av_rescale(w, height, width);
    if(h > area_height) {
        h = area_height;
        w = av_rescale(h, width, height);
    }
    *out_width = w > 0 ? (int)w : 1;
    *out_height = h > 0 ? (int)h : 1;
}

/* w x h pixels of from (stride in pixels), turned clockwise */
static void turn(uint32_t *to, const uint32_t *from, int stride, int w, int h, int quarters) {
    enum { TILE = 32 };         /* both sides stay in the cache */
    if(quarters == 2) {
        for(int y = 0; y < h; y++)
            for(int x = 0; x < w; x++)
                to[(size_t)(h - 1 - y) * w + (w - 1 - x)] = from[(size_t)y * stride + x];
        return;
    }
    for(int ty = 0; ty < h; ty += TILE)
        for(int tx = 0; tx < w; tx += TILE)
            for(int y = ty; y < h && y < ty + TILE; y++)
                for(int x = tx; x < w && x < tx + TILE; x++)
                    to[quarters == 1 ? (size_t)x * h + (h - 1 - y) : (size_t)(w - 1 - x) * h + y] =
                        from[(size_t)y * stride + x];
}

int picture_convert(converter_t *c, picture_t *out, const AVFrame *f, int quarters, int width, int height) {
    size_t size = (size_t)width * height * 4;
    if(size > out->capacity) {
        av_free(out->pixels);
        out->pixels = av_malloc(size);
        out->capacity = out->pixels ? size : 0;
        if(!out->pixels)
            return AVERROR(ENOMEM);
    }
    AVFrame *to = quarters ? c->flat : c->out;
    int w = quarters & 1 ? height : width, h = quarters & 1 ? width : height, rc;
    if(to->width != w || to->height != h || quarters == 0) {
        av_frame_unref(to);
        to->format = AV_PIX_FMT_BGR0;
        to->width = w;
        to->height = h;
        to->color_range = AVCOL_RANGE_JPEG;
        to->colorspace = AVCOL_SPC_RGB;
        if(quarters) {
            if((rc = av_frame_get_buffer(to, ALIGN)) < 0)
                return rc;
        } else {
            to->data[0] = (uint8_t *)out->pixels;
            to->linesize[0] = width * 4;
        }
    }
    /* The colors of the picture stay as they are: only its matrix is undone.
     * Files that don't say which one: by size, as everybody does */
    AVFrame *from = av_frame_clone(f);
    if(!from)
        return AVERROR(ENOMEM);
    if(from->colorspace == AVCOL_SPC_UNSPECIFIED || !sws_test_colorspace(from->colorspace, 0))
        from->colorspace = f->height >= 720 || f->width >= 1280 ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M;
    /* The scaler has no way from interlaced to whole pictures; both fields together are one */
    from->flags &= ~AV_FRAME_FLAG_INTERLACED;
    /* HDR is brought to what the screen shows */
    int hdr = from->color_trc == AVCOL_TRC_SMPTE2084 || from->color_trc == AVCOL_TRC_ARIB_STD_B67;
    to->color_primaries = hdr ? AVCOL_PRI_BT709 : from->color_primaries;
    to->color_trc = hdr ? AVCOL_TRC_BT709 : from->color_trc;
    rc = sws_scale_frame(c->scaler, to, from);
    av_frame_free(&from);
    if(rc < 0)
        return rc;
    if(quarters)
        turn(out->pixels, (const uint32_t *)to->data[0], to->linesize[0] / 4, w, h, quarters);
    out->width = width;
    out->height = height;
    return 0;
}

void picture_free(picture_t *p) {
    av_free(p->pixels);
    av_frame_free(&p->source);
    *p = (picture_t){0};
}
