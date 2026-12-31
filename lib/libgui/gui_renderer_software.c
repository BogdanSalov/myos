#include <gui_renderer.h>
#include <gui_text.h>
#include <gui_pixels.h>
#include <string.h>

/* Inside the clip rectangle */
static void draw_pixels(gui_canvas_t *canvas, gui_rect_t clip, const gui_draw_command_t *cmd) {
    gui_rect_t d = cmd->bounds, s = cmd->source;
    gui_rect_t full = {0, 0, canvas->width, canvas->height};
    gui_rect_t r = gui_render_intersect(gui_render_intersect(clip, full), d);
    for(int y = r.y; y < r.y + r.h; y++) {
        uint32_t *out = canvas->pixels + (size_t)y * canvas->stride + r.x;
        const uint32_t *in = cmd->pixels + (size_t)(s.y + (int64_t)(y - d.y) * s.h / d.h) *
                                           cmd->image_stride + s.x;
        if(s.w == d.w)
            memcpy(out, in + (r.x - d.x), (size_t)r.w * 4);
        else
            for(int x = 0; x < r.w; x++)
                out[x] = in[(int64_t)(r.x - d.x + x) * s.w / d.w];
    }
}

static int software_submit(void *target, const gui_draw_frame_t *frame) {
    gui_canvas_t *canvas = target;
    if(!canvas || !canvas->pixels || canvas->clip_depth < 1 ||
       canvas->clip_depth > GUI_CLIP_MAX - 2)
        return -1;
    for(size_t i = 0; i < frame->count; i++) {
        const gui_draw_command_t *cmd = &frame->commands[i];
        gui_rect_t r = cmd->bounds;
        gui_rect_t clip = cmd->clip;
        if(cmd->kind == GUI_DRAW_FILL) {
            r = gui_render_intersect(clip, r);
            gui_canvas_fill(canvas, r.x, r.y, r.w, r.h, cmd->color);
            continue;
        }
        if(cmd->kind == GUI_DRAW_PIXELS) {
            draw_pixels(canvas, clip, cmd);
            continue;
        }
        if(gui_canvas_clip_push(canvas, clip.x, clip.y, clip.w, clip.h) < 0)
            return -1;
        switch(cmd->kind) {
        case GUI_DRAW_OUTLINE:
            gui_canvas_rect(canvas, r.x, r.y, r.w, r.h, cmd->color);
            break;
        case GUI_DRAW_TEXT:
            gui_canvas_text_clipped(canvas, r.x, r.y, r.w, frame->strings + cmd->text_offset,
                                    cmd->color, cmd->scale);
            break;
        case GUI_DRAW_TEXT_FACE:
            if(cmd->font&&gui_font_set_size(cmd->font,(unsigned)cmd->scale)==GUI_FONT_OK&&gui_canvas_clip_push(canvas,r.x,r.y,r.w,r.h)>=0){
                gui_font_draw_spaced(cmd->font,canvas,r.x,r.y+cmd->scale,frame->strings+cmd->text_offset,cmd->color,cmd->letter_spacing,cmd->word_spacing);gui_canvas_clip_pop(canvas);
            }
            break;
        case GUI_DRAW_TEXT_SHAPED:
            gui_canvas_text_shaped(canvas,r.x,r.y,r.w,frame->strings+cmd->text_offset,cmd->color,cmd->scale);
            break;
        case GUI_DRAW_IMAGE:
            gui_rgba_scale(canvas, NULL, NULL, r, cmd->image, cmd->image_stride, cmd->source);
            break;
        case GUI_DRAW_TEXT_ELLIPSIZED:
            gui_canvas_text_ellipsized(canvas, r.x, r.y, r.w, frame->strings + cmd->text_offset,
                                        cmd->color, cmd->scale);
            break;
        default:
            gui_canvas_clip_pop(canvas);
            return -1;
        }
        gui_canvas_clip_pop(canvas);
    }
    return 0;
}

void gui_renderer_init_software(gui_renderer_t *renderer, gui_canvas_t *canvas) {
    static const gui_renderer_ops_t ops = {.submit = software_submit};
    gui_renderer_init(renderer, &ops, canvas);
}
