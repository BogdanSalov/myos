#include <gui_controls.h>
#include <input.h>

static void label_paint(gui_widget_t *widget, gui_renderer_t *renderer,
                        gui_rect_t r, unsigned state) {
    (void)state;
    gui_label_t *label = (gui_label_t *)widget;
    gui_render_text(renderer, r.x, r.y, r.w, label->text, label->color, 1);
}

void gui_label_init(gui_label_t *label, gui_rect_t r, const char *text, uint32_t color) {
    static const gui_widget_ops_t ops = {.paint = label_paint};
    *label = (gui_label_t){.text = text, .color = color};
    gui_widget_init(&label->widget, &ops, r);
}

static void list_paint(gui_widget_t *widget, gui_renderer_t *renderer,
                       gui_rect_t r, unsigned state) {
    (void)state;
    gui_list_view_t *list = (gui_list_view_t *)widget;
    int height = list->row_height;
    int visible = gui_list_rows(r.h, height);
    if(!visible) return;

    gui_rect_t saved = renderer->clip;
    int first = (saved.y - r.y) / height;
    int end = (saved.y - r.y + saved.h + height - 1) / height;
    if(end > visible) end = visible;
    for(int row = first; row < end && row < list->count - list->offset; row++) {
        int index = list->offset + row;
        gui_rect_t rect = {r.x, r.y + row * height, r.w, height};
        renderer->clip = gui_render_intersect(saved, rect);
        int selected = index == list->selected;
        if(selected || (row & 1))
            gui_render_fill(renderer, (gui_rect_t){rect.x + list->inset, rect.y,
                            rect.w - 2 * list->inset, height},
                            selected ? list->selection : list->stripe);
        if(list->paint_row) list->paint_row(renderer, rect, index, selected);
    }
    renderer->clip = saved;
    if(list->scrollbar && visible < list->count && r.w >= 6) {
        int track_h = visible * height;
        int thumb_h = (int)((int64_t)track_h * visible / list->count);
        if(thumb_h < 12) thumb_h = track_h < 12 ? track_h : 12;
        int offset = (int)((int64_t)(track_h - thumb_h) * list->offset /
                           (list->count - visible));
        gui_render_fill(renderer, (gui_rect_t){r.x + r.w - 5, r.y, 2, track_h}, list->track);
        gui_render_fill(renderer, (gui_rect_t){r.x + r.w - 6, r.y + offset, 4, thumb_h}, list->thumb);
    }
}

int gui_list_view_row_at(const gui_list_view_t *list, int x, int y) {
    if(!list->widget.tree) return -1;
    gui_rect_t r = gui_widget_window_bounds((gui_widget_t *)&list->widget);
    int64_t dy = (int64_t)y - r.y;
    if(x < r.x || x >= (int64_t)r.x + r.w || dy < 0 ||
       dy / list->row_height >= gui_list_rows(r.h, list->row_height))
        return -1;
    int row = (int)(dy / list->row_height);
    return row < list->count - list->offset ? list->offset + row : -1;
}

static int list_event(gui_widget_t *widget, const gui_event_t *event) {
    gui_list_view_t *list = (gui_list_view_t *)widget;
    if(event->type != GUI_BUTTON || event->code != BTN_LEFT) return 0;
    if(!event->value || !list->select_row) return 1;
    int index = gui_list_view_row_at(list, event->x, event->y);
    if(index >= 0) list->select_row(index);
    return 1;
}

void gui_list_view_init(gui_list_view_t *list, int row_height,
                        void (*paint_row)(gui_renderer_t *, gui_rect_t, int, int),
                        void (*select_row)(int)) {
    static const gui_widget_ops_t ops = {.paint = list_paint, .event = list_event, .ignores_state = 1};
    *list = (gui_list_view_t){.row_height = row_height > 0 ? row_height : 1,
                             .selected = -1, .paint_row = paint_row, .select_row = select_row};
    gui_widget_init(&list->widget, &ops, (gui_rect_t){0});
}

void gui_list_view_update(gui_list_view_t *list, int count, int offset, int selected) {
    list->count = count > 0 ? count : 0;
    list->offset = gui_list_scroll(offset, list->count,
        gui_list_rows(list->widget.bounds.h, list->row_height));
    list->selected = selected;
}

static void check_paint(gui_widget_t *widget, gui_renderer_t *renderer,
                        gui_rect_t r, unsigned state) {
    gui_check_box_t *check = (gui_check_box_t *)widget;
    int size = r.h < 14 ? r.h : 14;
    gui_rect_t box = {r.x, r.y + (r.h - size) / 2, size, size};
    gui_render_fill(renderer, box, check->box);
    gui_render_outline(renderer, box, state & (GUI_WIDGET_HOVERED | GUI_WIDGET_FOCUSED)
                                      ? check->highlight : check->foreground);
    if(check->checked && size > 6)
        gui_render_fill(renderer, (gui_rect_t){box.x + 3, box.y + 3, size - 6, size - 6},
                        check->mark);
    if(check->label && r.w > size + 6)
        gui_render_text(renderer, r.x + size + 6, r.y + (r.h - 12) / 2,
                        r.w - size - 6, check->label, check->foreground, 1);
}

static void check_toggle(gui_check_box_t *check) {
    check->checked = !check->checked;
    gui_widget_invalidate(&check->widget);
    if(check->toggled) check->toggled(check->data);
}

static int check_event(gui_widget_t *widget, const gui_event_t *event) {
    gui_check_box_t *check = (gui_check_box_t *)widget;
    if(event->type == GUI_BUTTON && event->code == BTN_LEFT) {
        if(!event->value) check_toggle(check);
        return 1;
    }
    if(event->type == GUI_KEY && (event->code == KC_SPACE || event->code == KC_ENTER)) {
        if(event->value == 1) check_toggle(check);
        return 1;
    }
    return 0;
}

void gui_check_box_init(gui_check_box_t *check, gui_rect_t r, const char *label, int checked,
                        void (*toggled)(void *), void *data) {
    static const gui_widget_ops_t ops = {.paint = check_paint, .event = check_event,
                                         .focusable = 1};
    *check = (gui_check_box_t){.label = label, .checked = !!checked,
                               .box = 0x141A24, .mark = 0x5A8FE0,
                               .foreground = 0xEDF2FA, .highlight = 0x5A8FE0,
                               .toggled = toggled, .data = data};
    gui_widget_init(&check->widget, &ops, r);
}

static void image_paint(gui_widget_t *widget, gui_renderer_t *renderer,
                        gui_rect_t r, unsigned state) {
    (void)state;
    gui_image_t *image = (gui_image_t *)widget;
    gui_render_fill(renderer, r, image->background);
    if(!image->rgba || !image->width || !image->height || r.w <= 0 || r.h <= 0) return;
    uint64_t w = image->width, h = image->height;
    gui_rect_t source = {0, 0, w, h}, dst = r;
    if(image->fit == GUI_IMAGE_COVER) {
        if(w * r.h > h * r.w) {
            source.w = h * r.w / r.h;
            if(source.w < 1) source.w = 1;
            source.x = (w - source.w) / 2;
        } else {
            source.h = w * r.h / r.w;
            if(source.h < 1) source.h = 1;
            source.y = (h - source.h) / 2;
        }
    } else if(image->fit == GUI_IMAGE_CONTAIN) {
        if(w * r.h > h * r.w) {
            dst.h = h * r.w / w;
            if(dst.h < 1) dst.h = 1;
            dst.y += (r.h - dst.h) / 2;
        } else {
            dst.w = w * r.h / h;
            if(dst.w < 1) dst.w = 1;
            dst.x += (r.w - dst.w) / 2;
        }
    }
    gui_render_image(renderer, dst, image->rgba, image->width, source);
}

void gui_image_init(gui_image_t *image, gui_rect_t r, const uint8_t *rgba,
                    uint32_t width, uint32_t height, int fit, uint32_t background) {
    static const gui_widget_ops_t ops = {.paint = image_paint, .ignores_state = 1};
    *image = (gui_image_t){.rgba = rgba, .width = width, .height = height,
                          .fit = fit, .background = background};
    gui_widget_init(&image->widget, &ops, r);
}
