/* Window resize geometry, independently testable without input devices. */
#include "compositor.h"

int window_resize_edges(const window_t *w,int x,int y) {
    if(!window_resizable(w) || !window_decorated(w) || w->maximized || w->tiled) return 0;
    gui_rect_t f=window_frame(w);
    int right=f.x+f.w,bottom=f.y+f.h;
    if(x<f.x-GRIP_OUT || x>=right+GRIP_OUT ||
       y<f.y-GRIP_OUT || y>=bottom+GRIP_OUT) return 0;
    /* Never intercept client content or title controls. The actual frame
     * and a small exterior halo are resize handles. */
    int edge=0;
    if(x<w->x) edge|=RESIZE_LEFT;
    else if(x>=w->x+w->w) edge|=RESIZE_RIGHT;
    if(y<w->y-TITLE_H) edge|=RESIZE_TOP;
    else if(y>=w->y+w->h) edge|=RESIZE_BOTTOM;
    if(!edge) return 0;
    int corner_x=clamp_int(f.w/3,1,GRIP),corner_y=clamp_int(f.h/3,1,GRIP);
    if(!(edge&(RESIZE_LEFT|RESIZE_RIGHT))) {
        if(x<f.x+corner_x) edge|=RESIZE_LEFT;
        else if(x>=right-corner_x) edge|=RESIZE_RIGHT;
    }
    if(!(edge&(RESIZE_TOP|RESIZE_BOTTOM))) {
        if(y<f.y+corner_y) edge|=RESIZE_TOP;
        else if(y>=bottom-corner_y) edge|=RESIZE_BOTTOM;
    }
    return edge;
}
gui_rect_t resize_geometry(gui_rect_t start,int edges,int dx,int dy) {
    gui_rect_t r=start;
    if(edges&RESIZE_LEFT) {
        r.w=clamp_int((int64_t)start.w-dx,64,GUI_MAX_W);
        r.x=start.x+start.w-r.w;
    } else if(edges&RESIZE_RIGHT)
        r.w=clamp_int((int64_t)start.w+dx,64,GUI_MAX_W);
    if(edges&RESIZE_TOP) {
        r.h=clamp_int((int64_t)start.h-dy,32,GUI_MAX_H);
        r.y=start.y+start.h-r.h;
    } else if(edges&RESIZE_BOTTOM)
        r.h=clamp_int((int64_t)start.h+dy,32,GUI_MAX_H);
    return r;
}
void window_resize_cancel_anchor(window_t *w) { w->resize_edges=0; }
void window_request_resize(window_t *w,gui_rect_t box,int edges) {
    /* A pending configure is authoritative, even if an older buffer arrives. */
    if(w->resize_edges==edges && w->want_w==box.w && w->want_h==box.h &&
       w->resize_anchor_x==((edges&RESIZE_LEFT)?box.x+box.w:box.x) &&
       w->resize_anchor_y==((edges&RESIZE_TOP)?box.y+box.h:box.y)) return;
    w->placement_pending=1;
    window_send_resize(w,box.w,box.h);
    w->resize_edges=edges;
    w->resize_anchor_x=(edges&RESIZE_LEFT)?box.x+box.w:box.x;
    w->resize_anchor_y=(edges&RESIZE_TOP)?box.y+box.h:box.y;
}
void window_resize_commit(window_t *w,int width,int height) {
    if(!w->resize_edges) return;
    w->x=w->resize_anchor_x-((w->resize_edges&RESIZE_LEFT)?width:0);
    w->y=w->resize_anchor_y-((w->resize_edges&RESIZE_TOP)?height:0);
    /* Keep the anchor across matching and late commits until another
     * placement/move supersedes it. This also covers legacy clients. */
}
