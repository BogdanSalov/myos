/* Source crop is independent of the existing scene destination geometry. */
#include <errno.h>
#include "compositor.h"

int request_viewport(client_t *c, const gui_msg_t *m) {
    int i=window_find_of(c,m->win);
    if(i<0) return ENOENT;
    window_t *w=&desk.win[i];
    if(w->role!=GUI_ROLE_SUBSURFACE) return EPERM;
    if(m->x || m->y || m->w || m->h) {
        if(m->x<0 || m->y<0 || m->w<=0 || m->h<=0 ||
           (int64_t)m->x+m->w>w->w || (int64_t)m->y+m->h>w->h)
            return EINVAL;
    }
    damage_window(w);
    w->viewport=(gui_rect_t){m->x,m->y,m->w,m->h};
    damage_window(w);
    gui_msg_t answer={.type=GUI_VIEWPORT_READY};
    window_send(w,&answer);
    return 0;
}

int request_surface_filter(client_t *c, const gui_msg_t *m) {
    int i=window_find_of(c,m->win);
    if(i<0) return ENOENT;
    window_t *w=&desk.win[i];
    if(w->role!=GUI_ROLE_SUBSURFACE) return EPERM;
    if(m->value!=GUI_FILTER_NEAREST && m->value!=GUI_FILTER_LINEAR) return EINVAL;
    if(w->filter!=m->value) {
        w->filter=m->value;
        damage_window(w);
    }
    gui_msg_t answer={.type=GUI_SURFACE_FILTER_READY};
    window_send(w,&answer);
    return 0;
}
