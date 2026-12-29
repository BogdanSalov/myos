/* Optional surface-local region protocol. Validate the whole list before
 * changing state. Only the owning connection can change a surface. */
#include <errno.h>
#include <string.h>
#include "compositor.h"

int request_surface_region(client_t *c, const gui_msg_t *m) {
    if(m->type != GUI_INPUT_REGION && m->type != GUI_OPAQUE_REGION) return EINVAL;
    int i = window_find_of(c, m->win);
    if(i < 0) return ENOENT;
    window_t *w = &desk.win[i];
    if(m->type == GUI_INPUT_REGION && w->role == GUI_ROLE_SUBSURFACE) return EPERM;
    if(m->code > GUI_SURFACE_REGIONS_MAX || (m->value != 0 && m->value != 1) ||
       (m->value && m->code)) return EINVAL;
    gui_rect_t rects[GUI_SURFACE_REGIONS_MAX] = {0};
    for(unsigned j=0; j<m->code; j++) {
        gui_damage_rect_t r = m->regions[j];
        if(!r.w || !r.h || (unsigned)r.x+r.w > GUI_MAX_W ||
           (unsigned)r.y+r.h > GUI_MAX_H) return EINVAL;
        rects[j] = (gui_rect_t){r.x,r.y,r.w,r.h};
    }
    if(m->type == GUI_INPUT_REGION) {
        w->input_region_set = !m->value;
        w->input_region_count = m->code;
        memcpy(w->input_regions, rects, sizeof(rects));
    } else {
        w->opaque_region_count = m->code;
        memcpy(w->opaque_regions, rects, sizeof(rects));
        damage_window(w);
    }
    gui_msg_t answer = {.type=GUI_REGION_READY,.value=m->type};
    window_send(w, &answer);
    if(m->type == GUI_INPUT_REGION) {
        damage_pointer(input.x, input.y);
        input_refresh();
    }
    return 0;
}
