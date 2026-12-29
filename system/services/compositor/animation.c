/* Server-side timeline for surface visual properties. Time is monotonic
 * compositor ticks; the adaptive frame clock limits evaluation frequency.
 * No client requests or timer thread are needed for intermediate frames. */
#include <errno.h>
#include <myos.h>
#include "compositor.h"

#define Q 65536LL
static unsigned long next_tick;

static int active(void) {
    for(int i=0;i<desk.capacity;i++)
        if(desk.win[i].used && desk.win[i].animation.flags) return 1;
    return 0;
}

static void finish(window_t *w,int completed) {
    gui_msg_t m={.type=GUI_ANIMATION_DONE,.ch=w->animation.cookie,.value=completed};
    w->animation=(surface_animation_t){0};
    window_send(w,&m);
}

void animation_cancel(window_t *w) {
    if(w->animation.flags) finish(w,0);
}

static int64_t ease(int64_t t,int mode) {
    if(mode==GUI_EASE_SMOOTH) return t*t*(3*Q-2*t)/(Q*Q);
    if(mode==GUI_EASE_OUT_CUBIC) {
        int64_t inv=Q-t;
        return Q-inv*inv*inv/(Q*Q);
    }
    return t;
}
static int lerp(int a,int b,int64_t t) {
    return a+(int)(((int64_t)b-a)*t/Q);
}

int animation_timeout(unsigned long now,int limit) {
    if(!active()) return limit;
    if(next_tick<=now) return 0;
    unsigned long delay=next_tick-now;
    return delay<(unsigned long)limit ? (int)delay : limit;
}

void animation_tick(unsigned long now,unsigned long interval) {
    if(!active() || now<next_tick) return;
    next_tick=now+(interval ? interval : 1);
    for(int i=0;i<desk.capacity;i++) {
        window_t *w=&desk.win[i];
        if(!w->used || !w->animation.flags) continue;
        const surface_animation_t *a=&w->animation;
        unsigned long elapsed=now-a->start;
        int done=elapsed>=(unsigned long)a->duration;
        int64_t t=done ? Q : ease((int64_t)elapsed*Q/a->duration,a->easing);
        int x=w->x,y=w->y,opacity=w->opacity_set?w->opacity:255;
        if(a->flags & GUI_ANIMATE_POSITION) {
            x=lerp(a->x0,a->x1,t); y=lerp(a->y0,a->y1,t);
        }
        if(a->flags & GUI_ANIMATE_OPACITY) opacity=lerp(a->opacity0,a->opacity1,t);
        if(x!=w->x || y!=w->y || opacity!=(w->opacity_set?w->opacity:255)) {
            damage_window(w);
            w->x=x; w->y=y;
            if(a->flags & GUI_ANIMATE_OPACITY) {
                w->opacity_set=1; w->opacity=opacity;
            }
            damage_window(w);
        }
        if(done) finish(w,1);
    }
}

int request_surface_animation(client_t *c,const gui_msg_t *m) {
    int i=window_find_of(c,m->win);
    if(i<0) return ENOENT;
    window_t *w=&desk.win[i];
    unsigned flags=m->code;
    if(flags & ~(GUI_ANIMATE_POSITION|GUI_ANIMATE_OPACITY)) return EINVAL;
    if(flags) {
        if(m->w<1 || m->w>GUI_ANIMATION_MAX_MS ||
           m->h<GUI_EASE_LINEAR || m->h>GUI_EASE_OUT_CUBIC) return EINVAL;
        if(flags & GUI_ANIMATE_POSITION) {
            if(w->role!=GUI_ROLE_SUBSURFACE) return EPERM;
            if(m->x < -GUI_MAX_W || m->x>GUI_MAX_W ||
               m->y < -GUI_MAX_H || m->y>GUI_MAX_H) return EINVAL;
        }
        if((flags & GUI_ANIMATE_OPACITY) && (m->value<0 || m->value>255)) return EINVAL;
    }
    animation_cancel(w);
    if(flags) {
        unsigned long now=ticks();
        if(!active()) next_tick=now;
        w->animation=(surface_animation_t){.flags=flags,
            .x0=w->x,.y0=w->y,.opacity0=w->opacity_set?w->opacity:255,
            .x1=m->x,.y1=m->y,.opacity1=m->value,.duration=m->w,
            .easing=m->h,.start=now,.cookie=m->ch};
    }
    gui_msg_t answer={.type=GUI_ANIMATION_READY,.ch=m->ch};
    window_send(w,&answer);
    return 0;
}
