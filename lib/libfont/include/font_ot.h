#ifndef MYOS_FONT_OT_H
#define MYOS_FONT_OT_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Minimal SFNT reader: TrueType glyf/loca outlines, Unicode cmap 4/12,
 * legacy kern v0 format 0, and GPOS PairPos formats 1 and 2.
 * The face borrows its input buffer; keep it alive while using the face.
 * Composite glyf components are expanded with bounded recursion and transforms.
 * GPOS device/variation adjustments, script/language selection, lookup
 * filtering, CFF/CFF2 outlines,
 * hinting and script shaping are not yet supported. */
#define FONT_OT_OK 0
#define FONT_OT_E_ARGUMENT -1
#define FONT_OT_E_TRUNCATED -2
#define FONT_OT_E_FORMAT -3
#define FONT_OT_E_UNSUPPORTED -4
#define FONT_OT_E_CAPACITY -5
#define FONT_OT_POINT_ON_CURVE 1u

typedef struct font_ot_face {
    const uint8_t *data;
    size_t size;
    uint16_t units_per_em, num_glyphs, num_hmetrics;
    int16_t loca_format;
    uint32_t head, hhea, maxp, hmtx, hmtx_len;
    uint32_t cmap, cmap_len, loca, loca_len, glyf, glyf_len;
    uint32_t kern, kern_len, gpos, gpos_len;
} font_ot_face_t;

typedef struct font_ot_value_adjustment {
    int32_t x_placement, y_placement;
    int32_t x_advance, y_advance;
} font_ot_value_adjustment_t;

typedef struct font_ot_pair_adjustment {
    font_ot_value_adjustment_t first, second;
} font_ot_pair_adjustment_t;

typedef struct font_ot_metrics {
    int16_t ascender, descender, line_gap, left_side_bearing;
    uint16_t advance_width;
} font_ot_metrics_t;

typedef struct font_ot_point {
    int16_t x, y;
    uint8_t flags, reserved;
} font_ot_point_t;

typedef struct font_ot_glyph {
    int16_t x_min, y_min, x_max, y_max;
    uint16_t contour_count, point_count;
} font_ot_glyph_t;

int font_ot_open(font_ot_face_t *face, const void *data, size_t size);
/* Resolve a pair's two ValueRecords. Legacy kern is returned as first.x_advance.
 * Device/variation deltas are currently ignored; all design-unit values remain. */
int font_ot_get_pair_adjustment(const font_ot_face_t *face, uint16_t left,
                                uint16_t right, font_ot_pair_adjustment_t *out);
/* Compatibility helper: sum the pair's horizontal advance adjustments. */
int32_t font_ot_get_kerning(const font_ot_face_t *face, uint16_t left, uint16_t right);
uint16_t font_ot_glyph_index(const font_ot_face_t *face, uint32_t codepoint);
int font_ot_get_metrics(const font_ot_face_t *face, uint16_t glyph, font_ot_metrics_t *out);
/* Expanded TrueType outlines. contour_ends contains inclusive point indices. */
int font_ot_get_glyph(const font_ot_face_t *face, uint16_t glyph,
                      font_ot_glyph_t *info, font_ot_point_t *points,
                      size_t point_capacity, uint16_t *contour_ends,
                      size_t contour_capacity);

#ifdef __cplusplus
}
#endif

#endif
