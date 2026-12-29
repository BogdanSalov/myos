#include "panel_applets.h"

#define PANEL_APPLET_GAP 4
#define PANEL_APPLET_DIVIDER 5

typedef struct {
    const shell_applet_t *applet;
    gui_rect_t area;
    mx_time_t next_update;
} applet_slot_t;

/* From right to left, in order of priority on small panels. */
static applet_slot_t slots[] = {
    { .applet = &shell_clock_applet },
    { .applet = &shell_battery_applet },
    { .applet = &shell_network_applet },
    { .applet = &shell_volume_applet },
    { .applet = &shell_keyboard_applet },
};
#define SLOT_COUNT (sizeof(slots) / sizeof(slots[0]))

static int applets_left;
static applet_slot_t *hovered, *expanded;
static gui_window_t *popup;
static gui_redraw_t popup_dirty;

void shell_applets_layout(const gui_window_t *panel, int left_limit) {
    int right = panel->canvas.width - PANEL_APPLET_GAP;
    applets_left = panel->canvas.width;
    hovered = NULL;
    for(size_t i = 0; i < SLOT_COUNT; ++i) {
        applet_slot_t *slot = &slots[i];
        int left = right - slot->applet->width;
        slot->area = (gui_rect_t){0};
        if(left - PANEL_APPLET_DIVIDER < left_limit || panel->canvas.height <= 8)
            continue;
        slot->area = (gui_rect_t){left, 4, slot->applet->width, panel->canvas.height - 8};
        applets_left = left - PANEL_APPLET_DIVIDER;
        right = left - PANEL_APPLET_GAP;
    }
}

int shell_applets_left(void) {
    return applets_left;
}

void shell_applet_center_text(gui_canvas_t *canvas, gui_rect_t area, int y,
                             const char *label, uint32_t color) {
    int room = area.w - 8;
    int width = gui_text_width(label, 1);
    int x = area.x + (width < room ? (area.w - width) / 2 : 4);
    gui_canvas_text_ellipsized(canvas, x, y, room, label, color, 1);
}

static void draw_popup(gui_window_t *win) {
    expanded->applet->draw_details(win);
}

void shell_applets_update(gui_window_t *panel, gui_redraw_t *dirty) {
    mx_time_t now = mx_clock_get_monotonic();
    for(size_t i = 0; i < SLOT_COUNT; ++i) {
        applet_slot_t *slot = &slots[i];
        if(slot->area.w == 0 || now < slot->next_update)
            continue;
        if(slot->applet->update()) {
            gui_redraw_add(dirty, panel, slot->area);
            if(expanded == slot)
                gui_redraw_all(&popup_dirty);
        }
        /* After the update, so the interval follows the new state. */
        unsigned interval = slot->applet->interval ? slot->applet->interval()
                                                    : slot->applet->interval_ms;
        slot->next_update = now + MX_MSEC(interval);
    }
    gui_redraw_run(&popup_dirty, popup, draw_popup);
}

void shell_applets_wait(int timeout_ms) {
    mx_waitset_t ws;
    mx_wait_result_t results[SLOT_COUNT + 1];
    uint32_t count = 0;
    if(gui_pending())
        return;
    mx_waitset_init(&ws);
    mx_waitset_add(&ws, gui_handle(), MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, SLOT_COUNT);
    for(size_t i = 0; i < SLOT_COUNT; ++i) {
        const shell_applet_t *applet = slots[i].applet;
        mx_handle_t h = applet->event_handle && slots[i].area.w ? applet->event_handle()
                                                                : MX_HANDLE_INVALID;
        if(h != MX_HANDLE_INVALID)
            mx_waitset_add(&ws, h, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, i);
    }
    if(mx_waitset_wait(&ws, MX_MSEC(timeout_ms), results, SLOT_COUNT + 1, &count) != MX_OK)
        return;
    for(uint32_t i = 0; i < count; ++i)
        if(results[i].cookie < SLOT_COUNT)
            slots[results[i].cookie].next_update = 0;
}

void shell_applets_draw(gui_canvas_t *canvas) {
    if(applets_left == canvas->width)
        return;
    gui_canvas_fill(canvas, applets_left, 6, 1, canvas->height - 12, SHELL_PANEL_LINE);
    for(size_t i = 0; i < SLOT_COUNT; ++i) {
        applet_slot_t *slot = &slots[i];
        gui_rect_t area = slot->area;
        if(area.w == 0 || gui_canvas_clip_push(canvas, area.x, area.y, area.w, area.h) < 0)
            continue;
        gui_rect_t clip = canvas->clip_stack[canvas->clip_depth - 1];
        if(clip.w > 0 && clip.h > 0) {
            if(slot == hovered || slot == expanded)
                gui_canvas_fill(canvas, area.x, area.y, area.w, area.h, SHELL_PANEL_HOVER);
            slot->applet->draw(canvas, area);
        }
        gui_canvas_clip_pop(canvas);
    }
}

static applet_slot_t *slot_at(int x, int y) {
    for(size_t i = 0; i < SLOT_COUNT; ++i) {
        gui_rect_t a = slots[i].area;
        if(x >= a.x && x < a.x + a.w && y >= a.y && y < a.y + a.h)
            return &slots[i];
    }
    return NULL;
}

void shell_applets_motion(gui_window_t *panel, gui_redraw_t *dirty, int x, int y) {
    applet_slot_t *slot = slot_at(x, y);
    if(slot && !slot->applet->draw_details && !slot->applet->click)
        slot = NULL;
    if(hovered == slot)
        return;
    if(hovered)
        gui_redraw_add(dirty, panel, hovered->area);
    hovered = slot;
    if(hovered)
        gui_redraw_add(dirty, panel, hovered->area);
}

void shell_applets_close(gui_window_t *panel, gui_redraw_t *dirty) {
    if(!popup)
        return;
    if(expanded && expanded->applet->close_details)
        expanded->applet->close_details();
    gui_destroy(popup);
    gui_redraw_add(dirty, panel, expanded->area);
    popup = NULL;
    expanded = NULL;
    popup_dirty = (gui_redraw_t){0};
}

int shell_applets_click(gui_window_t *panel, gui_redraw_t *dirty, int x, int y) {
    applet_slot_t *slot = slot_at(x, y);
    if(slot && !slot->applet->draw_details && slot->applet->click) {
        shell_applets_close(panel, dirty);
        return slot->applet->click();
    }
    if(!slot || !slot->applet->draw_details)
        return 0;
    int was_expanded = expanded == slot;
    shell_applets_close(panel, dirty);
    if(was_expanded)
        return 1;
    int w = slot->applet->details_width, h = slot->applet->details_height;
    if(slot->applet->details_size)
        slot->applet->details_size(&w, &h);
    if(w > panel->canvas.width)
        w = panel->canvas.width;
    int left = slot->area.x + slot->area.w - w;
    popup = gui_create_popup(panel, left > 0 ? left : 0, -h, w, h);
    if(popup) {
        expanded = slot;
        if(slot->applet->open_details)
            slot->applet->open_details(popup, &popup_dirty);
        gui_redraw_add(dirty, panel, slot->area);
        gui_redraw_all(&popup_dirty);
    }
    return 1;
}

int shell_applets_event(gui_window_t *panel, gui_redraw_t *dirty, const gui_event_t *ev) {
    if(!popup || ev->win != popup->id)
        return 0;
    if(expanded && expanded->applet->event_details &&
       expanded->applet->event_details(popup, &popup_dirty, ev))
        return 1;
    if(ev->type == GUI_POPUP_DONE ||
       (ev->type == GUI_KEY && ev->ch == 27 && ev->value != 0))
        shell_applets_close(panel, dirty);
    return 1;
}

void shell_applets_refresh(const shell_applet_t *applet) {
    for(size_t i = 0; i < SLOT_COUNT; ++i)
        if(slots[i].applet == applet)
            slots[i].next_update = 0;
}
