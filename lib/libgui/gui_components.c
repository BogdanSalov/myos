#include <gui_components.h>
#define C(role) p->colors[GUI_COLOR_##role]

static void card_paint(gui_widget_t *w, gui_renderer_t *r, gui_rect_t b, unsigned state) {
    (void)state;
    gui_card_t *s = (gui_card_t *)w;
    gui_render_rounded_box(r, b, s->radius, s->background, s->border);
}
void gui_style_card(gui_widget_t *w, const gui_palette_t *p) {
    gui_card_t *s = (gui_card_t *)w;
    s->background = C(SURFACE); s->border = C(BORDER);
}
void gui_card_init(gui_card_t *s, gui_rect_t b) {
    static const gui_widget_ops_t ops = {.paint = card_paint, .ignores_state = 1};
    *s = (gui_card_t){.radius = 8};
    gui_widget_init(&s->widget, &ops, b);
    gui_style_card(&s->widget, gui_theme_default());
}
static uint32_t notice_accent(const gui_notice_t *s) {
    return s->kind == GUI_NOTICE_SUCCESS ? 0x33996Au :
           s->kind == GUI_NOTICE_WARNING ? 0xC08727u :
           s->kind == GUI_NOTICE_ERROR ? 0xC44553u : s->info_accent;
}
static void notice_paint(gui_widget_t *w, gui_renderer_t *r, gui_rect_t b, unsigned state) {
    (void)state;
    gui_notice_t *s = (gui_notice_t *)w;
    gui_render_rounded_box(r, b, 8, s->background, s->accent);
    if(b.w < 24 || b.h < 16) return;
    gui_render_rounded_fill(r, (gui_rect_t){b.x+6,b.y+6,3,b.h-12}, 1, s->accent);
    if(s->title) gui_render_text(r,b.x+15,b.y+7,b.w-22,s->title,s->foreground,1);
    if(s->message && b.h >= (s->title ? 36 : 22))
        gui_render_text(r,b.x+15,b.y+(s->title ? 23 : 7),b.w-22,s->message,s->muted,1);
}
void gui_style_notice(gui_widget_t *w, const gui_palette_t *p) {
    gui_notice_t *s = (gui_notice_t *)w;
    s->background = C(SURFACE); s->foreground = C(TEXT); s->muted = C(MUTED);
    s->info_accent = C(ACCENT); s->accent = notice_accent(s);
}
void gui_notice_init(gui_notice_t *s, gui_rect_t b, int kind, const char *title, const char *message) {
    static const gui_widget_ops_t ops = {.paint = notice_paint, .ignores_state = 1};
    *s = (gui_notice_t){.kind = kind, .title = title, .message = message};
    gui_widget_init(&s->widget, &ops, b);
    gui_style_notice(&s->widget, gui_theme_default());
}
void gui_notice_set(gui_notice_t *s, int kind, const char *title, const char *message) {
    s->kind = kind; s->accent = notice_accent(s);
    s->title = title; s->message = message;
    gui_widget_invalidate(&s->widget);
}
static void progress_paint(gui_widget_t *w, gui_renderer_t *r, gui_rect_t b, unsigned state) {
    (void)state;
    gui_progress_t *s = (gui_progress_t *)w;
    if(b.w <= 0 || b.h <= 0) return;
    int h = b.h > 8 ? 8 : b.h;
    b.y += (b.h-h)/2; b.h = h;
    gui_render_rounded_fill(r,b,h/2,s->track);
    int width, x = 0;
    if(s->value < 0) {
        width = b.w/3; if(width < 1) width = 1;
        x = (int)((int64_t)(b.w-width)*s->phase/1000);
    } else width = (int)((int64_t)b.w*s->value/1000);
    if(width > 0) gui_render_rounded_fill(r,(gui_rect_t){b.x+x,b.y,width,h},h/2,s->fill);
}
void gui_style_progress(gui_widget_t *w, const gui_palette_t *p) {
    gui_progress_t *s = (gui_progress_t *)w;
    s->track = C(BORDER); s->fill = C(ACCENT);
}
static int progress_value(int value) { return value < 0 ? -1 : value > 1000 ? 1000 : value; }
void gui_progress_init(gui_progress_t *s, gui_rect_t b, int value) {
    static const gui_widget_ops_t ops = {.paint = progress_paint, .ignores_state = 1};
    *s = (gui_progress_t){.value = progress_value(value)};
    gui_widget_init(&s->widget,&ops,b);
    gui_style_progress(&s->widget,gui_theme_default());
}
void gui_progress_set(gui_progress_t *s, int value) {
    value = progress_value(value);
    if(s->value == value) return;
    s->value = value; s->phase = 0;
    gui_widget_invalidate(&s->widget);
}
void gui_progress_tick(gui_progress_t *s, uint64_t now_ms) {
    if(s->value >= 0 || !gui_widget_shown(&s->widget)) return;
    int phase = (int)(now_ms % 2000);
    if(phase > 1000) phase = 2000-phase;
    if(phase != s->phase) { s->phase = phase; gui_widget_invalidate(&s->widget); }
}
uint64_t gui_progress_deadline(const gui_progress_t *s, uint64_t now_ms) {
    return s->value >= 0 || !gui_widget_shown(&s->widget) || now_ms >= UINT64_MAX-16
        ? GUI_DEADLINE_NONE : now_ms+16;
}
#undef C
