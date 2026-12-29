#include <gui_status_bar.h>
static void paint(gui_widget_t *w,gui_renderer_t *r,gui_rect_t b,unsigned state) {
    (void)state;
    gui_status_bar_t *s=(gui_status_bar_t *)w;
    if(b.w<=0 || b.h<=0) return;
    gui_render_fill(r,b,s->background);
    gui_render_fill(r,(gui_rect_t){b.x,b.y,b.w,1},s->border);
    if(b.w<=16 || b.h<16) return;
    int room=b.w-16, right=s->detail && *s->detail?s->detail_width:0;
    if(right<0) right=0;
    if(right>room/2) right=room/2;
    int y=b.y+(b.h-12)/2;
    int left=room-right-(right?12:0);
    gui_render_text(r,b.x+8,y,left,s->text,s->custom_color?s->text_color:s->foreground,1);
    if(right>0) {
        int x=b.x+b.w-8-right;
        gui_render_fill(r,(gui_rect_t){x-6,b.y+4,1,b.h-8},s->border);
        gui_render_text(r,x,y,right,s->detail,s->detail_color,1);
    }
}
void gui_style_status_bar(gui_widget_t *w,const gui_palette_t *p) {
    gui_status_bar_t *s=(gui_status_bar_t *)w;
    s->background=p->colors[GUI_COLOR_SURFACE];
    s->border=p->colors[GUI_COLOR_BORDER];
    s->foreground=s->detail_color=p->colors[GUI_COLOR_MUTED];
}
void gui_status_bar_init(gui_status_bar_t *s,gui_rect_t b,const char *text,const char *detail,int width) {
    static const gui_widget_ops_t ops={.paint=paint,.ignores_state=1,.passive=1};
    *s=(gui_status_bar_t){.text=text,.detail=detail,.detail_width=width};
    gui_widget_init(&s->widget,&ops,b);
    gui_style_status_bar(&s->widget,gui_theme_default());
}
void gui_status_bar_set_text(gui_status_bar_t *s,const char *text) {
    s->text=text; gui_widget_invalidate(&s->widget);
}
void gui_status_bar_set_detail(gui_status_bar_t *s,const char *detail) {
    s->detail=detail; gui_widget_invalidate(&s->widget);
}
void gui_status_bar_set_color(gui_status_bar_t *s,uint32_t color) {
    s->custom_color=1; s->text_color=color; gui_widget_invalidate(&s->widget);
}
void gui_status_bar_reset_color(gui_status_bar_t *s) {
    s->custom_color=0; gui_widget_invalidate(&s->widget);
}
