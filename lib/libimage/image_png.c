#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include <png.h>
#include <image.h>

/* volatile: read after longjmp and changed since setjmp, the compiler may use the value
 * from before otherwise */
typedef struct {
    const uint8_t *data;
    size_t left;
    volatile int error;
    uint8_t *volatile rgba;
} png_source_t;

static void read_data(png_structp png, png_bytep out, size_t size) {
    png_source_t *src = png_get_io_ptr(png);
    if(size > src->left) {
        src->error = IMAGE_EINPUT;
        png_error(png, "truncated");
    }
    memcpy(out, src->data, size);
    src->data += size;
    src->left -= size;
}

/* The default handlers print to stderr */
static void on_error(png_structp png, png_const_charp message) {
    (void) message;
    png_longjmp(png, 1);
}

static void on_warning(png_structp png, png_const_charp message) {
    (void) png;
    (void) message;
}

static void fail(png_structp png, png_source_t *src, int error) {
    src->error = error;
    png_error(png, "rejected");
}

int image_decode_png(const void *data, size_t size, image_t *out) {
    if(!data || !out)
        return IMAGE_EINVAL;
    memset(out, 0, sizeof(*out));
    if(size < 8)
        return IMAGE_EINPUT;
    if(png_sig_cmp(data, 0, 8) != 0)
        return IMAGE_EFORMAT;

    png_source_t src = {data, size, IMAGE_EDATA, NULL};
    png_infop info = NULL;
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, on_error, on_warning);
    if(png)
        info = png_create_info_struct(png);
    if(!info) {
        png_destroy_read_struct(&png, NULL, NULL);
        return IMAGE_ENOMEM;
    }
    if(setjmp(png_jmpbuf(png))) {
        png_destroy_read_struct(&png, &info, NULL);
        free(src.rgba);
        return src.error;
    }

    png_set_read_fn(png, &src, read_data);
    // The size is checked below, with an error code of its own
    png_set_user_limits(png, PNG_UINT_31_MAX, PNG_UINT_31_MAX);
    png_read_info(png, info);
    uint32_t width = png_get_image_width(png, info), height = png_get_image_height(png, info);
    if(width > IMAGE_MAX_DIM || height > IMAGE_MAX_DIM || (uint64_t) width * height > IMAGE_MAX_PIXELS)
        fail(png, &src, IMAGE_ESIZE);

    png_set_expand(png);            // palette, 1-4 bit gray and tRNS → 8 bit samples and alpha
    png_set_strip_16(png);
    png_set_gray_to_rgb(png);
    png_set_add_alpha(png, 0xFF, PNG_FILLER_AFTER);
    int passes = png_set_interlace_handling(png);
    png_read_update_info(png, info);

    size_t stride = (size_t) width * 4;
    if(png_get_rowbytes(png, info) != stride)
        fail(png, &src, IMAGE_EDATA);
    src.rgba = malloc(stride * height);
    if(!src.rgba)
        fail(png, &src, IMAGE_ENOMEM);
    for(int pass = 0; pass < passes; pass++)
        for(uint32_t y = 0; y < height; y++)
            png_read_row(png, src.rgba + y * stride, NULL);
    png_read_end(png, NULL);
    png_destroy_read_struct(&png, &info, NULL);

    out->width = width;
    out->height = height;
    out->rgba = src.rgba;
    return IMAGE_OK;
}

/* For Print Screen: the time matters more than the last percents of the size. With one
 * filter for all rows libpng doesn't try each on every row, and the average one makes
 * desktops as small at level 1 as that choice does at level 3, in less than half the time */
#define WRITE_LEVEL     1
#define WRITE_FILTER    PNG_FILTER_AVG

typedef struct {
    uint8_t *volatile data;         // like png_source_t.rgba
    size_t size, room;
} png_sink_t;

static void write_data(png_structp png, png_bytep data, size_t size) {
    png_sink_t *sink = png_get_io_ptr(png);
    if(size > sink->room - sink->size) {
        size_t room = sink->room * 2;
        while(size > room - sink->size)
            room *= 2;
        uint8_t *bigger = realloc(sink->data, room);
        if(!bigger)
            png_error(png, "memory");
        sink->data = bigger;
        sink->room = room;
    }
    memcpy(sink->data + sink->size, data, size);
    sink->size += size;
}

static void flush_data(png_structp png) {
    (void) png;
}

int image_encode_png(const uint32_t *xrgb, uint32_t width, uint32_t height, uint32_t stride,
                     uint8_t **out, size_t *size) {
    if(!out || !size)
        return IMAGE_EINVAL;
    *out = NULL;
    *size = 0;
    if(!xrgb || !width || !height || stride < width)
        return IMAGE_EINVAL;
    if(width > IMAGE_MAX_DIM || height > IMAGE_MAX_DIM || (uint64_t) width * height > IMAGE_MAX_PIXELS)
        return IMAGE_ESIZE;
    png_sink_t sink = {.room = (size_t) width * height + 4096};      // a third of the pixels
    sink.data = malloc(sink.room);
    png_infop info = NULL;
    png_structp png = sink.data ? png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, on_error, on_warning) : NULL;
    if(png)
        info = png_create_info_struct(png);
    if(!info) {
        png_destroy_write_struct(&png, NULL);
        free(sink.data);
        return IMAGE_ENOMEM;
    }
    if(setjmp(png_jmpbuf(png))) {       // the arguments are right: only memory can be short
        png_destroy_write_struct(&png, &info);
        free(sink.data);
        return IMAGE_ENOMEM;
    }
    png_set_write_fn(png, &sink, write_data, flush_data);
    png_set_compression_level(png, WRITE_LEVEL);
    png_set_filter(png, PNG_FILTER_TYPE_BASE, WRITE_FILTER);
    png_set_IHDR(png, info, width, height, 8, PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE,
                 PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    png_set_bgr(png);                           // B, G, R, X in memory
    png_set_filler(png, 0, PNG_FILLER_AFTER);
    for(uint32_t y = 0; y < height; y++)
        png_write_row(png, (png_const_bytep) (xrgb + (size_t) y * stride));
    png_write_end(png, info);
    png_destroy_write_struct(&png, &info);
    *out = sink.data;
    *size = sink.size;
    return IMAGE_OK;
}

void image_free(image_t *image) {
    if(!image)
        return;
    free(image->rgba);
    memset(image, 0, sizeof(*image));
}

const char *image_strerror(int code) {
    switch(code) {
        case IMAGE_OK:      return "ok";
        case IMAGE_EINVAL:  return "invalid argument";
        case IMAGE_EFORMAT: return "not a PNG file";
        case IMAGE_EDATA:   return "corrupt image data";
        case IMAGE_EINPUT:  return "truncated file";
        case IMAGE_ESIZE:   return "image too large";
        case IMAGE_ENOMEM:  return "out of memory";
        default:            return "unknown error";
    }
}
