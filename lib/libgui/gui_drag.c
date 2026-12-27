/* Drag and drop for widgets and programs (lib/libgui/include/gui_drag.h) */
#include <gui_drag.h>
#include <gui_draw.h>
#include <gui_edit.h>
#include <gui_text.h>
#include <input.h>
#include <stdlib.h>
#include <string.h>

#define PULL        4       /* Pixels the pointer moves before a press drags. */
#define LEFT_HELD   1       /* GUI_MOTION code = held buttons, bit 0 = left. */
#define LABEL_TEXT  64      /* Bytes of the text a label shows. */
#define LABEL_H     22
#define C_LABEL     0x2D394B
#define C_BORDER    0x5794E8
#define C_TEXT      0xE8EDF5

int gui_drag_has(const gui_event_t *ev, const char *kind) {
    size_t n = strlen(kind);
    if(ev->type != GUI_DRAG_OVER) return 0;
    for(const char *p = ev->text; *p; ) {
        const char *end = strchr(p, ' ');
        if(!end) return 0;
        if((size_t)(end - p) == n && memcmp(p, kind, n) == 0) return 1;
        p = end + 1;
    }
    return 0;
}

unsigned gui_drag_take(const gui_event_t *ev, const char *kind, unsigned preferred) {
    unsigned action = ev->code & preferred ? preferred : ev->code;
    if(!action || !gui_drag_has(ev, kind)) return 0;
    return gui_drag_answer(kind, action) == 0 ? action : 0;
}

char *gui_drop_files(void) {
    size_t n;
    char *paths = gui_drop_read(&n);
    /* gui_drop_read put a 0 after them: the end of the list. */
    int good = paths && n && !paths[n - 1];
    for(const char *p = paths; good && p < paths + n; p += strlen(p) + 1) good = *p == '/';
    if(good) return paths;
    free(paths);
    return NULL;
}

int gui_drag_open(const gui_event_t *ev, void (*open)(const char *path)) {
    if(ev->type == GUI_DRAG_OVER) return gui_drag_take(ev, GUI_KIND_FILES, GUI_DRAG_COPY) != 0;
    if(ev->type != GUI_DROP || strcmp(ev->text, GUI_KIND_FILES) != 0) return 0;
    char *paths = gui_drop_files();
    /* Said before the work: the source doesn't wait for it. */
    if(paths) gui_drop_finish(GUI_DRAG_COPY);
    for(const char *p = paths; p && *p; p += strlen(p) + 1) open(p);
    free(paths);
    return 1;
}

int gui_drag_began(gui_drag_press_t *press, const gui_event_t *ev) {
    if(ev->type == GUI_BUTTON) {
        press->armed = 0;
        press->x = ev->x;
        press->y = ev->y;
        return 0;
    }
    if(ev->type != GUI_MOTION || !press->armed) return 0;
    int64_t dx = (int64_t)ev->x - press->x, dy = (int64_t)ev->y - press->y;
    if(!(ev->code & LEFT_HELD)) press->armed = 0;
    if(!press->armed || dx * dx + dy * dy < PULL * PULL) return 0;
    press->armed = 0;
    return 1;
}

int gui_widget_drag(gui_widget_t *widget, const gui_drag_data_t *data, int count, unsigned actions,
                    gui_buffer_t *picture, int x, int y) {
    gui_widgets_t *tree = widget->tree;
    if(!tree || gui_drag_start(tree->window, data, count, actions, picture, x, y) < 0) return -1;
    /* No release will come. */
    if(tree->capture) gui_widget_invalidate(tree->capture);
    tree->capture = NULL;
    tree->drag_source = widget;
    return 0;
}

int gui_widget_drag_files(gui_widget_t *widget, const char *paths, size_t size,
                          gui_buffer_t *picture, int x, int y) {
    char *text = malloc(size);
    if(!text) return -1;
    memcpy(text, paths, size);
    for(size_t i = 0; i + 1 < size; i++)
        if(!text[i]) text[i] = '\n';
    gui_drag_data_t data[] = {{GUI_KIND_FILES, paths, size}, {GUI_KIND_TEXT, text, size - 1}};
    int r = gui_widget_drag(widget, data, 2, GUI_DRAG_COPY | GUI_DRAG_MOVE, picture, x, y);
    free(text);
    return r;
}

int gui_drag_label(gui_buffer_t *out, const char *text, size_t length) {
    char shown[LABEL_TEXT + 4];
    size_t n = length < LABEL_TEXT ? length : LABEL_TEXT;
    memcpy(shown, text, n);
    if(n < length) {
        while(n > 0 && ((unsigned char)text[n] & 0xC0) == 0x80) n--;    /* No half characters. */
        memcpy(shown + n, "...", 3);
        n += 3;
    }
    shown[n] = 0;
    for(size_t i = 0; i < n; i++)
        if((unsigned char)shown[i] < ' ') shown[i] = ' ';
    int room = gui_text_width(shown, 1), w = room + 16;
    if(w > GUI_DRAG_MAX_W) w = GUI_DRAG_MAX_W;
    if(w < 24) w = 24;
    if(gui_buffer_create(out, w, LABEL_H) < 0) return -1;
    gui_canvas_t c;
    gui_canvas_init(&c, out->pixels, w, LABEL_H, w);
    gui_canvas_fill(&c, 0, 0, w, LABEL_H, C_BORDER);
    gui_canvas_fill(&c, 1, 1, w - 2, LABEL_H - 2, C_LABEL);
    gui_canvas_text_ellipsized(&c, 8, 5, w - 16, shown, C_TEXT, 1);
    return 0;
}
