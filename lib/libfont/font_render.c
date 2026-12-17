#include <font_render.h>
#include <string.h>
#include <limits.h>

#define CURVE_STEPS_MIN 2u
#define CURVE_STEPS_MAX 64u
#define AA_GRID 4u

static int add_vertex(font_render_workspace_t *w, size_t *count,
                      int32_t x, int32_t y) {
    if(!w->vertices || *count >= w->vertex_capacity)
        return FONT_RENDER_E_CAPACITY;
    w->vertices[*count].x = x;
    w->vertices[*count].y = y;
    (*count)++;
    return FONT_RENDER_OK;
}

static int32_t midpoint(int32_t a, int32_t b) {
    return (int32_t)(((int64_t)a + b) / 2);
}

static int flatten_contour(font_render_workspace_t *w, size_t *vertex_count,
                           size_t first, size_t last, uint32_t tolerance) {
    const font_ot_point_t *p = w->points;
    size_t count = last - first + 1;
    size_t index, process_count, processed = 0;
    int32_t sx, sy;
    int start_on = (p[first].flags & FONT_OT_POINT_ON_CURVE) != 0;
    int last_on = (p[last].flags & FONT_OT_POINT_ON_CURVE) != 0;
    int rc;

    if(start_on) {
        sx = p[first].x; sy = p[first].y;
        index = first + 1;
        process_count = count - 1;
    } else if(last_on) {
        sx = p[last].x; sy = p[last].y;
        index = first;
        process_count = count - 1;
    } else {
        sx = midpoint(p[last].x, p[first].x);
        sy = midpoint(p[last].y, p[first].y);
        index = first;
        process_count = count;
    }
    rc = add_vertex(w, vertex_count, sx, sy);
    if(rc != FONT_RENDER_OK) return rc;

    while(processed < process_count) {
        size_t current = index;
        if(p[current].flags & FONT_OT_POINT_ON_CURVE) {
            rc = add_vertex(w, vertex_count, p[current].x, p[current].y);
            if(rc != FONT_RENDER_OK) return rc;
            index = current == last ? first : current + 1;
            processed++;
        } else {
            size_t next = current == last ? first : current + 1;
            int next_on = (p[next].flags & FONT_OT_POINT_ON_CURVE) != 0;
            int32_t ex = next_on ? p[next].x : midpoint(p[current].x, p[next].x);
            int32_t ey = next_on ? p[next].y : midpoint(p[current].y, p[next].y);
            int32_t bx = w->vertices[*vertex_count - 1].x;
            int32_t by = w->vertices[*vertex_count - 1].y;

            /* Select tessellation density from control-point deviation.
             * Nearly straight curves need few vertices; tight curves get
             * progressively more samples, bounded to protect workspace use. */
            int64_t dx = (int64_t)ex - bx, dy = (int64_t)ey - by;
            int64_t cross = dx * ((int64_t)p[current].y - by) -
                            dy * ((int64_t)p[current].x - bx);
            uint64_t span = (uint64_t)(dx < 0 ? -dx : dx) +
                            (uint64_t)(dy < 0 ? -dy : dy);
            uint64_t deviation = (uint64_t)(cross < 0 ? -cross : cross) /
                                 (span ? span : 1u);
            uint32_t steps = CURVE_STEPS_MIN +
                (uint32_t)(deviation / (tolerance ? tolerance : 1u));
            if(steps > CURVE_STEPS_MAX) steps = CURVE_STEPS_MAX;
            for(uint32_t step = 1; step <= steps; step++) {
                int64_t t = step, u = steps - step;
                int64_t den = (int64_t)steps * steps;
                int64_t x = u*u*bx + 2*u*t*p[current].x + t*t*ex;
                int64_t y = u*u*by + 2*u*t*p[current].y + t*t*ey;
                rc = add_vertex(w, vertex_count,
                                (int32_t)(x / den), (int32_t)(y / den));
                if(rc != FONT_RENDER_OK) return rc;
            }
            if(next_on) {
                index = next == last ? first : next + 1;
                processed += 2;
            } else {
                index = next;
                processed++;
            }
        }
    }
    return FONT_RENDER_OK;
}

/*
 * TrueType outlines use the non-zero winding fill rule. Even-odd filling
 * happens to work for many glyphs, but fails for nested contours whose
 * direction carries the distinction between counters and filled regions.
 */
static int contour_winding(const font_render_vertex_t *v, size_t begin,
                           size_t end, double x, double y) {
    int winding = 0;
    if(end <= begin + 1) return 0;
    for(size_t i = begin, j = end - 1; i < end; j = i++) {
        double yi = v[i].y, yj = v[j].y;
        double xi = v[i].x, xj = v[j].x;
        double cross = (xj - xi) * (y - yi) -
                       (x - xi) * (yj - yi);
        if(yi <= y) {
            if(yj > y && cross > 0.0) winding++;
        } else if(yj <= y && cross < 0.0) {
            winding--;
        }
    }
    return winding;
}

static int64_t floor_div(int64_t n, int64_t d) {
    int64_t q = n / d, r = n % d;
    return r < 0 ? q - 1 : q;
}

static int64_t ceil_div(int64_t n, int64_t d) {
    return -floor_div(-n, d);
}

int font_render_glyph(const font_ot_face_t *face, uint16_t glyph,
                      uint32_t pixel_size, font_render_bitmap_t *bitmap,
                      font_render_workspace_t *workspace) {
    font_ot_glyph_t info;
    font_ot_metrics_t metrics;
    size_t vertex_count = 0, point_start = 0;
    int64_t left, right, top, bottom;
    uint64_t width, height, bytes;
    int rc;

    if(!face || !bitmap || !workspace || !pixel_size || !face->data ||
       !workspace->points || !workspace->contour_ends ||
       !workspace->vertices || !workspace->contour_vertex_ends ||
       !bitmap->pixels)
        return FONT_RENDER_E_ARGUMENT;

    bitmap->width = bitmap->height = 0;
    bitmap->left = bitmap->top = 0;
    bitmap->advance = 0;

    rc = font_ot_get_metrics(face, glyph, &metrics);
    if(rc != FONT_OT_OK) return FONT_RENDER_E_FONT;
    rc = font_ot_get_glyph(face, glyph, &info, workspace->points,
                           workspace->point_capacity, workspace->contour_ends,
                           workspace->contour_capacity);
    if(rc != FONT_OT_OK)
        return rc == FONT_OT_E_CAPACITY ? FONT_RENDER_E_CAPACITY : FONT_RENDER_E_FONT;

    {
        uint64_t advance = ((uint64_t)metrics.advance_width * pixel_size +
                            face->units_per_em / 2) / face->units_per_em;
        if(advance > UINT32_MAX) return FONT_RENDER_E_OVERFLOW;
        bitmap->advance = (uint32_t)advance;
    }
    if(!info.point_count || !info.contour_count) return FONT_RENDER_OK;

    left = floor_div((int64_t)info.x_min * pixel_size, face->units_per_em);
    right = ceil_div((int64_t)info.x_max * pixel_size, face->units_per_em);
    top = ceil_div((int64_t)info.y_max * pixel_size, face->units_per_em);
    bottom = floor_div((int64_t)info.y_min * pixel_size, face->units_per_em);
    if(right < left || top < bottom || left < INT32_MIN || left > INT32_MAX ||
       top < INT32_MIN || top > INT32_MAX)
        return FONT_RENDER_E_OVERFLOW;

    width = (uint64_t)(right - left);
    height = (uint64_t)(top - bottom);
    if(width > UINT32_MAX || height > UINT32_MAX ||
       (height && width > UINT64_MAX / height))
        return FONT_RENDER_E_OVERFLOW;
    bytes = width * height;
    if(bytes > bitmap->capacity) return FONT_RENDER_E_CAPACITY;

    bitmap->width = (uint32_t)width;
    bitmap->height = (uint32_t)height;
    bitmap->left = (int32_t)left;
    bitmap->top = (int32_t)top;
    if(!bytes) return FONT_RENDER_OK;
    memset(bitmap->pixels, 0, (size_t)bytes);

    for(uint16_t c = 0; c < info.contour_count; c++) {
        size_t end = workspace->contour_ends[c];
        if(end < point_start || end >= info.point_count)
            return FONT_RENDER_E_FONT;
        uint32_t tolerance = face->units_per_em / (pixel_size * 4u);
        if(!tolerance) tolerance = 1;
        rc = flatten_contour(workspace, &vertex_count, point_start, end, tolerance);
        if(rc != FONT_RENDER_OK) return rc;
        workspace->contour_vertex_ends[c] = vertex_count;
        point_start = end + 1;
    }

    for(uint32_t py = 0; py < bitmap->height; py++) {
        for(uint32_t px = 0; px < bitmap->width; px++) {
            unsigned covered = 0;
            for(unsigned sy = 0; sy < AA_GRID; sy++) {
                for(unsigned sx = 0; sx < AA_GRID; sx++) {
                    double fx = ((double)left + px +
                        ((double)sx + 0.5) / AA_GRID) *
                        face->units_per_em / pixel_size;
                    double fy = ((double)top - py -
                        ((double)sy + 0.5) / AA_GRID) *
                        face->units_per_em / pixel_size;
                    int winding = 0;
                    size_t begin = 0;
                    for(uint16_t c = 0; c < info.contour_count; c++) {
                        size_t end = workspace->contour_vertex_ends[c];
                        winding += contour_winding(workspace->vertices,
                                                   begin, end, fx, fy);
                        begin = end;
                    }
                    if(winding != 0) covered++;
                }
            }
            bitmap->pixels[(size_t)py * bitmap->width + px] =
                (uint8_t)((covered * 255u + 8u) / 16u);
        }
    }
    return FONT_RENDER_OK;
}

int font_render_codepoint(const font_ot_face_t *face, uint32_t codepoint,
                          uint32_t pixel_size, font_render_bitmap_t *bitmap,
                          font_render_workspace_t *workspace,
                          uint16_t *glyph_out) {
    uint16_t glyph;
    if(!face || !bitmap || !workspace) return FONT_RENDER_E_ARGUMENT;
    glyph = font_ot_glyph_index(face, codepoint);
    if(glyph_out) *glyph_out = glyph;
    return font_render_glyph(face, glyph, pixel_size, bitmap, workspace);
}
