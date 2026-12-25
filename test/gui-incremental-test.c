/* Host tests. Supply a TrueType font on stdin (e.g. DejaVuSans.ttf). */
#include <gui_regions.h>
#include <gui_controls.h>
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
    gui_font_profile_t profile;
    gui_font_profile_read(&profile);
    CHECK(profile.glyphs && !profile.blend_ns && !profile.rasterize_ns);
    CHECK(!ukrainian_text(font));
    gui_font_destroy(font);
    return 0;
}

int main(void) {
    int rc = terminal();
    if(!rc) rc = regions();
    if(!rc) rc = list_input();
    if(!rc) rc = text_field();
    if(!rc) rc = font_test();
    return rc;
}
