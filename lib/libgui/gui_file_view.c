#include <gui_file_view.h>
#include <gui_files.h>
#include <gui_icon_resource.h>
#include <stddef.h>
#include <string.h>
static gui_file_view_t *from_header(gui_widget_t *w) {
    return (gui_file_view_t *)((char *)w - offsetof(gui_file_view_t,header));
}
static void header_paint(gui_widget_t *w,gui_renderer_t *r,gui_rect_t b,unsigned state) {
    (void)state;
    gui_file_view_t *s=from_header(w);
    gui_render_fill(r,b,s->surface);
    gui_render_fill(r,(gui_rect_t){b.x,b.y+b.h-1,b.w,1},s->border);
    int size=s->size_width;
    if(size>b.w/2) size=b.w/2;
    int y=b.y+(b.h-12)/2;
    gui_render_text(r,b.x+12,y,b.w-size-24,"Name",s->muted,1);
    if(size>0) gui_render_text(r,b.x+b.w-size,y,size-8,"Size",s->muted,1);
}
static void body_paint(gui_widget_t *w,gui_renderer_t *r,gui_rect_t b,unsigned state) {
    gui_file_view_t *s=(gui_file_view_t *)w;
    gui_list_view_t *l=&s->list;
    gui_render_fill(r,b,s->background);
    if(!l->count) {
        gui_render_text(r,b.x+12,b.y+8,b.w-24,s->empty_text,s->muted,1);
        if(s->drop_background) gui_render_outline(r,b,s->accent);
        return;
    }
    int visible=b.h/l->row_height;
    if(visible<=0) return;
    gui_rect_t saved=r->clip;
    int bar=l->scrollbar && visible<l->count?8:0;
    int first=(saved.y-b.y)/l->row_height;
    if(first<0) first=0;
    int end=(saved.y-b.y+saved.h+l->row_height-1)/l->row_height;
    if(end>visible) end=visible;
    for(int i=first;i<end && i<l->count-l->offset;i++) {
        int index=l->offset+i;
        gui_rect_t row={b.x,b.y+i*l->row_height,b.w-bar,l->row_height};
        r->clip=gui_render_intersect(saved,row);
        if(gui_list_view_is_selected(l,index))
            gui_render_rounded_fill(r,(gui_rect_t){row.x+2,row.y+1,row.w-4,row.h-2},4,l->selection);
        else if((state & GUI_WIDGET_HOVERED) && index==l->hot_row)
            gui_render_rounded_fill(r,(gui_rect_t){row.x+2,row.y+1,row.w-4,row.h-2},4,s->surface);
        if(index==s->drop_row) gui_render_outline(r,row,s->accent);
        gui_file_view_entry_t e={0};
        if(s->read) s->read(s->data,index,&e);
        const char *icon=e.icon_name?e.icon_name:e.kind==GUI_FILE_VIEW_DIRECTORY?"folder":
                         e.kind==GUI_FILE_VIEW_DEVICE?"device-desktop":"file";
        int d=row.h<24?row.h-4:20;
        if(d>0) gui_icon_draw_named(r,icon,(gui_rect_t){row.x+10,row.y+(row.h-d)/2,d,d},
                                   e.kind==GUI_FILE_VIEW_DIRECTORY?s->folder:s->file);
        int col=s->size_width;
        if(col>row.w/2) col=row.w/2;
        int y=row.y+(row.h-12)/2;
        gui_render_text(r,row.x+36,y,row.w-col-42,e.name,s->foreground,1);
        if(col>0 && (e.kind!=GUI_FILE_VIEW_DIRECTORY || s->show_directory_size)) {
            char size[32];
            if(e.kind==GUI_FILE_VIEW_DIRECTORY) strcpy(size,"<DIR>");
            else if(e.kind==GUI_FILE_VIEW_DEVICE) strcpy(size,"<DEVICE>");
            else gui_files_format_size(e.size,size,sizeof(size));
            gui_render_text(r,row.x+row.w-col,y,col-8,size,s->muted,1);
        }
    }
    r->clip=saved;
    if(bar) {
        int track=visible*l->row_height;
        int thumb=(int)((int64_t)track*visible/l->count);
        if(thumb<12) thumb=track<12?track:12;
        int pos=(int)((int64_t)(track-thumb)*l->offset/(l->count-visible));
        gui_render_fill(r,(gui_rect_t){b.x+b.w-5,b.y,2,track},l->track);
        gui_render_rounded_fill(r,(gui_rect_t){b.x+b.w-6,b.y+pos,4,thumb},2,l->thumb);
    }
    if(s->drop_background) gui_render_outline(r,b,s->accent);
}
static int event(gui_widget_t *w,const gui_event_t *e) {
    gui_file_view_t *s=(gui_file_view_t *)w;
    if(s->event) return s->event(w,e);
    return 0;
}
void gui_style_file_view(gui_widget_t *w,const gui_palette_t *p) {
    gui_file_view_t *s=(gui_file_view_t *)w;
    gui_style_list_view(w,p);
    s->background=p->colors[GUI_COLOR_BACKGROUND]; s->surface=p->colors[GUI_COLOR_SURFACE];
    s->foreground=p->colors[GUI_COLOR_TEXT]; s->muted=p->colors[GUI_COLOR_MUTED];
    s->border=p->colors[GUI_COLOR_BORDER]; s->accent=p->colors[GUI_COLOR_ACCENT];
    s->folder=0xE4B65Bu; s->file=s->muted;
    gui_widget_invalidate(&s->header);
}
void gui_file_view_init(gui_file_view_t *s,int height,int size_width,
                       void (*read)(void *,int,gui_file_view_entry_t *),
                       void (*select_row)(int),void *data) {
    static const gui_widget_ops_t header_ops={.paint=header_paint,.ignores_state=1,.passive=1};
    *s=(gui_file_view_t){.read=read,.data=data,.size_width=size_width>0?size_width:0,
                        .drop_row=-1,.empty_text="Empty folder"};
    gui_list_view_init(&s->list,height,NULL,select_row);
    s->body_ops=*s->list.widget.ops;
    s->body_ops.paint=body_paint;
    /* Default event is inherited, including existing drag behavior. */
    s->list.widget.ops=&s->body_ops;
    s->list.scrollbar=1;
    gui_widget_init(&s->header,&header_ops,(gui_rect_t){0});
    gui_style_file_view(&s->list.widget,gui_theme_default());
}
void gui_file_view_update(gui_file_view_t *s,int count,int offset,int selected) {
    gui_list_view_update(&s->list,count,offset,selected);
    if(s->event) { s->body_ops.event=event; s->body_ops.focusable=1; }
}
void gui_file_view_set_drop(gui_file_view_t *s,int row,int background) {
    if(s->drop_row==row && s->drop_background==!!background) return;
    s->drop_row=row; s->drop_background=!!background;
    gui_widget_invalidate(&s->list.widget);
}
