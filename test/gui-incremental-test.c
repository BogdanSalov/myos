/* Host tests. Supply a TrueType font on stdin (e.g. DejaVuSans.ttf). */
#include <gui_regions.h>
#include <gui_controls.h>
#include <gui_layout.h>
#include <gui_theme.h>
#include <gui_event_route.h>
#include <gui_rich_text.h>
#include <gui_tooltip.h>
#include <gui_color_picker.h>
#include <gui_animation.h>
#include <gui_drag.h>
#include <gui_edit.h>
#include <gui_menubar.h>
#include <gui_action.h>
#include <gui_app.h>
#include <gui_table.h>
#include <clipboard.h>
#include <stdlib.h>
#include <limits.h>
#include <input.h>
#include <gui.h>
#include <vtscreen.h>
#include <gui_terminal.h>
#include <fb.h>
#include "../lib/libgui/gui_font_internal.h"
#include <unistd.h>
#include <string.h>
#include <myos.h>

#define CHECK(expr) do { if(!(expr)) return __LINE__; } while(0)

static int terminal(void) {
    vtscreen_t vt;
    vt_span_t s;
    CHECK(!vt_init(&vt, 80, 3, 10));
    for(int y=0; y<3; y++)
        CHECK(vt_take_span(&vt, y, &s) && s.first == 0 && s.end == 80);
    vt_feed(&vt, "a", 1);
    CHECK(vt_take_span(&vt, 0, &s) && s.first == 0 && s.end == 2);
    CHECK(!vt_any_dirty(&vt));
    vt_feed(&vt, "\033[2;6H", 6);
    CHECK(vt_take_span(&vt, 0, &s) && s.first == 1 && s.end == 2);
    CHECK(vt_take_span(&vt, 1, &s) && s.first == 5 && s.end == 6);
    vt_feed(&vt, "\033[2@", 4);
    CHECK(vt_take_span(&vt, 1, &s) && s.first == 5 && s.end == 80);
    vt_feed(&vt, "\033[?25l", 6);
    CHECK(vt_take_span(&vt, 1, &s) && s.first == 5 && s.end == 6);
    vt_feed(&vt, "я", 2);
    CHECK(vt_take_span(&vt, 1, &s) && s.first == 5 && s.end == 6);
    CHECK(!vt_any_dirty(&vt));
    vt_free(&vt);
    return 0;
}

static int selected_text(vtscreen_t *vt, const char *want) {
    size_t n;
    char *text = vt_selection_text(vt, &n);
    int same = text ? n == strlen(want) && !strcmp(text, want) : !*want;
    free(text);
    return same;
}

static int terminal_selection(void) {
    vtscreen_t vt;
    CHECK(!vt_init(&vt, 8, 3, 2));
    vt_feed(&vt, "ab  \r\nls /usr/lib", 17);     /* the path wraps to a second row */
    vt_select_start(&vt, 6, 1, 0, VT_SELECT_WORDS);
    CHECK(selected_text(&vt, "/usr/lib"));
    vt_select_start(&vt, 1, 0, 0, VT_SELECT_CHARS);
    CHECK(!vt_has_selection(&vt));
    vt_select_extend(&vt, 1, 2, 1);
    CHECK(selected_text(&vt, "b\nls /usr/li") && vt_is_selected(&vt, 0, 1) && !vt_is_selected(&vt, 0, 0));
    vt_select_extend(&vt, 0, 0, 0);     /* back over the start */
    CHECK(selected_text(&vt, "a"));
    vt_select_start(&vt, 0, 1, 0, VT_SELECT_LINES);
    CHECK(selected_text(&vt, "ls /usr/lib"));
    vt_feed(&vt, "\r\nx\r\n", 5);          /* it scrolls away with its text */
    CHECK(vt.hist_len == 2 && selected_text(&vt, "ls /usr/lib"));
    vt_set_view(&vt, 2);
    CHECK(vt_is_selected(&vt, 0, 1) && !vt_is_selected(&vt, 0, 0));
    vt_feed(&vt, "\033[1;1Hq", 7);       /* written over */
    CHECK(!vt_has_selection(&vt));
    vt_free(&vt);
    return 0;
}

static int clicked = -1;
static void select_row(int index) { clicked = index; }

static int list_input(void) {
    gui_window_t win = {.canvas = {.width = 100, .height = 100}};
    gui_redraw_t damage = {0};
    gui_widgets_t tree;
    gui_widgets_init(&tree, &win, &damage);
    gui_list_view_t list;
    gui_list_view_init(&list, 10, NULL, select_row);
    gui_widget_set_bounds(&list.widget, (gui_rect_t){0, 0, 100, 100});
    CHECK(!gui_widget_attach(&tree.root, &list.widget));
    gui_list_view_update(&list, 20, 2, 0);
    damage = (gui_redraw_t){0};
    gui_event_t event = {.type = GUI_MOTION, .x = 10, .y = 34};
    gui_widgets_event(&tree, &event);
    event.type = GUI_BUTTON;
    event.code = BTN_LEFT;
    event.value = 1;
    CHECK(gui_widgets_event(&tree, &event));
    event.value = 0;
    CHECK(gui_widgets_event(&tree, &event));
    CHECK(clicked == 5 && !gui_redraw_pending(&damage));
    return 0;
}

/* gui_text.c needs fontd; the field only measures text. */
int gui_text_width(const char *text, int scale) {
    int n = 0;
    for(; *text; text++) n += ((unsigned char)*text & 0xC0) != 0x80;
    return n * 7 * scale;
}

int gui_canvas_text_ellipsized(gui_canvas_t *canvas, int x, int y, int max_width,
                               const char *text, uint32_t color, int scale) {
    (void)canvas; (void)x; (void)y; (void)max_width; (void)text; (void)color; (void)scale;
    return 0;
}

/* clipd, without the service. */
static char board[64];
static size_t board_size;
mx_status_t clipboard_set(mx_handle_t registry, uint32_t format, const void *data, size_t size) {
    (void)registry; (void)format;
    memcpy(board, data, size);
    board_size = size;
    return MX_OK;
}
mx_status_t clipboard_get(mx_handle_t registry, uint32_t format, char **data, size_t *size) {
    (void)registry; (void)format;
    *data = calloc(1, board_size + 1);
    memcpy(*data, board, board_size);
    *size = board_size;
    return MX_OK;
}
mx_status_t clipboard_info(mx_handle_t registry, uint32_t format, size_t *size) {
    (void)registry; (void)format;
    *size = board_size;
    return MX_OK;
}
static gui_menu_activate_t mock_menu;
static void *mock_data;
static unsigned mock_flags;
static gui_menu_owner_t mock_owner;
int gui_menu_open(gui_window_t *parent, int x, int y, const gui_menu_item_t *items, int count,
                  gui_menu_activate_t activate, void *data) {
    (void)parent; (void)x; (void)y;
    gui_menu_close();
    mock_menu = activate; mock_data = data;
    mock_flags = count ? items[0].flags : 0;
    return 0;
}
void gui_menu_close(void) {
    gui_menu_owner_t owner = mock_owner;
    mock_owner = (gui_menu_owner_t){0};
    mock_menu = NULL; mock_data = NULL;
    if(owner.closed) owner.closed(owner.data);
}
void gui_menu_cancel(gui_menu_activate_t activate, void *data) {
    if(mock_menu == activate && mock_data == data) gui_menu_close();
}
void gui_menu_cancel_owner(void *data) {
    if(mock_owner.closed && mock_owner.data == data) gui_menu_close();
}
void gui_menu_set_owner(const gui_menu_owner_t *owner, int first) {
    (void)first; mock_owner = owner ? *owner : (gui_menu_owner_t){0};
}
int gui_menu_event(const gui_event_t *ev) { (void)ev; return 0; }
int gui_menu_mnemonic(const char *label, char *out, size_t size) {
    int key = -1; size_t n = 0;
    for(; label && *label && n + 1 < size; label++) {
        if(*label == '&' && label[1]) { label++; if(*label != '&' && key < 0) key = (int)n; }
        out[n++] = *label;
    }
    if(size) out[n] = 0;
    return key;
}
int gui_menu_mnemonic_key(const char *label, unsigned code) {
    char text[64]; int i = gui_menu_mnemonic(label, text, sizeof(text));
    return i >= 0 && (code == KC_F && text[i] == 'F');
}
void gui_menu_draw_label(gui_renderer_t *r, int x, int y, int width, const char *label, uint32_t color) {
    gui_render_text(r, x, y, width, label, color, 1);
}
unsigned long ticks(void) {
    static unsigned long now;
    return now += 1000;
}

/* The compositor's part of a drag: what was dragged, answered and finished. */
static char dragged[64];
static size_t dragged_size;
static unsigned answered, finished;
int gui_drag_start(gui_window_t *win, const gui_drag_data_t *data, int count, unsigned actions,
                   gui_buffer_t *picture, int x, int y) {
    (void)win; (void)count; (void)actions; (void)picture; (void)x; (void)y;
    memcpy(dragged, data->data, dragged_size = data->size);
    return 0;
}
int gui_drag_answer(const char *kind, unsigned action) { (void)kind; answered = action; return 0; }
void gui_drop_finish(unsigned action) { finished = action; }
char *gui_drop_read(size_t *size) {
    char *data = calloc(1, dragged_size + 1);
    memcpy(data, dragged, *size = dragged_size);
    return data;
}
int gui_buffer_create(gui_buffer_t *b, int w, int h) { (void)b; (void)w; (void)h; return -1; }
void gui_buffer_free(gui_buffer_t *b) { (void)b; }

static int key(gui_widgets_t *tree, uint32_t code, uint32_t ch) {
    gui_event_t event = {.type = GUI_KEY, .code = code, .ch = ch, .value = 1};
    return gui_widgets_event(tree, &event);
}

static int text_field(void) {
    gui_window_t win = {.canvas = {.width = 100, .height = 30}};
    gui_redraw_t damage = {0};
    gui_widgets_t tree;
    gui_widgets_init(&tree, &win, &damage);
    char buffer[8] = "";
    gui_text_field_t field;
    gui_text_field_init(&field, (gui_rect_t){0, 0, 40, 20}, buffer, sizeof(buffer), 0);
    CHECK(!gui_widget_attach(&tree.root, &field.widget));
    gui_widget_focus(&tree, &field.widget);
    CHECK(key(&tree, 0, 'a') && key(&tree, 0, 0x44f) && key(&tree, 0, 'b'));
    CHECK(!strcmp(buffer, "a\xd1\x8f" "b") && field.cursor == 4);
    CHECK(key(&tree, KC_LEFT, KEY_LEFT) && key(&tree, KC_BACKSPACE, '\b'));
    CHECK(!strcmp(buffer, "ab") && field.cursor == 1);
    CHECK(!key(&tree, KC_UP, KEY_UP) && !key(&tree, KC_ESC, 27));
    for(int i = 0; i < 8; i++) key(&tree, 0, 'x');
    CHECK(field.length == 7 && field.scroll > 0);  /* full buffer, scrolled */
    field.flags = GUI_TEXT_FIELD_ASCII;
    gui_text_field_set_text(&field, "");
    CHECK(key(&tree, 0, 0x44f) && field.length == 0 && !buffer[1]);
    return 0;
}

static int ctrl(gui_widgets_t *tree, uint32_t code) {
    gui_event_t event = {.type = GUI_KEY, .code = code, .value = 1, .mods = INPUT_MOD_CTRL};
    return gui_widgets_event(tree, &event);
}

static void drag(gui_widgets_t *tree, int y, int from, int to) {
    gui_event_t event = {.type = GUI_BUTTON, .code = BTN_LEFT, .value = 1, .x = from, .y = y};
    gui_widgets_event(tree, &event);
    event = (gui_event_t){.type = GUI_MOTION, .x = to, .y = y};
    gui_widgets_event(tree, &event);
    event = (gui_event_t){.type = GUI_BUTTON, .code = BTN_LEFT, .x = to, .y = y};
    gui_widgets_event(tree, &event);
}

/* What every program gets from the widgets without code of its own. */
static int copy_paste(void) {
    gui_window_t win = {.canvas = {.width = 200, .height = 60}};
    gui_redraw_t damage = {0};
    gui_widgets_t tree;
    gui_widgets_init(&tree, &win, &damage);
    char buffer[16] = "one two";
    gui_text_field_t field;
    gui_label_t label;
    gui_text_field_init(&field, (gui_rect_t){0, 0, 200, 20}, buffer, sizeof(buffer), 0);
    gui_label_init(&label, (gui_rect_t){0, 30, 200, 16}, "status text", 0);
    CHECK(!gui_widget_attach(&tree.root, &field.widget) && !gui_widget_attach(&tree.root, &label.widget));
    drag(&tree, 10, 6 + 4 * 7, 6 + 7 * 7);
    CHECK(ctrl(&tree, KC_X) && !strcmp(buffer, "one ") && board_size == 3 && !memcmp(board, "two", 3));
    CHECK(ctrl(&tree, KC_V) && ctrl(&tree, KC_V) && !strcmp(buffer, "one twotwo"));
    CHECK(ctrl(&tree, KC_A) && ctrl(&tree, KC_V) && !strcmp(buffer, "two"));
    memcpy(board, "a\nb\n", board_size = 4);
    CHECK(ctrl(&tree, KC_V) && !strcmp(buffer, "twoa b"));
    field.flags = GUI_TEXT_FIELD_PASSWORD;
    CHECK(ctrl(&tree, KC_A) && ctrl(&tree, KC_C) && board_size == 4);
    drag(&tree, 35, 0, 6 * 7);
    CHECK(ctrl(&tree, KC_C) && board_size == 6 && !memcmp(board, "status", 6));
    return 0;
}

/* Selected text dragged in one field, then into another one. */
static unsigned drop_at(gui_widgets_t *tree, int x, int y, unsigned action) {
    gui_event_t event = {.type = GUI_DRAG_OVER, .x = x, .y = y, .code = action, .text = GUI_KIND_TEXT " "};
    answered = finished = 0;
    if(gui_widgets_event(tree, &event) && answered) {
        event = (gui_event_t){.type = GUI_DROP, .x = x, .y = y, .code = answered, .text = GUI_KIND_TEXT};
        gui_widgets_event(tree, &event);
    }
    event = (gui_event_t){.type = GUI_DRAG_END, .code = finished};
    gui_widgets_event(tree, &event);
    return finished;
}

static int drag_text(void) {
    gui_window_t win = {.canvas = {.width = 200, .height = 60}};
    gui_redraw_t damage = {0};
    gui_widgets_t tree;
    gui_widgets_init(&tree, &win, &damage);
    char from[16] = "one two", to[16] = "->";
    gui_text_field_t source, target;
    gui_text_field_init(&source, (gui_rect_t){0, 0, 200, 20}, from, sizeof(from), 0);
    gui_text_field_init(&target, (gui_rect_t){0, 30, 200, 20}, to, sizeof(to), 0);
    CHECK(!gui_widget_attach(&tree.root, &source.widget) && !gui_widget_attach(&tree.root, &target.widget));
    drag(&tree, 10, 6 + 4 * 7, 6 + 7 * 7);
    gui_event_t press = {.type = GUI_BUTTON, .code = BTN_LEFT, .value = 1, .x = 6 + 5 * 7, .y = 10};
    gui_event_t pull = {.type = GUI_MOTION, .code = 1, .x = 6 + 6 * 7, .y = 10};
    CHECK(gui_widgets_event(&tree, &press) && gui_widgets_event(&tree, &pull));
    CHECK(dragged_size == 3 && !memcmp(dragged, "two", 3));
    CHECK(drop_at(&tree, 6, 10, GUI_DRAG_COPY | GUI_DRAG_MOVE) == GUI_DRAG_MOVE && !strcmp(from, "twoone "));
    press.x = pull.x = 6 + 7;
    pull.x += 20;
    CHECK(gui_widgets_event(&tree, &press) && gui_widgets_event(&tree, &pull));
    CHECK(drop_at(&tree, 6 + 2 * 7, 40, GUI_DRAG_MOVE) == GUI_DRAG_MOVE);
    CHECK(!strcmp(to, "->two") && !strcmp(from, "one "));
    return 0;
}

static int regions(void) {
    gui_rect_t r[GUI_DAMAGE_MAX];
    int n = 0;
    CHECK(sizeof(gui_msg_t) == 40 + GUI_TITLE_LEN);
    for(int i=0; i<32; i++) {
        gui_region_add(r, &n, GUI_DAMAGE_MAX, (gui_rect_t){i*5, (i%3)*10, 2, 2});
        CHECK(n <= GUI_DAMAGE_MAX);
        if(i == 1) CHECK(n == 2);
        for(int j=0; j<=i; j++) {
            int matches = 0;
            for(int k=0; k<n; k++)
                if(r[k].x <= j*5 && r[k].x+r[k].w >= j*5+2 &&
                   r[k].y <= (j%3)*10 && r[k].y+r[k].h >= (j%3)*10+2)
                    matches++;
            CHECK(matches == 1);
        }
    }
    return 0;
}

static unsigned char data[4*1024*1024];
static uint32_t full[200*32], clipped[200*32];

static int ukrainian_text(gui_font_t *font) {
    const char text[] = "АБВГҐДЕЄЖЗИІЇЙКЛМНОПРСТУФХЦЧШЩЬЮЯ"
                        "абвгґдеєжзиіїйклмнопрстуфхцчшщьюя";
    vtscreen_t vt;
    CHECK(gui_font_preference(font, 1) >= 2);
    CHECK(!vt_init(&vt, 80, 3, 0));
    for(unsigned i = 0; i < sizeof(text) - 1; i++)
        vt_feed(&vt, text + i, 1);
    gui_canvas_t c;
    uint32_t pixels[8 * 14];
    CHECK(!gui_canvas_init(&c, pixels, 8, 14, 8));
    for(int i = 0; i < 66; i++) {
        vt_cell_t cell = vt_cell(&vt, i, 0);
        int len;
        CHECK(cell.ch == utf8_decode(text + 2 * i, 2, &len) && len == 2);
        CHECK(fb_font_codepoint(fb_font_slot(cell.ch)) == cell.ch);
        memset(pixels, 0, sizeof(pixels));
        gui_terminal_glyph(font, &c, 0, 0, 1, cell.ch, 0xffffff);
        int visible = 0;
        for(int j = 0; j < 8 * 14; j++)
            visible |= pixels[j] != 0;
        CHECK(visible);
    }
    vt_free(&vt);
    return 0;
}

static int font_test(void) {
    gui_font_t *font;
    size_t bytes = 0;
    long n;
    while((n = read(0, data+bytes, sizeof(data)-bytes)) > 0) bytes += n;
    CHECK(!gui_font_create(&font, data, bytes, 18));
    const char *text = "AVATAR Привіт";
    int dots = gui_font_width(font, "...");
    for(int limit = dots; limit < 140; limit++) {
        size_t best = 0;
        for(size_t i=0; i<=strlen(text); i++) {
            if((text[i] & 0xc0) == 0x80) continue;
            char candidate[64];
            memcpy(candidate, text, i);
            memcpy(candidate+i, "...", 4);
            if(gui_font_width(font, candidate) <= limit) best = i;
        }
        CHECK(gui_font_fit_dots(font, text, limit, dots) == best);
    }
    gui_canvas_t c;
    CHECK(!gui_canvas_init(&c, full, 190, 32, 200));
    int end = gui_font_draw(font, &c, -3, 21, text, 0xabcdef);
    CHECK(end > 0);
    CHECK(!gui_canvas_init(&c, clipped, 190, 32, 200));
    CHECK(!gui_canvas_clip_push(&c, 6, 10, 77, 9));
    CHECK(gui_font_draw(font, &c, -3, 21, text, 0xabcdef) == end);
    for(int y=0; y<32; y++) for(int x=0; x<200; x++) {
        int at = y*200+x;
        CHECK(clipped[at] == (x>=6 && x<83 && y>=10 && y<19 ? full[at] : 0));
    }
    /* Kerning, and the dots of a letter made of two glyphs */
    CHECK(gui_font_width(font, "AV") < gui_font_width(font, "A") + gui_font_width(font, "V"));
    CHECK(!gui_font_set_size(font, 24));
    for(int i=0; i<2; i++) {
        uint32_t *pixels = i ? clipped : full;
        memset(pixels, 0, sizeof(full));
        CHECK(!gui_canvas_init(&c, pixels, 190, 32, 200));
        CHECK(gui_font_draw(font, &c, 2, 26, i ? "Ї" : "І", 0xffffff) > 0);
    }
    CHECK(memcmp(full, clipped, sizeof(full)));
    gui_font_profile_t profile;
    gui_font_profile_read(&profile);
    CHECK(profile.glyphs && !profile.blend_ns && !profile.rasterize_ns);
    CHECK(!ukrainian_text(font));
    gui_font_destroy(font);
    return 0;
}

static void switch_changed(gui_switch_t *s) { (*(int *)s->data)++; }
static void segmented_changed(gui_segmented_t *s) { (*(int *)s->data)++; }
static void stepper_changed(gui_stepper_t *s) { (*(int *)s->data)++; }

static void control_click(gui_widgets_t *tree, int x, int y) {
    gui_event_t ev = {.type = GUI_BUTTON, .code = BTN_LEFT, .value = 1, .x = x, .y = y};
    gui_widgets_event(tree, &ev);
    ev.value = 0;
    gui_widgets_event(tree, &ev);
}

static int controls_submit(void *target, const gui_draw_frame_t *frame) {
    (void)target;
    return frame->count > 0 ? 0 : -1;
}

static int extra_controls(void) {
    gui_window_t win = {.canvas = {.width = 200, .height = 100}};
    gui_redraw_t damage = {0};
    gui_widgets_t tree;
    gui_widgets_init(&tree, &win, &damage);
    int changes = 0;
    gui_switch_t s;
    gui_switch_init(&s, (gui_rect_t){0, 0, 100, 24}, "Wi-Fi", 0, switch_changed, &changes);
    CHECK(!gui_widget_attach(&tree.root, &s.widget));
    control_click(&tree, 5, 5);
    CHECK(s.checked && changes == 1);
    gui_event_t ev = {.type = GUI_KEY, .code = KC_SPACE, .value = 1};
    CHECK(gui_widgets_event(&tree, &ev));
    CHECK(!s.checked && changes == 2);
    ev.value = 2;
    CHECK(gui_widgets_event(&tree, &ev) && !s.checked && changes == 2);
    gui_switch_set(&s, 7);
    CHECK(s.checked && changes == 2);
    s.disabled = 1;
    control_click(&tree, 5, 5);
    CHECK(s.checked && changes == 2);

    const char *labels[] = {"One", "Two", "Three"};
    gui_segmented_t segments;
    gui_segmented_init(&segments, (gui_rect_t){0, 25, 100, 24}, labels, 3, 99,
                       segmented_changed, &changes);
    CHECK(segments.selected == 0 && !gui_widget_attach(&tree.root, &segments.widget));
    control_click(&tree, 33, 30);
    CHECK(segments.selected == 0 && changes == 2);
    control_click(&tree, 34, 30);
    CHECK(segments.selected == 1 && changes == 3);
    control_click(&tree, 67, 30);
    CHECK(segments.selected == 2 && changes == 4);
    ev = (gui_event_t){.type = GUI_KEY, .code = KC_HOME, .value = 1};
    CHECK(gui_widgets_event(&tree, &ev) && segments.selected == 0 && changes == 5);
    gui_segmented_set(&segments, 2);
    gui_segmented_set(&segments, -1);
    CHECK(segments.selected == 2 && changes == 5);
    gui_segmented_t empty;
    gui_segmented_init(&empty, (gui_rect_t){0}, NULL, 4, 0, NULL, NULL);
    CHECK(empty.count == 0 && empty.selected == -1);

    gui_stepper_t stepper;
    gui_stepper_init(&stepper, (gui_rect_t){0, 50, 100, 24}, -5, 10, 3, 0,
                     stepper_changed, &changes);
    CHECK(!gui_widget_attach(&tree.root, &stepper.widget));
    control_click(&tree, 99, 55);
    CHECK(stepper.value == 3 && changes == 6);
    control_click(&tree, 0, 55);
    CHECK(stepper.value == 0 && changes == 7);
    ev = (gui_event_t){.type = GUI_WHEEL, .x = 40, .y = 55, .value = 100};
    CHECK(gui_widgets_event(&tree, &ev) && stepper.value == 10 && changes == 8);
    CHECK(gui_widgets_event(&tree, &ev) && changes == 8);
    ev = (gui_event_t){.type = GUI_KEY, .code = KC_HOME, .value = 1};
    CHECK(gui_widgets_event(&tree, &ev) && stepper.value == -5 && changes == 9);
    gui_stepper_set(&stepper, 100);
    CHECK(stepper.value == 10 && changes == 9);
    stepper.disabled = 1;
    control_click(&tree, 0, 55);
    CHECK(stepper.value == 10 && changes == 9);

    gui_stepper_t wide;
    gui_stepper_init(&wide, (gui_rect_t){100, 50, 100, 24}, INT_MIN, INT_MAX, INT_MAX, 0,
                     NULL, NULL);
    CHECK(!gui_widget_attach(&tree.root, &wide.widget));
    ev = (gui_event_t){.type = GUI_WHEEL, .x = 150, .y = 55, .value = INT_MIN};
    CHECK(gui_widgets_event(&tree, &ev) && wide.value == INT_MIN);
    ev.value = INT_MAX;
    CHECK(gui_widgets_event(&tree, &ev) && wide.value == INT_MAX);
    gui_stepper_t fixed;
    gui_stepper_init(&fixed, (gui_rect_t){0}, 5, 1, 0, -9, NULL, NULL);
    CHECK(fixed.min == 5 && fixed.max == 5 && fixed.step == 1 && fixed.value == 5);

    static const gui_renderer_ops_t ops = {.submit = controls_submit};
    gui_renderer_t renderer;
    gui_renderer_init(&renderer, &ops, NULL);
    CHECK(!gui_renderer_begin(&renderer, (gui_rect_t){0, 0, 200, 100}));
    gui_widgets_paint(&tree, &renderer);
    CHECK(!gui_renderer_end(&renderer));
    gui_renderer_destroy(&renderer);
    return 0;
}

static int advanced_controls(void) {
    gui_window_t win = {.canvas = {.width = 240, .height = 160}};
    gui_redraw_t damage = {0};
    gui_widgets_t tree;
    gui_widgets_init(&tree, &win, &damage);
    const char *labels[] = {"A&B", "Other"};
    gui_combo_t combo;
    gui_combo_init(&combo, (gui_rect_t){0, 0, 100, 24}, labels, 2, 0, NULL, NULL);
    CHECK(!gui_widget_attach(&tree.root, &combo.widget));
    control_click(&tree, 5, 5);
    CHECK(mock_menu && (mock_flags & GUI_MENU_LITERAL));
    mock_menu(1, mock_data);
    CHECK(combo.selected == 1);
    gui_widget_set_hidden(&combo.widget, 1);
    CHECK(!mock_menu);
    gui_widget_set_hidden(&combo.widget, 0);
    control_click(&tree, 5, 5);
    CHECK(mock_menu);
    gui_widget_detach(&combo.widget);
    CHECK(!mock_menu);

    gui_tree_item_t items[] = {{"root", 0, 0}, {"branch", 1, 1}, {"leaf", 2, 0}, {"next", 0, 0}};
    gui_tree_view_t view;
    gui_tree_view_init(&view, (gui_rect_t){0, 0, 100, 80}, 20, NULL, NULL);
    CHECK(!gui_widget_attach(&tree.root, &view.widget));
    CHECK(!gui_tree_view_update(&view, items, 4));
    gui_tree_view_select(&view, 2);
    CHECK(view.selected == -1);
    control_click(&tree, 8, 5);
    CHECK(items[0].expanded && view.selected == 0);
    CHECK(key(&tree, KC_RIGHT, 0) && view.selected == 1);
    CHECK(key(&tree, KC_RIGHT, 0) && view.selected == 2);
    gui_tree_view_expand(&view, 0, 0);
    CHECK(view.selected == 0 && !items[0].expanded);
    gui_tree_item_t bad = {"bad", 2, 0};
    CHECK(gui_tree_view_update(&view, &bad, 1) < 0 && view.count == 4);
    gui_widget_detach(&view.widget);

    gui_box_t box;
    gui_box_init(&box, (gui_rect_t){0, 0, 100, 30}, GUI_HORIZONTAL, 2, 4);
    gui_widget_t a, b;
    gui_widget_init(&a, NULL, (gui_rect_t){0});
    gui_widget_init(&b, NULL, (gui_rect_t){0});
    CHECK(!gui_widget_attach(&tree.root, &box.widget));
    CHECK(!gui_widget_attach(&box.widget, &a) && !gui_widget_attach(&box.widget, &b));
    CHECK(a.bounds.x == 2 && a.bounds.w == 46 && b.bounds.x == 52 && b.bounds.w == 46);
    gui_widget_set_bounds(&box.widget, (gui_rect_t){0, 0, 120, 30});
    CHECK(a.bounds.w == 56 && b.bounds.x == 62);
    gui_widget_detach(&a);
    CHECK(b.bounds.x == 2 && b.bounds.w == 116);
    gui_widget_detach(&box.widget);

    gui_split_view_t split;
    gui_split_view_init(&split, (gui_rect_t){0, 0, 206, 100}, GUI_HORIZONTAL, 500, 20, 30, NULL, NULL);
    CHECK(!gui_split_view_attach(&tree.root, &split));
    CHECK(split.first.bounds.w == 100 && split.second.bounds.x == 106);
    gui_split_view_set(&split, 1000);
    CHECK(split.first.bounds.w == 170 && split.second.bounds.w == 30);
    gui_widget_set_bounds(&split.widget, (gui_rect_t){0, 0, 26, 100});
    CHECK(split.first.bounds.w + split.second.bounds.w == 20);
    gui_widget_detach(&split.widget);

    gui_scroll_view_t scroll;
    gui_scroll_view_init(&scroll, (gui_rect_t){0, 0, 100, 80}, 300, 200);
    CHECK(!gui_scroll_view_attach(&tree.root, &scroll));
    gui_event_t wheel = {.type = GUI_WHEEL, .x = 10, .y = 10, .value = -1};
    CHECK(gui_widgets_event(&tree, &wheel) && scroll.y == 32 && scroll.content.bounds.y == -32);
    wheel.mods = INPUT_MOD_SHIFT;
    CHECK(gui_widgets_event(&tree, &wheel) && scroll.x == 32);
    gui_scroll_view_set(&scroll, INT_MAX, INT_MAX);
    CHECK(scroll.x == 200 && scroll.y == 120);
    gui_widget_set_bounds(&scroll.widget, (gui_rect_t){0, 0, 300, 200});
    CHECK(!scroll.x && !scroll.y);
    gui_widget_detach(&scroll.widget);

    gui_animation_t anim;
    gui_animation_start(&anim, INT_MIN, INT_MAX, 100, 100, GUI_ANIMATION_LINEAR);
    CHECK(!gui_animation_sample(&anim, 100) && anim.running);
    CHECK(gui_animation_deadline(&anim, 100, 16) == 116);
    CHECK(gui_animation_deadline(&anim, 195, 16) == 200);
    CHECK(gui_animation_sample(&anim, 150) && anim.value == -1);
    CHECK(gui_animation_sample(&anim, 200) && anim.value == INT_MAX && !anim.running);
    CHECK(gui_animation_deadline(&anim, 200, 16) == GUI_DEADLINE_NONE);
    gui_animation_start(&anim, 0, 100, 0, 100, GUI_ANIMATION_EASE_IN_OUT);
    CHECK(gui_animation_sample(&anim, 25) && anim.value == 15);
    gui_animation_start(&anim, 10, 20, 0, 0, GUI_ANIMATION_LINEAR);
    CHECK(anim.value == 20 && !anim.running);
    return 0;
}

static int phases_seen;
static int route_log(gui_widget_t *w, const gui_event_t *ev, unsigned phase, void *data) {
    (void)w; (void)ev;
    phases_seen = phases_seen * 10 + (int)phase;
    return data != NULL;
}

static int layout_style_events(void) {
    gui_window_t win = {.canvas = {.width = 200, .height = 100}};
    gui_redraw_t damage = {0};
    gui_widgets_t tree;
    gui_widgets_init(&tree, &win, &damage);
    gui_grid_t grid;
    gui_grid_init(&grid, (gui_rect_t){0, 0, 100, 80}, 2, 2, 4, 6);
    CHECK(!gui_widget_attach(&tree.root, &grid.widget));
    gui_widget_t a, b, c;
    gui_widget_init(&a, NULL, (gui_rect_t){0});
    gui_widget_init(&b, NULL, (gui_rect_t){0});
    gui_widget_init(&c, NULL, (gui_rect_t){0});
    CHECK(!gui_widget_attach(&grid.widget, &a));
    CHECK(!gui_widget_attach(&grid.widget, &b));
    CHECK(!gui_widget_attach(&grid.widget, &c));
    CHECK(a.bounds.w == 46 && b.bounds.x == 52 && c.bounds.y == 43 && c.bounds.h == 35);
    gui_grid_set_columns(&grid, 1);
    CHECK(a.bounds.w == 96 && b.bounds.y == 29);
    gui_widget_detach(&grid.widget);

    gui_flex_t flex;
    gui_flex_init(&flex, (gui_rect_t){0, 0, 100, 40}, GUI_HORIZONTAL, 0, 0);
    gui_flex_spec_t specs[] = {{10, 20, 1}, {10, -1, 3}, {10, -1, 0}};
    gui_flex_set_specs(&flex, specs, 3);
    CHECK(!gui_widget_attach(&tree.root, &flex.widget));
    CHECK(!gui_widget_attach(&flex.widget, &a));
    CHECK(!gui_widget_attach(&flex.widget, &b));
    CHECK(!gui_widget_attach(&flex.widget, &c));
    CHECK(a.bounds.w == 20 && b.bounds.w == 70 && c.bounds.w == 10);
    gui_widget_set_bounds(&flex.widget, (gui_rect_t){0, 0, 15, 40});
    CHECK(a.bounds.w == 5 && b.bounds.w == 5 && c.bounds.w == 5);
    /* A minimum larger than the viewport must still retain its proportion. */
    gui_flex_spec_t narrow[] = {{100,100,0},{50,50,0},{0,0,0}};
    gui_flex_set_specs(&flex, narrow, 3);
    gui_widget_set_bounds(&flex.widget, (gui_rect_t){0,0,50,40});
    CHECK(a.bounds.w == 33 && b.bounds.w == 17 && c.bounds.w == 0);
    gui_widget_detach(&flex.widget);

    gui_switch_t sw;
    gui_switch_init(&sw, (gui_rect_t){0, 0, 100, 24}, "Test", 0, NULL, NULL);
    CHECK(!gui_widget_attach(&tree.root, &sw.widget));
    gui_theme_t dark, light;
    gui_theme_init(&dark, 0); gui_theme_init(&light, 1);
    gui_style_binding_t binding;
    gui_style_t style = {.mask = 1u << GUI_COLOR_ACCENT};
    style.palette.colors[GUI_COLOR_ACCENT] = 0x123456;
    CHECK(!gui_theme_bind(&dark, &binding, &sw.widget, gui_style_switch, &style));
    CHECK(sw.on == 0x123456 && sw.foreground == dark.palette.colors[GUI_COLOR_TEXT]);
    gui_theme_set(&dark, &light.palette);
    CHECK(sw.on == 0x123456 && sw.foreground == light.palette.colors[GUI_COLOR_TEXT]);
    gui_style_set(&binding, NULL);
    CHECK(sw.on == light.palette.colors[GUI_COLOR_ACCENT]);

    gui_event_listener_t root, target;
    CHECK(!gui_event_listen(&root, &tree.root, GUI_EVENT_CAPTURE | GUI_EVENT_BUBBLE, route_log, NULL));
    CHECK(!gui_event_listen(&target, &sw.widget, GUI_EVENT_TARGET, route_log, NULL));
    gui_widget_focus(&tree, &sw.widget);
    phases_seen = 0;
    CHECK(!key(&tree, KC_F1, 0) && phases_seen == 124);
    phases_seen = 0;
    CHECK(key(&tree, KC_SPACE, ' ') && phases_seen == 12 && sw.checked);
    CHECK(!gui_event_listen(&target, &sw.widget, GUI_EVENT_TARGET, route_log, &sw));
    CHECK(key(&tree, KC_SPACE, ' ') && sw.checked);
    gui_widget_detach(&sw.widget);
    CHECK(!binding.widget && !target.widget);
    gui_event_unlisten(&root);
    return 0;
}

static int presentation_controls(void) {
    gui_window_t win = {.canvas = {.width = 240, .height = 160}};
    gui_redraw_t damage = {0};
    gui_widgets_t tree;
    gui_widgets_init(&tree, &win, &damage);
    gui_accordion_t a;
    gui_accordion_section_t first, second;
    gui_accordion_init(&a, (gui_rect_t){0, 0, 100, 160}, 24, 1);
    gui_accordion_section_init(&first, "First", 40, 1, NULL, NULL);
    gui_accordion_section_init(&second, "Second", 50, 0, NULL, NULL);
    CHECK(!gui_widget_attach(&tree.root, &a.widget));
    CHECK(!gui_accordion_add(&a, &first) && !gui_accordion_add(&a, &second));
    CHECK(first.body.bounds.h == 40 && second.widget.bounds.y == 64 && second.body.hidden);
    control_click(&tree, 10, 70);
    CHECK(!first.expanded && second.expanded && first.body.hidden && !second.body.hidden);
    CHECK(second.widget.bounds.y == 24 && second.body.bounds.h == 50);
    gui_accordion_set_height(&second, 60);
    CHECK(second.body.bounds.h == 60);
    gui_widget_detach(&a.widget);

    gui_rich_span_t spans[] = {
        {.text = "ab cd", .foreground = 0xFFFFFF, .scale = 1},
        {.text = "\nя", .foreground = 0x123456, .scale = 1, .flags = GUI_RICH_UNDERLINE}
    };
    gui_rich_text_t rich;
    gui_rich_text_init(&rich, (gui_rect_t){0, 0, 30, 80}, spans, 2);
    CHECK(gui_rich_text_height(&rich, 30) == 48);
    CHECK(!gui_widget_attach(&tree.root, &rich.widget));

    gui_color_picker_t picker;
    gui_color_picker_init(&picker, (gui_rect_t){40, 0, 160, 100}, 0x123456, NULL, NULL);
    CHECK(!gui_widget_attach(&tree.root, &picker.widget));
    control_click(&tree, 159, 10);
    CHECK(picker.rgb == 0xFF3456);
    CHECK(key(&tree, KC_DOWN, 0) && picker.channel == 1);
    CHECK(key(&tree, KC_HOME, 0) && picker.rgb == 0xFF0056);
    CHECK(key(&tree, KC_RIGHT, 0) && picker.rgb == 0xFF0156);
    gui_color_picker_set(&picker, 0xAB010203);
    CHECK(picker.rgb == 0x010203);

    gui_tooltip_t tip;
    gui_tooltip_init(&tip, &tree, 100);
    gui_tooltip_set(&tip, &picker.widget, "Color");
    gui_event_t motion = {.type = GUI_MOTION, .x = 60, .y = 10};
    gui_widgets_event(&tree, &motion);
    gui_tooltip_update(&tip, 10);
    CHECK(!tip.visible && gui_tooltip_timeout(&tip, 50) == 60);
    CHECK(gui_tooltip_deadline(&tip) == 110);
    gui_tooltip_update(&tip, 110);
    CHECK(tip.visible && tip.bounds.y == 104 && gui_tooltip_timeout(&tip, 110) == -1);
    CHECK(gui_tooltip_deadline(&tip) == GUI_DEADLINE_NONE);
    static const gui_renderer_ops_t ops = {.submit = controls_submit};
    gui_renderer_t renderer;
    gui_renderer_init(&renderer, &ops, NULL);
    CHECK(!gui_renderer_begin(&renderer, (gui_rect_t){0, 0, 240, 160}));
    gui_widgets_paint(&tree, &renderer);
    gui_tooltip_paint(&tip, &renderer);
    CHECK(!gui_renderer_end(&renderer));
    gui_renderer_destroy(&renderer);
    motion.x = 230; motion.y = 150;
    gui_widgets_event(&tree, &motion);
    gui_tooltip_update(&tip, 120);
    CHECK(!tip.visible && gui_tooltip_timeout(&tip, 120) == -1);
    gui_tooltip_set(&tip, NULL, NULL);
    gui_widget_detach(&picker.widget);
    gui_widget_detach(&rich.widget);
    return 0;
}

static int menu_command;
static void menu_command_run(int id, void *data) { (void)data; menu_command = id; }
static unsigned menu_command_state(int id, void *data) {
    (void)data; return id == 2 ? GUI_MENU_DISABLED : 0;
}
static int menubar_input(void) {
    gui_window_t win = {.canvas = {.width = 200, .height = 100}};
    gui_redraw_t damage = {0};
    gui_widgets_t tree;
    gui_widgets_init(&tree, &win, &damage);
    static const gui_menu_item_t items[] = {
        {"&Open", "Ctrl+O", 1, 0}, {"&Save", "Ctrl+S", 2, 0}
    };
    static const gui_menubar_menu_t menus[] = {GUI_MENUBAR_MENU("&File", items)};
    gui_menubar_t bar;
    gui_menubar_init(&bar, menus, 1, menu_command_run, NULL);
    bar.state = menu_command_state;
    CHECK(!gui_menubar_attach(&tree, &bar));
    CHECK(bar.widget.bounds.w == 200 && bar.widget.bounds.h == GUI_MENUBAR_HEIGHT);
    gui_event_t ev = {.type = GUI_KEY, .code = KC_O, .mods = INPUT_MOD_CTRL, .value = 1};
    menu_command = 0;
    CHECK(gui_widgets_event(&tree, &ev) && menu_command == 1);
    ev.code = KC_S;
    CHECK(!gui_widgets_event(&tree, &ev) && menu_command == 1);
    ev.code = KC_F10; ev.mods = 0;
    CHECK(gui_widgets_event(&tree, &ev) && bar.open == 0 && mock_owner.data == &bar);
    gui_widget_set_hidden(&bar.widget, 1);
    CHECK(bar.open == -1 && !mock_owner.closed && !mock_menu);
    gui_widget_set_hidden(&bar.widget, 0);
    CHECK(gui_widgets_event(&tree, &ev) && bar.open == 0);
    gui_widget_detach(&bar.widget);
    CHECK(bar.open == -1 && !mock_owner.closed);
    CHECK(!gui_menubar_attach(&tree, &bar));
    win.canvas.width = 240;
    gui_widgets_layout(&tree);
    CHECK(bar.widget.bounds.w == 240);
    gui_widget_detach(&bar.widget);
    return 0;
}

static int actions_test(void) {
    static const gui_menu_item_t commands[] = {
        {"&Open", "Ctrl+O", 1, 0}, {"&Save", "Ctrl+S", 2, 0}
    };
    static const gui_menubar_menu_t menus[] = {GUI_MENUBAR_MENU("&File", commands)};
    gui_menu_item_t catalogue[2];
    gui_actions_t actions = {0};
    CHECK(!gui_actions_from_menus(&actions, catalogue, 2, menus, 1,
                                  menu_command_run, menu_command_state, NULL));
    CHECK(actions.count == 2);
    gui_menubar_t bar;
    gui_actions_menubar_init(&actions, &bar, menus, 1);
    CHECK(bar.state(2, bar.data) & GUI_MENU_DISABLED);
    CHECK(gui_actions_from_menus(&actions, catalogue, 1, menus, 1,
                                 menu_command_run, menu_command_state, NULL) < 0);
    CHECK(actions.count == 2);
    int ids[] = {2, 0, 1};
    gui_menu_item_t items[3];
    CHECK(gui_actions_items(&actions, ids, 3, items, 3) == 3);
    CHECK(items[0].id == 2 && (items[0].flags & GUI_MENU_DISABLED));
    CHECK(items[1].flags == GUI_MENU_SEPARATOR && items[2].id == 1);
    CHECK(!gui_action_invoke(&actions, 2) && !gui_action_invoke(&actions, 99));
    gui_event_t ev = {.type = GUI_KEY, .code = KC_O, .mods = INPUT_MOD_CTRL, .value = 1};
    menu_command = 0;
    CHECK(gui_actions_key(&actions, &ev) && menu_command == 1);
    ev.value = 2;
    CHECK(!gui_actions_key(&actions, &ev));
    ev.value = 1; ev.mods |= INPUT_MOD_META;
    CHECK(!gui_actions_key(&actions, &ev));
    return 0;
}

static uint64_t row_id(void *data, int row) { return ((uint64_t *)data)[row]; }
static int model_selection_test(void) {
    uint64_t ids[] = {10, 20, 30, 40};
    gui_model_t model;
    gui_model_init(&model, 4, row_id, NULL, ids);
    gui_selection_t selection;
    gui_selection_init(&selection, 1);
    gui_window_t win = {.canvas = {.width = 200, .height = 160}};
    gui_redraw_t damage = {0};
    gui_widgets_t tree;
    gui_widgets_init(&tree, &win, &damage);
    static const gui_table_column_t columns[] = {{"Name", 0, GUI_ALIGN_LEFT}};
    gui_table_t table;
    gui_table_init(&table, columns, 1, NULL);
    gui_widget_set_bounds(&table.widget, (gui_rect_t){0, 0, 200, 160});
    CHECK(!gui_widget_attach(&tree.root, &table.widget));
    CHECK(!gui_table_bind_model(&table, &model, &selection));
    gui_table_set_selected(&table, 1);
    CHECK(selection.current == 20 && table.selected == 1);
    CHECK(!gui_selection_choose(&selection, &model, 3, GUI_SELECT_RANGE));
    gui_table_sync_selection(&table);
    CHECK(selection.count == 3 && table.selected == 3);
    CHECK(!gui_selection_choose(&selection, &model, 2, GUI_SELECT_TOGGLE));
    CHECK(selection.count == 2 && !gui_selection_contains(&selection, 30));
    ids[0] = 40; ids[1] = 10; ids[2] = 20;
    CHECK(!gui_model_reset(&model, 3));
    CHECK(table.count == 3 && table.selected == 0 && selection.count == 2);
    CHECK(gui_selection_contains(&selection, 20) && gui_selection_contains(&selection, 40));
    ids[0] = 10; ids[1] = 20;
    CHECK(!gui_model_reset(&model, 2));
    CHECK(table.selected == 1 && selection.count == 1 && selection.current == 20);
    CHECK(!gui_selection_all(&selection, &model));
    CHECK(selection.count == 2);
    CHECK(!gui_model_rows_changed(&model, 1, 1));
    CHECK(gui_model_rows_changed(&model, 2, 1) < 0);
    gui_widget_detach(&table.widget);
    CHECK(!model.observers && !table.model);
    gui_selection_destroy(&selection);
    return 0;
}

/* Native resize is exercised by guitest; the host mock only replaces dimensions. */
int gui_resize(gui_window_t *w, int width, int height) {
    w->canvas.width = width; w->canvas.height = height;
    return 0;
}
static void app_paint(gui_window_t *win, gui_renderer_t *r) { (void)win; (void)r; }
static void app_event(const gui_event_t *ev, void *data) {
    if(ev->type == GUI_CLOSE) gui_app_remove_window(data);
}
static int application_test(void) {
    gui_window_t win = {.id = 42, .canvas = {.width = 100, .height = 100}};
    gui_redraw_t damage = {0};
    gui_widgets_t tree;
    gui_widgets_init(&tree, &win, &damage);
    gui_renderer_t renderer = {0};
    gui_app_t app;
    gui_app_init(&app);
    gui_app_window_t entry = {0}, other = {0};
    CHECK(!gui_app_add_window(&app, &entry, &tree, &renderer, app_paint,
                              app_event, &entry, GUI_APP_AUTO_RESIZE));
    CHECK(gui_app_add_window(&app, &other, &tree, &renderer, app_paint, NULL, NULL, 0) < 0);
    gui_event_t ev = {.type = GUI_RESIZE, .win = 42, .w = 200, .h = 160};
    CHECK(gui_app_dispatch(&app, &ev) == 1 && tree.width == 200 && tree.height == 160);
    ev.win = 99;
    CHECK(!gui_app_dispatch(&app, &ev));
    ev.win = 42; ev.type = GUI_CLOSE;
    CHECK(gui_app_dispatch(&app, &ev) == 1 && !app.windows && !entry.app);
    return 0;
}

int main(void) {
    int rc = terminal();
    if(!rc) rc = terminal_selection();
    if(!rc) rc = regions();
    if(!rc) rc = list_input();
    if(!rc) rc = extra_controls();
    if(!rc) rc = advanced_controls();
    if(!rc) rc = layout_style_events();
    if(!rc) rc = presentation_controls();
    if(!rc) rc = menubar_input();
    if(!rc) rc = actions_test();
    if(!rc) rc = model_selection_test();
    if(!rc) rc = application_test();
    if(!rc) rc = text_field();
    if(!rc) rc = copy_paste();
    if(!rc) rc = drag_text();
    if(!rc) rc = font_test();
    return rc;
}
