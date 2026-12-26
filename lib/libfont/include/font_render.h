#ifndef MYOS_FONT_RENDER_H
#define MYOS_FONT_RENDER_H

#include <stddef.h>
#include <stdint.h>
#include <font_ot.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FONT_RENDER_OK             0
#define FONT_RENDER_E_ARGUMENT    -1
#define FONT_RENDER_E_CAPACITY    -2
#define FONT_RENDER_E_OVERFLOW    -3
#define FONT_RENDER_E_FONT        -4

typedef struct font_render_vertex {
    int32_t x, y;
} font_render_vertex_t;

/*
 * Caller-owned scratch storage; this library never allocates memory.
 * contour_vertex_ends has contour_capacity entries and receives exclusive
 * vertex-end offsets for the flattened contours.
 */
typedef struct font_render_workspace {
    font_ot_point_t *points;
    size_t point_capacity;
    uint16_t *contour_ends;
    size_t contour_capacity;
    font_render_vertex_t *vertices;
    size_t vertex_capacity;
    size_t *contour_vertex_ends;
    size_t contour_vertex_capacity;
} font_render_workspace_t;

/* 8-bit alpha bitmap. pixels is caller-owned and capacity is measured in bytes. */
typedef struct font_render_bitmap {
    uint8_t *pixels;
    size_t capacity;
    uint32_t width, height;
    int32_t left, top;       /* bitmap origin relative to the baseline */
    uint32_t advance;        /* horizontal advance in pixels */
} font_render_bitmap_t;

/*
 * Rasterize a TrueType glyph at pixel_size pixels per em.
 * Quadratic outlines use adaptive tessellation and 4x4 supersampling.
 * Composite TrueType glyf outlines are expanded before rasterization.
 * CFF/CFF2 outlines, hinting and text shaping are not yet supported.
 */
int font_render_glyph(const font_ot_face_t *face, uint16_t glyph,
                      uint32_t pixel_size, font_render_bitmap_t *bitmap,
                      font_render_workspace_t *workspace);

int font_render_codepoint(const font_ot_face_t *face, uint32_t codepoint,
                          uint32_t pixel_size, font_render_bitmap_t *bitmap,
                          font_render_workspace_t *workspace,
                          uint16_t *glyph_out);

#ifdef __cplusplus
}
#endif

#endif
