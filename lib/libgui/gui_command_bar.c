#include <gui_icon_resource.h>
#include <gui_components.h>
#include <input.h>
#include <gui_text.h>
#define C(role) p->colors[GUI_COLOR_##role]
static int enabled(const gui_command_bar_t *s,int i) {
    return i>=0 && i<s->count && s->items[i].id &&
           !(gui_action_flags(s->actions,s->items[i].id)&GUI_MENU_DISABLED);
}
static const char *label(const gui_command_bar_t *s,int i,char *buf,size_t n) {
    const gui_command_item_t *it=&s->items[i];
    if(it->label) return it->label;
    const gui_menu_item_t *a=gui_action_find(s->actions,it->id);
    if(!a || !a->label) return "";
    if(a->flags&GUI_MENU_LITERAL) return a->label;
    gui_menu_mnemonic(a->label,buf,n);
    return buf;
}
static int span(const gui_command_bar_t *s,int i) {
    if(!s->items[i].id) return 10;
    if(s->vertical || s->icon_only) return s->extent;
    char buf[128];
    int w=gui_text_width(label(s,i,buf,sizeof(buf)),1);
    if(w<0) w=0;
    if(w>240) w=240;
    return w+((s->items[i].icon_name || s->items[i].symbol>=0)?46:22);
}
static gui_rect_t item_box(const gui_command_bar_t *s,gui_rect_t b,int offset,int n) {
    return s->vertical ? (gui_rect_t){b.x+4,b.y+offset,b.w-8,n-2} :
        (gui_rect_t){b.x+offset,b.y+4,n-2,b.h-8};
}
static int at(const gui_command_bar_t *s,int x,int y) {
    if(!s->widget.tree) return -1;
    gui_rect_t b=gui_widget_window_bounds((gui_widget_t *)&s->widget);
    if(x<b.x || y<b.y || (int64_t)x>= (int64_t)b.x+b.w || (int64_t)y>= (int64_t)b.y+b.h) return -1;
    int offset=4, limit=s->vertical?b.h:b.w;
    for(int i=0;i<s->count && offset<limit;i++) {
        int n=span(s,i);
        gui_rect_t q=item_box(s,b,offset,n);
        if(x>=q.x && y>=q.y && (int64_t)x<(int64_t)q.x+q.w && (int64_t)y<(int64_t)q.y+q.h)
            return enabled(s,i)?i:-1;
        offset+=n;
    }
    return -1;
}
static void paint(gui_widget_t *w,gui_renderer_t *r,gui_rect_t b,unsigned state) {
    gui_command_bar_t *s=(gui_command_bar_t *)w;
    gui_render_fill(r,b,s->background);
    int offset=4,limit=s->vertical?b.h:b.w;
    for(int i=0;i<s->count && offset<limit;i++) {
        const gui_command_item_t *it=&s->items[i];
        int n=span(s,i);
        gui_rect_t q=item_box(s,b,offset,n);
        offset+=n;
        if(q.w<=0 || q.h<=0) continue;
        if(!it->id) {
            gui_render_fill(r,s->vertical?(gui_rect_t){q.x+6,q.y+3,q.w-12,1}:
                (gui_rect_t){q.x+3,q.y+4,1,q.h-8},s->border);
            continue;
        }
        unsigned flags=gui_action_flags(s->actions,it->id);
        int disabled=!!(flags&GUI_MENU_DISABLED);
        int selected=it->id==s->current || (flags&GUI_MENU_CHECKED);
        int hot=!disabled && (state&GUI_WIDGET_HOVERED) && s->hot==i;
        int down=hot && (state&GUI_WIDGET_PRESSED) && s->pressed==i;
        int focused=!disabled && (state&GUI_WIDGET_FOCUSED) && s->cursor==i;
        uint32_t fg=disabled?s->muted:s->foreground;
        uint32_t bg=down?s->accent:selected?s->selection:hot?s->hover:s->background;
        if(down) bg=s->selection;
        if(selected || hot || focused)
            gui_render_rounded_box(r,q,6,bg,focused?s->accent:bg);
        if(selected && s->vertical)
            gui_render_rounded_fill(r,(gui_rect_t){q.x+2,q.y+5,3,q.h-10},1,s->accent);
        int x=q.x+10, size=q.h<20?q.h:20;
        if((it->icon_name || it->symbol>=0) && size>=8 && q.w>=size) {
            int ix=s->icon_only?q.x+(q.w-size)/2:x;
            if(it->icon_name)
                gui_icon_draw_named(r,it->icon_name,(gui_rect_t){ix,q.y+(q.h-size)/2,size,size},fg);
            else gui_symbol_draw(r,(gui_symbol_t)it->symbol,ix,q.y+(q.h-size)/2,size,fg);
            x+=size+8;
        }
        if(!s->icon_only && q.w-(x-q.x)>8) {
            char buf[128];
            gui_render_text(r,x,q.y+(q.h-12)/2,q.w-(x-q.x)-6,label(s,i,buf,sizeof(buf)),fg,1);
        }
    }
}
static int seek(const gui_command_bar_t *s,int i,int dir) {
    for(i+=dir;i>=0 && i<s->count;i+=dir) if(enabled(s,i)) return i;
    return -1;
}
static int event(gui_widget_t *w,const gui_event_t *ev) {
    gui_command_bar_t *s=(gui_command_bar_t *)w;
    if(ev->type==GUI_MOTION || (ev->type==GUI_BUTTON && ev->code==BTN_LEFT)) {
        int i=at(s,ev->x,ev->y);
        if(s->hot!=i) { s->hot=i; gui_widget_invalidate(w); }
        if(ev->type==GUI_MOTION) return 1;
        if(ev->value) { s->pressed=i; if(i>=0) s->cursor=i; gui_widget_invalidate(w); return 1; }
        int old=s->pressed; s->pressed=-1; gui_widget_invalidate(w);
        if(i>=0 && i==old) gui_action_invoke(s->actions,s->items[i].id);
        return 1;
    }
    if(ev->type!=GUI_KEY || ev->value!=1) return 0;
    int next=-1;
    if(ev->code==KC_HOME) next=seek(s,-1,1);
    else if(ev->code==KC_END) next=seek(s,s->count,-1);
    else if(ev->code==(s->vertical?KC_DOWN:KC_RIGHT)) next=seek(s,s->cursor,1);
    else if(ev->code==(s->vertical?KC_UP:KC_LEFT)) next=seek(s,s->cursor<0?s->count:s->cursor,-1);
    else if(ev->code==KC_ENTER || ev->code==KC_SPACE) {
        if(enabled(s,s->cursor)) gui_action_invoke(s->actions,s->items[s->cursor].id);
        return 1;
    } else return 0;
    if(next>=0) { s->cursor=next; gui_widget_invalidate(w); }
    return 1;
}
void gui_style_command_bar(gui_widget_t *w,const gui_palette_t *p) {
    gui_command_bar_t *s=(gui_command_bar_t *)w;
    s->background=C(BACKGROUND); s->foreground=C(TEXT); s->muted=C(MUTED);
    s->border=C(BORDER); s->accent=C(ACCENT); s->selection=C(SELECTION); s->hover=C(SURFACE);
}
static void init(gui_command_bar_t *s,gui_rect_t b,const gui_actions_t *a,
                 const gui_command_item_t *items,int count,int vertical,int icon_only) {
    static const gui_widget_ops_t ops={.paint=paint,.event=event,.focusable=1};
    *s=(gui_command_bar_t){.actions=a,.items=items,.count=items && count>0?count:0,
        .vertical=vertical,.icon_only=icon_only,.extent=36,.hot=-1,.pressed=-1,.cursor=-1};
    gui_widget_init(&s->widget,&ops,b);
    gui_style_command_bar(&s->widget,gui_theme_default());
    s->cursor=seek(s,-1,1);
}
void gui_toolbar_init(gui_command_bar_t *s,gui_rect_t b,const gui_actions_t *a,
                      const gui_command_item_t *items,int count,int icon_only) {
    init(s,b,a,items,count,0,!!icon_only);
}
void gui_navigation_init(gui_command_bar_t *s,gui_rect_t b,const gui_actions_t *a,
                         const gui_command_item_t *items,int count) {
    init(s,b,a,items,count,1,0);
}
void gui_command_bar_set_current(gui_command_bar_t *s,int id) {
    if(s->current==id) return;
    s->current=id; gui_widget_invalidate(&s->widget);
}
void gui_command_bar_refresh(gui_command_bar_t *s) {
    if(!enabled(s,s->cursor)) s->cursor=seek(s,-1,1);
    gui_widget_invalidate(&s->widget);
}
#undef C
