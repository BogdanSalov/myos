#include <gui_symbols.h>
#include <gui_icon_resource.h>
#include <input.h>

/* Legacy enum is a compatibility mapping, not icon geometry. */
static const char *const names[]={
    "player-play","player-pause","player-stop","player-skip-back","player-skip-forward",
    "arrows-shuffle","repeat","repeat-once","volume","volume-off",
    "music","circle-filled","maximize","minimize","badge-cc",
    "arrow-left","arrow-right","arrow-up","plus","search","folder","file","trash",
    "device-floppy","check","x","settings"
};
void gui_symbol_draw(gui_renderer_t *r,gui_symbol_t symbol,int x,int y,int size,uint32_t color) {
    if((unsigned)symbol>=sizeof(names)/sizeof(names[0]) || size<=0 || size>512) return;
    (void)gui_icon_draw_named(r,names[symbol],(gui_rect_t){x,y,size,size},color);
}

static void button_paint(gui_widget_t *widget, gui_renderer_t *renderer, gui_rect_t r, unsigned state) {
    gui_tool_button_t *b = (gui_tool_button_t *)widget;
    int x = r.x + r.w / 2, y = r.y + r.h / 2, hot = state & GUI_WIDGET_HOVERED;
    if(b->primary) {
        int d = r.w < r.h ? r.w : r.h;
        gui_symbol_draw(renderer, GUI_SYMBOL_DISC, x - d / 2, y - d / 2, d,
                  state & GUI_WIDGET_PRESSED ? 0x4C86D8 : hot ? 0x8ABBFF : b->accent);
    } else if(state & GUI_WIDGET_PRESSED) {
        gui_render_fill(renderer, r, 0x3A4658);
    }
    gui_symbol_draw(renderer, b->symbol, x - b->size / 2, y - b->size / 2, b->size,
              b->primary ? 0x171C25 : b->on ? b->accent : hot ? 0xFFFFFF : 0xB9C4D4);
}

static int button_event(gui_widget_t *widget, const gui_event_t *ev) {
    if(ev->type != GUI_BUTTON || ev->code != BTN_LEFT)
        return 0;
    if(!ev->value && ((gui_tool_button_t *)widget)->activate)
        ((gui_tool_button_t *)widget)->activate();
    return 1;
}

static const gui_widget_ops_t button_ops = { .paint = button_paint, .event = button_event };

void gui_tool_button_init(gui_tool_button_t *b, gui_symbol_t symbol, int size, const char *hint,
                          void (*activate)(void)) {
    *b = (gui_tool_button_t){ .symbol = symbol, .size = size, .hint = hint, .accent = 0x69A7FF,
                              .activate = activate };
    gui_widget_init(&b->widget, &button_ops, (gui_rect_t){0});
}

void gui_tool_button_set(gui_tool_button_t *b, gui_symbol_t symbol, int on) {
    if(b->symbol == symbol && b->on == on)
        return;
    b->symbol = symbol;
    b->on = on;
    gui_widget_invalidate(&b->widget);
}

const char *gui_tool_button_hint(const gui_widgets_t *tree) {
    return tree->hover && tree->hover->ops == &button_ops ? ((const gui_tool_button_t *)tree->hover)->hint : NULL;
}
