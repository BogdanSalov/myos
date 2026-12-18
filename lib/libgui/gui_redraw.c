#include <gui_redraw.h>
#include <gui_draw.h>
#include <gui_regions.h>

void gui_redraw_all(gui_redraw_t *state) {
    state->full = 1;
}

int gui_redraw_pending(const gui_redraw_t *state) {
    return state->full || state->count > 0;
}

void gui_redraw_add(gui_redraw_t *state, const gui_window_t *win, gui_rect_t area) {
    if(state->full) return;
    gui_rect_t full = {0, 0, win->canvas.width, win->canvas.height};
    gui_region_add(state->areas, &state->count, GUI_DAMAGE_MAX, gui_render_intersect(full, area));
}

static int repaint(gui_redraw_t *state, gui_window_t *win, gui_renderer_t *renderer,
                   void (*paint)(gui_window_t *, gui_renderer_t *),
                   void (*draw)(gui_window_t *)) {
    if(!win || win->frame_pending || !gui_redraw_pending(state)) return 0;
    gui_rect_t full = {0, 0, win->canvas.width, win->canvas.height};
    gui_rect_t areas[GUI_DAMAGE_MAX];
    int count = 0;
    for(int i = 0; i < (state->full ? 1 : state->count); i++) {
        gui_rect_t r = state->full ? full : gui_render_intersect(full, state->areas[i]);
        if(r.w <= 0 || r.h <= 0) continue;
        if(paint) {
            if(gui_renderer_begin(renderer, r) < 0) return -1;
            paint(win, renderer);
            if(gui_renderer_end(renderer) < 0) return -1;
        } else {
            if(!state->full && gui_canvas_clip_push(&win->canvas, r.x, r.y, r.w, r.h) < 0)
                return -1;
            draw(win);
            if(!state->full) gui_canvas_clip_pop(&win->canvas);
        }
        areas[count++] = r;
    }
    if(count && gui_damage_regions(win, areas, count) < 0) return -1;
    *state = (gui_redraw_t){0};
    return count != 0;
}

int gui_redraw_run(gui_redraw_t *state, gui_window_t *win,
                   void (*draw)(gui_window_t *win)) {
    return repaint(state, win, 0, 0, draw);
}

int gui_redraw_render(gui_redraw_t *state, gui_window_t *win, gui_renderer_t *renderer,
                      void (*draw)(gui_window_t *, gui_renderer_t *)) {
    return repaint(state, win, renderer, draw, 0);
}

void gui_list_clip_rows(const gui_canvas_t *canvas, int top, int row_height,
                        int visible, int *first, int *end) {
    gui_rect_t clip = canvas->clip_stack[canvas->clip_depth - 1];
    int64_t start = (int64_t)clip.y - top;
    int64_t stop = start + clip.h;
    *first = gui_list_scroll(start > 0 ? start / row_height : 0, visible, 0);
    *end = gui_list_scroll(stop > 0 ? (stop + row_height - 1) / row_height : 0, visible, 0);
    if(clip.h <= 0) *end = *first;
}

int gui_list_rows(int height, int row_height) {
    return height > 0 && row_height > 0 ? height / row_height : 0;
}

int gui_list_scroll(int64_t offset, int count, int visible) {
    int max = count > visible ? count - visible : 0;
    return offset < 0 ? 0 : offset > max ? max : (int)offset;
}

int gui_list_reveal(int offset, int selected, int count, int visible) {
    if(selected >= 0 && visible > 0) {
        if(selected < offset) offset = selected;
        else if(selected - offset >= visible) offset = selected - visible + 1;
    }
    return gui_list_scroll(offset, count, visible);
}

void gui_list_damage_row(gui_redraw_t *state, const gui_window_t *win,
                         int index, int offset, int visible, int top, int height) {
    if(index >= offset && index - offset < visible)
        gui_redraw_add(state, win, (gui_rect_t){0, top + (index - offset) * height,
                                              win->canvas.width, height});
}
