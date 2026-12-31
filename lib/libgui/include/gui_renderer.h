#ifndef GUI_RENDERER_H
#define GUI_RENDERER_H

#include <gui_canvas.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct gui_renderer gui_renderer_t;

typedef enum {
    GUI_DRAW_FILL,
    GUI_DRAW_OUTLINE,
    GUI_DRAW_TEXT,
    GUI_DRAW_TEXT_ELLIPSIZED,
    GUI_DRAW_IMAGE,
    GUI_DRAW_PIXELS,
    GUI_DRAW_TEXT_SHAPED, GUI_DRAW_TEXT_FACE, GUI_DRAW_LAYER_BEGIN, GUI_DRAW_LAYER_END
} gui_draw_kind_t;

typedef struct {
    gui_draw_kind_t kind;
    gui_rect_t clip;
    gui_rect_t bounds; /* For text, x/y is the top left and w is the width limit. */
    uint32_t color;
    unsigned alpha;double matrix[6];
    int scale,letter_spacing,word_spacing;
    struct gui_font *font;
    size_t text_offset; /* Byte offset into the frame's NUL-terminated string data. */
    /* GUI_DRAW_IMAGE: source rectangle of the RGBA pixels scaled into bounds. */
    const uint8_t *image;
    uint32_t image_stride; /* Pixels per row. */
    gui_rect_t source;
    /* GUI_DRAW_PIXELS: the same, opaque XRGB8888. */
    const uint32_t *pixels;
} gui_draw_command_t;

typedef struct {
    gui_rect_t damage;
    const gui_draw_command_t *commands;
    size_t count;
    const char *strings;
    size_t strings_size;
} gui_draw_frame_t;

typedef struct {
    /* Execute commands in order, clipped to their clip rectangles. Coordinates
     * are in target pixels and colors are 0xRRGGBB. The frame is borrowed for
     * this call. Success means the target is ready for its consumer. */
    int (*submit)(void *target, const gui_draw_frame_t *);
} gui_renderer_ops_t;

struct gui_renderer {
    const gui_renderer_ops_t *ops;
    void *target;
    gui_rect_t clip, damage;
    int drawing, failed;
    unsigned alpha;
    gui_draw_command_t *commands;
    size_t count, capacity;
    char *strings;
    size_t strings_size, strings_capacity;
    struct gui_frame_image *frame_images;
};

/* The renderer owns reusable frame storage. Destroy it before reinitializing. */
void gui_renderer_init(gui_renderer_t *, const gui_renderer_ops_t *, void *target);
void gui_renderer_init_software(gui_renderer_t *, gui_canvas_t *);
void gui_renderer_destroy(gui_renderer_t *);
int gui_renderer_begin(gui_renderer_t *, gui_rect_t damage);
int gui_renderer_end(gui_renderer_t *);
gui_rect_t gui_render_intersect(gui_rect_t, gui_rect_t);
/* Alpha applies to subsequent primitives. Layers isolate group opacity and affine transforms. */
void gui_render_alpha(gui_renderer_t *,unsigned alpha);
void gui_render_layer_begin(gui_renderer_t *,unsigned alpha,const double matrix[6]);
void gui_render_layer_end(gui_renderer_t *);
void gui_render_fill(gui_renderer_t *, gui_rect_t, uint32_t color);
void gui_render_outline(gui_renderer_t *, gui_rect_t, uint32_t color);
/* Rounded controls are recorded as ordinary clipped fill commands, so every
 * renderer backend can execute them without a new command ABI. */
void gui_render_rounded_fill(gui_renderer_t *, gui_rect_t, int radius, uint32_t color);
void gui_render_rounded_box(gui_renderer_t *, gui_rect_t, int radius,
                            uint32_t background, uint32_t border);
/* The renderer copies the string at record time. */
void gui_render_text_clipped(gui_renderer_t *, int x, int y, int width,
                             const char *, uint32_t color, int scale);
void gui_render_text(gui_renderer_t *, int x, int y, int width,
                     const char *, uint32_t color, int scale);
/* Opt-in shaping for document text; does not change existing widget metrics. */
void gui_render_text_face_spaced(gui_renderer_t *,int,int,int,int,const char *,uint32_t,struct gui_font *,unsigned,int,int);
void gui_render_text_face(gui_renderer_t *,int x,int y,int width,int height,const char *,uint32_t color,struct gui_font *,unsigned px);
void gui_render_text_shaped(gui_renderer_t *,int x,int y,int width,
                            const char *,uint32_t color,int scale);
/* Scale the source rectangle of RGBA8888 pixels (stride in pixels) into dst,
 * blending by alpha. The pixels are borrowed until gui_renderer_end(). */
void gui_render_image(gui_renderer_t *, gui_rect_t dst, const uint8_t *rgba,
                      uint32_t stride, gui_rect_t source);
/* Record a recolored RGBA alpha mask; the renderer owns the temporary
 * pixels through submission. No new backend command is necessary. */
void gui_render_image_mask(gui_renderer_t *, gui_rect_t dst, const uint8_t *rgba,
                           uint32_t width, uint32_t height, uint32_t color);
/* The same for opaque XRGB8888 pixels, those of a canvas (video): in their own
 * size they are only copied. */
void gui_render_pixels(gui_renderer_t *, gui_rect_t dst, const uint32_t *pixels,
                       uint32_t stride, gui_rect_t source);

#ifdef __cplusplus
}
#endif

#endif
