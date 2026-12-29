/* Exercise the compositor's drawing against an in-memory XRGB framebuffer: what
 * is drawn for the damage alone must be what drawing everything gives. */
#include <stdlib.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "../system/services/compositor/compositor.h"
#include "../system/services/compositor/render_graph.h"
#include "../system/services/compositor/render_resource.h"
#include "../system/services/compositor/scheduler.h"

enum { W = 400, H = 200, WINDOWS = 6 };
options_t options = {.optimized = 1, .scene = 1};
input_state_t input = {.drag = -1, .sizing = -1, .grab = -1, .hover = -1};

int title_draw(gui_canvas_t *canvas, int x, int baseline, const char *s, uint32_t rgb) {
    gui_canvas_fill(canvas, x, baseline - 8, 8 * (int)strlen(s), 8, rgb);
    return 1;
}
static int releases;
static gui_msg_t last_release;
static int animation_events;
static gui_msg_t last_animation;
void client_send(client_t *c, const gui_msg_t *m) {
    (void)c;
    if(m->type == GUI_BUFFER_RELEASE) { releases++; last_release = *m; }
    if(m->type == GUI_ANIMATION_DONE) { animation_events++; last_animation=*m; }
}
void client_forget_window(client_t *c, uint32_t id) { (void)c; (void)id; }
void input_forget_window(int i) { (void)i; }
void input_refresh(void) {}
void drag_forget_window(uint32_t id) { (void)id; }
int drag_active(void) { return 0; }
const buffer_t *drag_picture(int *x, int *y) { *x = *y = 0; return NULL; }
int drag_badge(gui_rect_t *place, uint32_t *color, const uint16_t **rows) {
    (void)place; (void)color; (void)rows;
    return 0;
}
void buffer_unmap(buffer_t *b) { (void)b; }
unsigned long ticks(void) { return 0; }
void input_damage_outline(void) {
    gui_rect_t r=input.size_preview;
    damage_frame_of(r.x,r.y,r.w,r.h);
}

static uint32_t front[W*H], back[W*H], saved[W*H], bg[W*H], title[W*TITLE_H], pixels[WINDOWS][W*H];

static int matches_full(void) {
    if(damage_is_full()) return 0;
    render_compose();
    memcpy(saved, front, sizeof(saved));
    damage_all();
    options.scene = !options.scene;     /* the other way to draw it, too */
    render_compose();
    options.scene = !options.scene;
    return !memcmp(saved, front, sizeof(saved));
}

static int covers(gui_rect_t r) {
    const gui_rect_t *regions;
    int count = damage_regions(&regions), area = 0;
    for(int i = 0; i < count; i++) {
        gui_rect_t a = regions[i];
        int w = (a.x + a.w < r.x + r.w ? a.x + a.w : r.x + r.w) - (a.x > r.x ? a.x : r.x);
        int h = (a.y + a.h < r.y + r.h ? a.y + a.h : r.y + r.h) - (a.y > r.y ? a.y : r.y);
        if(w > 0 && h > 0) area += w * h;
    }
    return area;
}

static void add(int i, int role, int x, int y, int w, int h, uint32_t *buf) {
    desk.win[i] = (window_t){.used = 1, .id = i + 1, .role = role, .x = x, .y = y, .w = w, .h = h,
                             .buf[0] = {buf, w, h}, .parent = -1, .title = "Test"};
    window_order_append(i);
}

static int fixed_scene(void) {
    int part;
    damage_all();
    render_compose();
    if(window_at(380, 90, &part) != 2 || part != AT_CONTENT || window_at(110, 90, &part) != 1 ||
       part != AT_CONTENT || front[90*W+380] != bg[90*W+380] || front[90*W+110] != pixels[1][0])
        return __LINE__;
    /* The corner of the frame resizes, the contents next to it do not */
    if(window_at(90+120, 50+80, &part) != 1 || part != AT_GRIP ||
       window_at(90+119, 50+79, &part) != 1 || part != AT_CONTENT)
        return __LINE__;
    /* Damage nobody can see draws nothing: outside of the screen or below a window */
    damage_rect(-50, -50, 20, 20);
    damage_contents(0, (gui_rect_t){60, 10, 20, 20});
    if(options.scene && damage_pending()) return __LINE__;
    damage_contents(0, (gui_rect_t){0, 0, 60, 10});
    if(options.scene && covers((gui_rect_t){0, 0, W, H}) != 45*10) return __LINE__;
    if(!matches_full()) return __LINE__;
    /* A desktop is not shown below a full screen window; nor one without contents */
    desk.win[1].fullscreen = 1;
    if(window_shown(&desk.win[2]) || window_at(380, 90, &part) != -1) return __LINE__;
    desk.win[1].fullscreen = 0;
    desk.win[1].front = -1;
    if(window_at(170, 60, &part) != 2) return __LINE__;
    desk.win[1].front = 0;
    return 0;
}

static int configure_serials(void) {
    add(6, GUI_ROLE_WINDOW, 90, 50, 8, 8, pixels[3]);
    window_t *w = &desk.win[6];
    w->flags = GUI_FLAG_NODECOR | GUI_FLAG_CONFIGURE_SERIAL;
    w->owner = &clients[0];
    clients[0].windows = 1;
    w->placement_pending = 1;
    window_send_resize(w, 12, 12);
    uint32_t first = w->configure_serial;
    window_send_resize(w, 10, 10);
    uint32_t latest = w->configure_serial;
    if(!first || latest==first || w->configure_applied) return __LINE__;
    gui_msg_t ack = {.type=GUI_ACK_CONFIGURE,.win=w->id,.ch=first};
    if(request_ack_configure(&clients[0],&ack)!=EAGAIN ||
       request_ack_configure(&clients[1],&ack)!=ENOENT) return __LINE__;
    w->buf[1] = (buffer_t){pixels[4],10,10};
    gui_msg_t tx = {.type=GUI_SCENE_APPLY,.code=1};
    tx.scene_changes[0] = (gui_scene_change_t){.win=w->id,.flags=GUI_SCENE_BUFFER,
                                             .slot=1,.serial=1};
    if(request_scene_apply(&clients[0],&tx) || !w->placement_pending ||
       w->configure_applied || w->want_w!=10) return __LINE__;
    ack.ch=latest;
    if(request_ack_configure(&clients[0],&ack) || !w->placement_pending)
        return __LINE__;
    w->frame_wanted=0;
    tx.scene_changes[0].slot=0; tx.scene_changes[0].serial=2;
    if(request_scene_apply(&clients[0],&tx) || !w->placement_pending ||
       w->configure_applied || w->want_w!=10) return __LINE__;
    w->frame_wanted=0;
    tx.scene_changes[0].slot=1; tx.scene_changes[0].serial=3;
    if(request_scene_apply(&clients[0],&tx) || w->placement_pending ||
       w->configure_applied!=latest) return __LINE__;
    window_send_resize(w, 10, 10);
    if(w->configure_acked || w->configure_applied ||
       request_ack_configure(&clients[0],&ack)!=EAGAIN) return __LINE__;
    policy_remove(6);
    damage_all(); render_compose();
    return 0;
}

static int buffer_release_events(void) {
    add(6, GUI_ROLE_WINDOW, 90, 50, 8, 8, pixels[3]);
    window_t *w = &desk.win[6];
    w->owner = &clients[0];
    clients[0].windows = 1;
    w->buf[1] = (buffer_t){pixels[4],8,8};
    w->serial = 41;
    gui_msg_t tx = {.type=GUI_SCENE_APPLY,.code=1};
    tx.scene_changes[0] = (gui_scene_change_t){.win=w->id,.flags=GUI_SCENE_BUFFER,
                                             .slot=1,.serial=42};
    releases = 0;
    if(request_scene_apply(&clients[0], &tx) || releases) return __LINE__;
    w->frame_wanted = 0;
    gui_msg_t enable = {.type=GUI_ENABLE_BUFFER_RELEASE,.win=w->id};
    if(request_buffer_release(&clients[1],&enable)!=ENOENT || w->release_events ||
       request_buffer_release(&clients[0],&enable) || !w->release_events) return __LINE__;
    if(request_scene_apply(&clients[0], &tx)!=EBUSY || releases) return __LINE__;
    tx.scene_changes[0].slot=0; tx.scene_changes[0].serial=43;
    if(request_scene_apply(&clients[0], &tx) || releases!=1 ||
       last_release.win!=w->id || last_release.value!=1 || last_release.ch!=42 ||
       !w->frame_wanted || w->front!=0) return __LINE__;
    w->frame_wanted=0;
    tx.scene_changes[0].slot=1; tx.scene_changes[0].serial=44;
    if(request_scene_apply(&clients[0], &tx) || releases!=2 ||
       last_release.value!=0 || last_release.ch!=43) return __LINE__;
    policy_remove(6);
    damage_all(); render_compose();
    return 0;
}

static int surface_regions(void) {
    add(6, GUI_ROLE_WINDOW, 90, 50, 8, 8, pixels[3]);
    window_t *w = &desk.win[6];
    w->flags = GUI_FLAG_NODECOR | GUI_FLAG_ARGB;
    w->owner = &clients[0];
    clients[0].windows = 1;
    for(int y=0; y<8; y++)
        for(int x=0; x<8; x++)
            pixels[3][y*8+x] = x<4 ? 0xff00ff00 : 0x8000ff00;
    gui_msg_t m = {.type=GUI_INPUT_REGION,.win=w->id,.code=1};
    m.regions[0] = (gui_damage_rect_t){0,0,4,8};
    int part;
    if(request_surface_region(&clients[1],&m)!=ENOENT ||
       request_surface_region(&clients[0],&m) ||
       window_at(92,52,&part)!=6 || part!=AT_CONTENT ||
       window_at(96,52,&part)!=1 || part!=AT_CONTENT) return __LINE__;
    m.code=0;
    if(request_surface_region(&clients[0],&m) ||
       window_at(92,52,&part)!=1) return __LINE__;
    m.value=1;
    if(request_surface_region(&clients[0],&m) ||
       window_at(92,52,&part)!=6) return __LINE__;
    m.type=GUI_OPAQUE_REGION; m.value=0; m.code=1;
    if(request_surface_region(&clients[0],&m)) return __LINE__;
    damage_all(); render_compose();
    damage_contents(1,(gui_rect_t){0,0,4,8});
    if(damage_pending()) return __LINE__;
    damage_contents(1,(gui_rect_t){4,0,4,8});
    if(!damage_pending() || !matches_full()) return __LINE__;
    m.regions[0].w=0;
    if(request_surface_region(&clients[0],&m)!=EINVAL ||
       w->opaque_region_count!=1) return __LINE__;
    m.code=0;
    if(request_surface_region(&clients[0],&m) || !matches_full()) return __LINE__;
    damage_contents(1,(gui_rect_t){0,0,4,8});
    if(!damage_pending()) return __LINE__;
    policy_remove(6);
    damage_all(); render_compose();
    return 0;
}

static int viewport_scene(void) {
    add(6,GUI_ROLE_WINDOW,20,20,16,16,pixels[3]);
    desk.win[6].flags=GUI_FLAG_NODECOR;
    add(7,GUI_ROLE_SUBSURFACE,2,2,4,4,pixels[4]);
    window_t *w=&desk.win[7];
    w->parent=6; scene_window_attach(7); w->owner=&clients[0]; desk.win[6].owner=&clients[0];
    clients[0].windows=2;
    for(int i=0;i<16;i++) pixels[4][i]=0x010000u+i;
    input.x=W-20; input.y=H-20;
    gui_msg_t m={.type=GUI_VIEWPORT,.win=w->id,.x=1,.y=1,.w=2,.h=2};
    if(request_viewport(&clients[1],&m)!=ENOENT ||
       request_viewport(&clients[0],&m)) return __LINE__;
    damage_all(); render_compose();
    if((front[22*W+22]&0xffffff)!=pixels[4][5] ||
       (front[23*W+23]&0xffffff)!=pixels[4][10]) return __LINE__;
    damage_contents(7,(gui_rect_t){0,0,1,1});
    if(damage_pending()) return __LINE__;
    /* Same-sized source movement must invalidate cached sampling geometry. */
    m.x=0;
    if(request_viewport(&clients[0],&m)) return __LINE__;
    render_compose();
    if((front[22*W+22]&0xffffff)!=pixels[4][4]) return __LINE__;
    m.x=1;
    if(request_viewport(&clients[0],&m) || !matches_full()) return __LINE__;
    w->dst_w=w->dst_h=4; w->transform=GUI_TRANSFORM_90;
    damage_all(); render_compose();
    if((front[22*W+22]&0xffffff)!=pixels[4][9] ||
       (front[22*W+25]&0xffffff)!=pixels[4][5]) return __LINE__;
    pixels[4][5]^=0xff;
    damage_contents(7,(gui_rect_t){1,1,1,1});
    if(!damage_pending() || !matches_full()) return __LINE__;
    m.w=4;
    if(request_viewport(&clients[0],&m)!=EINVAL || w->viewport.w!=2) return __LINE__;
    m.x=m.y=m.w=m.h=0;
    if(request_viewport(&clients[0],&m) || !matches_full()) return __LINE__;
    m.x=m.y=1; m.w=m.h=2;
    if(request_viewport(&clients[0],&m)) return __LINE__;
    w->buf[1]=(buffer_t){pixels[5],1,1};
    gui_msg_t tx={.type=GUI_SCENE_APPLY,.code=1};
    tx.scene_changes[0]=(gui_scene_change_t){.win=w->id,.flags=GUI_SCENE_BUFFER,.slot=1,.serial=1};
    if(request_scene_apply(&clients[0],&tx) || w->viewport.w || !matches_full()) return __LINE__;
    policy_remove(6); damage_all(); render_compose();
    return 0;
}

static int linear_scene(void) {
    add(6,GUI_ROLE_WINDOW,20,20,16,16,pixels[3]);
    desk.win[6].flags=GUI_FLAG_NODECOR;
    for(int i=0;i<256;i++) pixels[3][i]=0;
    add(7,GUI_ROLE_SUBSURFACE,2,2,2,1,pixels[4]);
    window_t *w=&desk.win[7];
    w->parent=6; scene_window_attach(7); w->owner=&clients[0]; desk.win[6].owner=&clients[0];
    clients[0].windows=2;
    w->flags=GUI_FLAG_ARGB;
    w->dst_w=3; w->dst_h=1;
    pixels[4][0]=0xffff0000; pixels[4][1]=0x000000ff;
    gui_msg_t m={.type=GUI_SURFACE_FILTER,.win=w->id,.value=GUI_FILTER_LINEAR};
    if(request_surface_filter(&clients[1],&m)!=ENOENT ||
       request_surface_filter(&clients[0],&m)) return __LINE__;
    input.x=W-20; input.y=H-20;
    damage_all(); render_compose();
    if((front[22*W+22]&0xffffff)!=0xff0000 ||
       (front[22*W+23]&0xffffff)!=0x800000 ||
       (front[22*W+24]&0xffffff)!=0) return __LINE__;
    w->opaque_region_count=1;
    w->opaque_regions[0]=(gui_rect_t){0,0,1,1};
    scene_node_t nodes[MAX_SCENE_NODES]; int count=scene_collect(nodes);
    for(int i=0;i<count;i++) if(nodes[i].index==7 && nodes[i].cover_count) return __LINE__;
    pixels[4][1]=0xff0000ff;
    damage_contents(7,(gui_rect_t){1,0,1,1});
    if(!damage_pending() || !matches_full() ||
       (front[22*W+23]&0xffffff)!=0x800080) return __LINE__;
    w->transform=GUI_TRANSFORM_90; w->dst_w=1; w->dst_h=3;
    damage_all(); render_compose();
    if((front[23*W+22]&0xffffff)!=0x800080) return __LINE__;
    m.value=9;
    if(request_surface_filter(&clients[0],&m)!=EINVAL || w->filter!=GUI_FILTER_LINEAR)
        return __LINE__;
    m.value=GUI_FILTER_NEAREST;
    if(request_surface_filter(&clients[0],&m) || !matches_full()) return __LINE__;
    policy_remove(6); damage_all(); render_compose();
    return 0;
}

static int affine_scene(void) {
    add(6,GUI_ROLE_WINDOW,20,20,16,16,pixels[3]);
    desk.win[6].flags=GUI_FLAG_NODECOR;
    for(int i=0;i<256;i++) pixels[3][i]=0;
    add(7,GUI_ROLE_SUBSURFACE,4,4,2,2,pixels[4]);
    window_t *w=&desk.win[7];
    w->parent=6; scene_window_attach(7); w->owner=&clients[0]; desk.win[6].owner=&clients[0];
    clients[0].windows=2;
    pixels[4][0]=0xff0000; pixels[4][1]=0x00ff00;
    pixels[4][2]=0x0000ff; pixels[4][3]=0xffffff;
    gui_affine_t a={GUI_AFFINE_ONE,GUI_AFFINE_ONE,0,GUI_AFFINE_ONE,0,0};
    gui_msg_t m={.type=GUI_SURFACE_AFFINE,.win=w->id,.value=1};
    memcpy(m.text,&a,sizeof(a));
    if(request_surface_affine(&clients[1],&m)!=ENOENT ||
       request_surface_affine(&clients[0],&m)) return __LINE__;
    input.x=W-20; input.y=H-20;
    damage_all(); render_compose();
    if((front[24*W+24]&0xffffff)!=0xff0000 ||
       (front[25*W+24]&0xffffff)!=0 ||
       (front[25*W+26]&0xffffff)!=0xffffff) return __LINE__;
    pixels[4][3]=0x123456;
    damage_contents(7,(gui_rect_t){1,1,1,1});
    if(!damage_pending() || !matches_full()) return __LINE__;
    a=(gui_affine_t){0,-GUI_AFFINE_ONE,GUI_AFFINE_ONE,0,2*GUI_AFFINE_ONE,0};
    memcpy(m.text,&a,sizeof(a));
    if(request_surface_affine(&clients[0],&m) || !matches_full() ||
       (front[24*W+24]&0xffffff)!=0x0000ff ||
       (front[24*W+25]&0xffffff)!=0xff0000) return __LINE__;
    memset(m.text,0,sizeof(a));
    if(request_surface_affine(&clients[0],&m)!=EINVAL || !w->affine_set) return __LINE__;
    m.value=0;
    if(request_surface_affine(&clients[0],&m) || !matches_full() || w->affine_set)
        return __LINE__;
    policy_remove(6); damage_all(); render_compose();
    return 0;
}

static int animation_scene(void) {
    add(6,GUI_ROLE_WINDOW,20,20,24,24,pixels[3]);
    desk.win[6].flags=GUI_FLAG_NODECOR;
    for(int i=0;i<24*24;i++) pixels[3][i]=0;
    add(7,GUI_ROLE_SUBSURFACE,2,2,2,2,pixels[4]);
    window_t *w=&desk.win[7];
    w->parent=6; scene_window_attach(7); w->owner=&clients[0]; desk.win[6].owner=&clients[0];
    clients[0].windows=2;
    for(int i=0;i<4;i++) pixels[4][i]=0xffffff;
    input.x=W-20; input.y=H-20;
    damage_all(); render_compose();
    gui_msg_t m={.type=GUI_SURFACE_ANIMATE,.win=w->id,
        .code=GUI_ANIMATE_POSITION|GUI_ANIMATE_OPACITY,.x=12,.y=8,.value=55,
        .w=100,.h=GUI_EASE_SMOOTH,.ch=9};
    animation_events=0;
    if(request_surface_animation(&clients[1],&m)!=ENOENT ||
       request_surface_animation(&clients[0],&m) ||
       animation_timeout(0,100)!=0) return __LINE__;
    animation_tick(50,16);
    if(w->x!=7 || w->y!=5 || w->opacity!=155 || animation_events ||
       animation_timeout(50,100)!=16 || !damage_pending() || !matches_full())
        return __LINE__;
    animation_tick(51,16);
    if(w->x!=7) return __LINE__;
    animation_tick(100,16);
    if(w->x!=12 || w->y!=8 || w->opacity!=55 || w->animation.flags ||
       animation_events!=1 || last_animation.ch!=9 || last_animation.value!=1 ||
       animation_timeout(100,100)!=100 || !matches_full()) return __LINE__;
    m.ch=10; m.x=5; m.value=255; m.h=GUI_EASE_OUT_CUBIC;
    if(request_surface_animation(&clients[0],&m)) return __LINE__;
    animation_tick(50,16);
    if(w->x>=9 || w->opacity<=155) return __LINE__;
    gui_msg_t tx={.type=GUI_SCENE_APPLY,.code=1};
    tx.scene_changes[0]=(gui_scene_change_t){.win=w->id,.flags=GUI_SCENE_VISUAL,
                                           .x=3,.y=3,.opacity=255};
    if(request_scene_apply(&clients[0],&tx) || animation_events!=2 ||
       last_animation.ch!=10 || last_animation.value || w->animation.flags ||
       w->x!=3 || !matches_full()) return __LINE__;
    m.w=0;
    if(request_surface_animation(&clients[0],&m)!=EINVAL) return __LINE__;
    m.w=100; m.win=desk.win[6].id;
    if(request_surface_animation(&clients[0],&m)!=EPERM) return __LINE__;
    policy_remove(6); damage_all(); render_compose();
    return 0;
}

static int offscreen_capture(void) {
    uint32_t captured[8*6+2];
    input.x=W-20; input.y=H-20;
    damage_all(); render_compose();
    memcpy(saved,back,sizeof(back));
    gui_rect_t r={100,80,8,6};
    captured[0]=captured[8*6+1]=0xdeadbeef;
    if(render_capture(r,captured+1) || memcmp(saved,back,sizeof(back)) ||
       captured[0]!=0xdeadbeef || captured[8*6+1]!=0xdeadbeef)
        return __LINE__;
    for(int y=0;y<r.h;y++) for(int x=0;x<r.w;x++)
        if(captured[1+y*r.w+x]!=front[(r.y+y)*W+r.x+x]) return __LINE__;
    if(render_capture((gui_rect_t){W-1,H-1,2,2},captured)!=-EINVAL) return __LINE__;
    /* A second capture reuses storage, but must initialize all pixels. */
    r.x=101; r.y=81;
    if(render_capture(r,captured+1) || memcmp(saved,back,sizeof(back))) return __LINE__;
    for(int y=0;y<r.h;y++) for(int x=0;x<r.w;x++)
        if(captured[1+y*r.w+x]!=front[(r.y+y)*W+r.x+x]) return __LINE__;
    return 0;
}

static int independent_solid(void) {
    int part;
    /* Scene-only primitive appears above desktop and client surfaces without
     * entering the window table or intercepting input. */
    int windows=desk.count;
    damage_all(); render_compose();
    sg_id id=scene_solid_create((gui_rect_t){100,80,8,6},0x123456);
    if(!id || desk.count!=windows || !damage_pending() || !matches_full() ||
       (front[80*W+100]&0xffffff)!=0x123456 ||
       window_at(100,80,&part)!=1 || part!=AT_CONTENT) return __LINE__;
    damage_contents(1,(gui_rect_t){10,30,8,6});
    if(damage_pending()) return __LINE__;
    if(scene_solid_update(id,(gui_rect_t){101,81,8,6},0xabcdef) ||
       !matches_full() || (front[81*W+101]&0xffffff)!=0xabcdef ||
       (front[80*W+100]&0xffffff)==0x123456) return __LINE__;
    if(scene_solid_destroy(id) || !matches_full() || desk.count!=windows ||
       scene_solid_update(id,(gui_rect_t){0,0,1,1},0)!=-1) return __LINE__;
    return 0;
}

static int visual_scene(void) {
    // No decorations or cursor overlap: inspect exact alpha and transformed pixels.
    input.x = W-20;
    input.y = H-20;
    add(6, GUI_ROLE_WINDOW, 20, 20, 8, 8, pixels[3]);
    desk.win[6].flags = GUI_FLAG_NODECOR | GUI_FLAG_ARGB;
    for(int k=0; k<64; k++) pixels[3][k] = 0x80ff0000;
    add(7, GUI_ROLE_SUBSURFACE, 1, 1, 2, 2, pixels[4]);
    desk.win[7].parent = 6; scene_window_attach(7);
    desk.win[7].dst_w = desk.win[7].dst_h = 4;
    desk.win[7].transform = GUI_TRANSFORM_90;
    pixels[4][0]=0xff0000; pixels[4][1]=0x00ff00;
    pixels[4][2]=0x0000ff; pixels[4][3]=0xffffff;
    damage_all();
    render_compose();
    if((front[21*W+21]&0xffffff)!=0x0000ff ||
       (front[21*W+24]&0xffffff)!=0xff0000) return __LINE__;
    unsigned under=bg[20*W+20], expected=0;
    for(unsigned shift=0; shift<=16; shift+=8)
        expected |= (((((0xff0000u>>shift)&255)*128+((under>>shift)&255)*127+127)/255)<<shift);
    if((front[20*W+20]&0xffffff)!=expected) return __LINE__;
    /* Single source pixel maps to a 2x2 destination rectangle under
     * each rotation, rather than invalidating the entire root. */
    const int dx[] = {21,23,23,21}, dy[] = {21,21,23,23};
    for(int t = 0; t < 4; t++) {
        desk.win[7].transform = t;
        damage_all();
        render_compose();
        pixels[4][0] ^= 0x0000ff;
        damage_contents(7, (gui_rect_t){0,0,1,1});
        const gui_rect_t *regions;
        if(damage_regions(&regions) != 1 ||
           regions[0].x != dx[t] || regions[0].y != dy[t] ||
           regions[0].w != 2 || regions[0].h != 2 || !matches_full())
            return __LINE__;
    }
    desk.win[7].transform = GUI_TRANSFORM_90;
    damage_all();
    render_compose();
    int part;
    if(window_at(21,21,&part)!=6 || part!=AT_CONTENT) return __LINE__;
    // Both property and buffer updates must pass ownership/slot checks before
    // any visible state changes; one bad entry must leave both untouched.
    desk.win[6].owner = desk.win[7].owner = &clients[0];
    clients[0].windows = 2;
    desk.win[6].buf[1] = (buffer_t){pixels[5],8,8};
    desk.win[7].buf[1] = (buffer_t){pixels[5],2,2};
    gui_msg_t tx = {.type=GUI_SCENE_APPLY,.code=2};
    tx.scene_changes[0] = (gui_scene_change_t){.win=7,.opacity=128,
        .flags=GUI_SCENE_VISUAL|GUI_SCENE_BUFFER,.slot=1,.serial=10};
    tx.scene_changes[1] = (gui_scene_change_t){.win=8,.x=2,.y=2,.opacity=255,
        .flags=GUI_SCENE_VISUAL|GUI_SCENE_BUFFER,.slot=3,.serial=11};
    if(request_scene_apply(&clients[0],&tx)!=EINVAL || desk.win[6].front!=0 ||
       desk.win[6].opacity_set || desk.win[7].x!=1) return __LINE__;
    tx.scene_changes[1].slot=1;
    if(request_scene_apply(&clients[1],&tx)!=ENOENT || desk.win[6].front!=0) return __LINE__;
    if(request_scene_apply(&clients[0],&tx) || desk.win[6].front!=1 ||
       desk.win[7].front!=1 || desk.win[6].opacity!=128 || desk.win[7].x!=2 ||
       desk.win[6].serial!=10 || desk.win[7].serial!=11) return __LINE__;
    render_compose();
    gui_msg_t child = {.type=GUI_SCENE_APPLY,.code=1};
    child.scene_changes[0] = (gui_scene_change_t){.win=8,.x=1,.y=3,.w=4,.h=4,
        .opacity=200,.flags=GUI_SCENE_VISUAL};
    if(request_scene_apply(&clients[0], &child) || damage_is_full() ||
       !damage_pending() || !matches_full()) return __LINE__;
    policy_remove(6);
    if(desk.win[7].used) return __LINE__;
    return 0;
}

static int some(int n) { return rand() % n; }

/* Windows moving, resized, raised and drawing at random */
static int random_steps(int steps) {
    for(int n = 0; n < steps; n++) {
        int i = some(WINDOWS - 1);
        if(i >= 2) i++;                 /* not the desktop */
        window_t *w = &desk.win[i];
        switch(some(6)) {
            case 0:
                damage_window(w);
                w->x = some(W + 100) - 100;
                w->y = some(H + 60) - 40;
                damage_window(w);
                break;
            case 1:
                for(int y = 0; y < w->h / 2; y++)
                    for(int x = 0; x < w->w / 2; x++) w->buf[0].pixels[y * w->w + x] = n * 77;
                damage_contents(i, (gui_rect_t){0, 0, w->w / 2, w->h / 2});
                break;
            case 2:
                policy_raise(i);
                break;
            case 3:
                policy_focus(i);
                break;
            case 4:
                damage_pointer(input.x, input.y);
                input.x = some(W);
                input.y = some(H);
                damage_pointer(input.x, input.y);
                break;
            case 5:
                if(input.sizing >= 0) input_damage_outline();
                input.sizing = input.sizing >= 0 ? -1 : i;
                input.size_preview=(gui_rect_t){w->x,w->y,64+some(200),32+some(100)};
                if(input.sizing >= 0) input_damage_outline();
                break;
        }
        /* The outline goes with its window */
        if(input.sizing == i) {
            input_damage_outline();
            input.sizing = -1;
        }
        if(n % 3 == 0 && !matches_full()) return n + 1;
    }
    return 0;
}

static int decoration_visual(void) {
    window_t *w=&desk.win[1];
    int bx=window_box_x(w,0),by=w->y-TITLE_H+BUTTON_Y,part;
    input.x=380; input.y=160;
    policy_focus(1); damage_all(); render_compose();
    decoration_style_t active=decoration_style(1,0);
    if(front[(by+5)*W+bx+19]!=active.button ||
       front[(w->y-1)*W+w->x+11]!=active.accent ||
       front[w->y*W+w->x+w->w+BORDER+2]==bg[w->y*W+w->x+w->w+BORDER+2])
        return __LINE__;
    if(window_at(bx+5,by+5,&part)!=1 || part!=AT_CLOSE ||
       window_at(bx+5,w->y-1,&part)!=1 || part!=AT_TITLE) return __LINE__;
    damage_pointer(input.x,input.y); input.x=bx+5; input.y=by+5;
    damage_pointer(input.x,input.y);
    if(!matches_full() || front[(by+5)*W+bx+19]!=active.close_hover) return __LINE__;
    damage_pointer(input.x,input.y); input.x=380; input.y=160;
    damage_pointer(input.x,input.y);
    if(!matches_full() || front[(by+5)*W+bx+19]!=active.button) return __LINE__;
    policy_focus(-1);
    if(!matches_full() || front[(by+5)*W+bx+19]!=decoration_style(0,0).button)
        return __LINE__;
    if(decoration_style(1,1).shadow_alpha || decoration_style(1,1).radius ||
       decoration_shadow_alpha(0,0,104)<=decoration_shadow_alpha(8,0,104) ||
       decoration_shadow_alpha(SHADOW_RADIUS,0,104)) return __LINE__;
    return 0;
}

static int edge_resize(void) {
    window_t *w=&desk.win[1];
    window_t old=*w;
    gui_rect_t f=window_frame(w);
    int cx=w->x+w->w/2,cy=w->y+w->h/2;
    int x[8]={f.x,f.x+f.w-1,cx,cx,f.x,f.x+f.w-1,f.x,f.x+f.w-1};
    int y[8]={cy,cy,f.y,f.y+f.h-1,f.y,f.y,f.y+f.h-1,f.y+f.h-1};
    int e[8]={1,2,4,8,5,6,9,10};
    for(int n=0;n<8;n++) {
        if(window_resize_edges(w,x[n],y[n])!=e[n]) return __LINE__;
        gui_rect_t a={w->x,w->y,w->w,w->h},r=resize_geometry(a,e[n],12,9);
        if((e[n]&1) && r.x+r.w!=a.x+a.w) return __LINE__;
        if((e[n]&4) && r.y+r.h!=a.y+a.h) return __LINE__;
        if(!(e[n]&1) && r.x!=a.x) return __LINE__;
        if(!(e[n]&4) && r.y!=a.y) return __LINE__;
        if(!(e[n]&3) && r.w!=a.w) return __LINE__;
        if(!(e[n]&12) && r.h!=a.h) return __LINE__;
    }
    if(window_resize_edges(w,cx,cy) || window_resize_edges(w,cx,w->y-5)) return __LINE__;
    gui_rect_t a={w->x,w->y,w->w,w->h},r=resize_geometry(a,5,10000,10000);
    if(r.w!=64 || r.h!=32 || r.x+r.w!=a.x+a.w || r.y+r.h!=a.y+a.h) return __LINE__;
    w->owner=&clients[0]; w->flags|=GUI_FLAG_CONFIGURE_SERIAL;
    r=resize_geometry(a,5,-20,-15);
    window_request_resize(w,r,5);
    uint32_t serial=w->configure_serial;
    window_request_resize(w,r,5);
    if(w->configure_serial!=serial || !w->placement_pending) return __LINE__;
    gui_msg_t tx={.type=GUI_SCENE_APPLY,.code=1};
    tx.scene_changes[0]=(gui_scene_change_t){.win=w->id,.flags=GUI_SCENE_BUFFER,.slot=1,.serial=7};
    w->buf[1]=(buffer_t){pixels[1],a.w+8,a.h+6};
    w->frame_wanted=0;
    if(request_scene_apply(&clients[0],&tx) || w->x+w->w!=a.x+a.w ||
       w->y+w->h!=a.y+a.h || !w->placement_pending || w->want_w!=r.w) return __LINE__;
    gui_msg_t ack={.win=w->id,.ch=serial};
    if(request_ack_configure(&clients[0],&ack)) return __LINE__;
    w->buf[0]=(buffer_t){pixels[1],r.w,r.h}; w->frame_wanted=0;
    tx.scene_changes[0].slot=0;
    if(request_scene_apply(&clients[0],&tx) || w->x!=r.x || w->y!=r.y ||
       w->placement_pending || w->configure_applied!=serial) return __LINE__;
    *w=old;
    damage_all(); render_compose();
    return 0;
}

static int tiling(void) {
    gui_rect_t work = {11, 7, 399, 201};
    gui_rect_t a = snap_frame(work, GUI_MANAGE_TILE_TOP_LEFT);
    gui_rect_t b = snap_frame(work, GUI_MANAGE_TILE_BOTTOM_RIGHT);
    if(a.x != 11 || a.y != 7 || a.w != 199 || a.h != 100 ||
       b.x != 210 || b.y != 107 || b.w != 200 || b.h != 101) return __LINE__;
    if(snap_target(work, 11, 8) != GUI_MANAGE_TILE_TOP_LEFT ||
       snap_target(work, 410, 220) != GUI_MANAGE_TILE_BOTTOM_RIGHT ||
       snap_target(work, 210, 7) != GUI_MANAGE_MAXIMIZE ||
       snap_target(work, 210, 207) != 0 ||
       snap_target(work, 210, 90) != 0) return __LINE__;
    window_t original = desk.win[0];
    window_t *w = &desk.win[0];
    w->want_w = w->w; w->want_h = w->h;
    w->owner = &clients[0];
    if(policy_tile(0, GUI_MANAGE_TILE_LEFT) ||
       w->tiled != GUI_MANAGE_TILE_LEFT || w->maximized ||
       w->x != BORDER || w->want_w != W/2-2*BORDER) return __LINE__;
    if(policy_tile(0, GUI_MANAGE_TILE_BOTTOM_RIGHT) ||
       w->max_x != original.x || w->max_y != original.y ||
       w->max_w != original.w || w->max_h != original.h) return __LINE__;
    policy_maximize(0, 1);
    if(w->tiled || !w->maximized || w->max_x != original.x) return __LINE__;
    if(policy_tile(0, GUI_MANAGE_TILE_RIGHT) || w->maximized) return __LINE__;
    policy_restore(0);
    if(w->tiled || w->maximized || w->x != original.x || w->y != original.y ||
       w->want_w != original.w || w->want_h != original.h) return __LINE__;
    /* A client may still be committing its earlier size. Use the same
     * commit path as atomic transactions, then acknowledge the requested size. */
    if(policy_tile(0, GUI_MANAGE_TILE_LEFT)) return __LINE__;
    int desired_w = w->want_w, desired_h = w->want_h;
    w->buf[1] = (buffer_t){pixels[0], 90, 70};
    gui_msg_t tx = {.type = GUI_SCENE_APPLY, .code = 1};
    tx.scene_changes[0] = (gui_scene_change_t){.win = w->id, .flags = GUI_SCENE_BUFFER,
                                               .slot = 1, .serial = 1};
    if(request_scene_apply(&clients[0], &tx) || w->w != 90 ||
       w->want_w != desired_w || w->want_h != desired_h || !w->placement_pending) return __LINE__;
    w->frame_wanted = 0;
    w->buf[0] = (buffer_t){pixels[0], desired_w, desired_h};
    tx.scene_changes[0].slot = 0;
    if(request_scene_apply(&clients[0], &tx) || w->placement_pending ||
       w->w != desired_w || w->h != desired_h) return __LINE__;
    policy_restore(0);
    if(!w->placement_pending || w->want_w != original.w || w->want_h != original.h) return __LINE__;
    w->frame_wanted = 0;
    tx.scene_changes[0].slot = 1;
    if(request_scene_apply(&clients[0], &tx) || w->want_w != original.w ||
       w->want_h != original.h || w->x != original.x || w->y != original.y) return __LINE__;
    w->flags |= GUI_FLAG_NORESIZE;
    if(policy_tile(0, GUI_MANAGE_TILE_LEFT) != EPERM) return __LINE__;
    *w = original;
    damage_all();
    render_compose();
    input.snap = GUI_MANAGE_TILE_RIGHT;
    input.snap_preview = snap_frame(desk.work, input.snap);
    a = input.snap_preview;
    damage_rect(a.x, a.y, a.w, a.h);
    if(!matches_full()) return __LINE__;
    input.snap = 0;
    damage_rect(a.x, a.y, a.w, a.h);
    if(!matches_full()) return __LINE__;
    return 0;
}

static int pacing(void) {
    unsigned long cost=0;
    if(scheduler_interval(&cost,1)!=16) return __LINE__;
    for(int n=0;n<30;n++) scheduler_interval(&cost,1000);
    if(scheduler_interval(&cost,1000)!=33) return __LINE__;
    for(int n=0;n<30;n++) scheduler_interval(&cost,1);
    if(scheduler_interval(&cost,1)!=16) return __LINE__;
    if(scheduler_deadline(100,110,16,1)!=126 ||
       scheduler_deadline(110,100,16,1)!=126 ||
       scheduler_deadline(100,110,16,0)!=360) return __LINE__;
    return 0;
}

/* A second device records operations and performs its simulated native
 * presentation only at wait(), without a framebuffer or CPU renderer. */
static int native_presented,native_retained,native_drained,native_close_bad;
static int native_open(output_t *o,int fd) {
    (void)fd;
    o->fb.width=640; o->fb.height=480;
    return 0;
}
static void native_close(output_t *o) { (void)o; }
static int native_present(output_t *o,const output_native_image_t *i) {
    if(i->width!=o->fb.width || i->height!=o->fb.height ||
       i->device!=10 || i->image!=20 || i->format!=RENDER_XRGB8888) return -EINVAL;
    native_presented++; native_retained=1;
    return 0;
}
static void native_drain(output_t *o) {
    (void)o; native_retained=0; native_drained++;
}
static const display_backend_t native_display={
    .open=native_open,.close=native_close,.present_native=native_present,
    .drain_native=native_drain
};

static struct {
    const render_frame_t *frame;
    uint32_t live;
    unsigned passes,regions;
    int submitted,waited,aborted,fail;
} deferred;
static int deferred_init(const render_output_info_t *m) {
    return m->capabilities==OUTPUT_NATIVE_IMAGE && m->width==640 &&
           !m->cpu_layout.pitch && !screen.front && !screen.back ? 0 : -1;
}
static void deferred_close(void) { if(native_retained) native_close_bad=1; }
static int deferred_begin(const render_frame_t *f) {
    deferred.frame=f; deferred.live=0; deferred.passes=deferred.regions=0;
    deferred.submitted=0;
    return 0;
}
static int deferred_region(const render_frame_t *f,gui_rect_t r) {
    if(f!=deferred.frame || !r.w || deferred.live) return -EINVAL;
    deferred.regions++;
    return 0;
}
static int deferred_acquire(unsigned r) { deferred.live|=1u<<r; return 0; }
static void deferred_release(unsigned r) { deferred.live&=~(1u<<r); }
static int deferred_record(render_pass_t p) {
    if(!deferred.live) return -EINVAL;
    if(deferred.fail==1 && p==RENDER_PASS_SCENE) return -EIO;
    deferred.passes|=1u<<p;
    return 0;
}
static void deferred_end(void) {}
static int deferred_submit(render_ticket_t *t) {
    if(deferred.live || deferred.fail==2) return -EIO;
    deferred.submitted=1; *t=42; return 0;
}
static int deferred_wait(render_ticket_t t) {
    const render_frame_t *f=deferred.frame;
    deferred.frame=NULL; deferred.waited++;
    if(!f || t!=42 || !deferred.submitted || deferred.live) return -EINVAL;
    if(deferred.fail==3) return -EIO;
    const render_image_t *image=render_frame_image(f,1);
    if(f->count!=1 || !image || image->host_data!=pixels[0] ||
       image->width!=8 || image->format!=RENDER_XRGB8888 ||
       strcmp(f->nodes[0].decoration.title,"Test")) return -EINVAL;
    if(f->capture) {
        if(deferred.passes!=(1u<<RENDER_PASS_CLEAR|1u<<RENDER_PASS_SCENE|1u<<RENDER_PASS_READBACK))
            return -EINVAL;
        f->readback[0]=0x123456;
        return 0;
    }
    if(deferred.passes!=(1u<<RENDER_PASS_CLEAR|1u<<RENDER_PASS_SCENE|
        1u<<RENDER_PASS_OVERLAY|1u<<RENDER_PASS_POINTER|1u<<RENDER_PASS_PRESENT)) return -EINVAL;
    return output_present_native(&(output_native_image_t){
        .device=10,.image=20,.width=640,.height=480,.format=RENDER_XRGB8888});
}
static void deferred_abort(void) {
    deferred.frame=NULL; deferred.live=0; deferred.aborted++;
}
static const render_device_t deferred_device={
    .name="deferred-test",.init=deferred_init,.close=deferred_close,
    .begin=deferred_begin,.begin_region=deferred_region,.acquire=deferred_acquire,
    .release=deferred_release,.record=deferred_record,.end_region=deferred_end,
    .submit=deferred_submit,.wait=deferred_wait,.abort=deferred_abort
};
static int device_boundary(void) {
    if(render_select(NULL)!=-1 || output_select(&native_display) ||
       render_init(-1)!=-1 || errno!=ENOTSUP || screen.fb.width) return __LINE__;
    if(render_select(&deferred_device) || render_init(-1) ||
       output_capabilities()!=OUTPUT_NATIVE_IMAGE || screen.front || screen.back)
        return __LINE__;
    if(output_present_native(NULL)!=-EINVAL ||
       output_present((uint8_t *)pixels[0],(gui_rect_t){0,0,1,1},0)!=-ENOTSUP)
        return __LINE__;
    add(0,GUI_ROLE_WINDOW,10,10,8,8,pixels[0]);
    damage_all();
    for(int fail=1;fail<=3;fail++) {
        deferred.fail=fail;
        if(render_compose()!=-EIO || !damage_is_full() || deferred.live ||
           deferred.frame || native_presented) return __LINE__;
    }
    if(deferred.aborted!=2 || deferred.waited!=1) return __LINE__;
    deferred.fail=0;
    if(render_compose() || damage_pending() || native_presented!=1 ||
       deferred.waited!=2 || deferred.frame) return __LINE__;
    uint32_t pixel=0;
    if(render_capture((gui_rect_t){10,10,1,1},&pixel) || pixel!=0x123456 ||
       native_presented!=1 || deferred.waited!=3) return __LINE__;
    window_storage_close();
    render_close();
    if(native_retained || native_drained!=1 || native_close_bad ||
       render_select(&render_software_device) || output_select(&display_framebuffer_backend))
        return __LINE__;
    return 0;
}

static int output_lifecycle(void) {
    if(output_select(NULL) != -1 || errno != EINVAL) return __LINE__;
    if(output_select(&display_headless_backend) || output_open(-1)) return __LINE__;
    if(SCREEN_W != 640 || SCREEN_H != 480 || !screen.fast32 ||
       !screen.front || output_direct_target() || screen.clock.interval != 16)
        return __LINE__;
    if(output_select(&display_framebuffer_backend) != -1 || errno != EBUSY ||
       output_open(-1) != -1 || errno != EBUSY) return __LINE__;
    uint8_t *source = malloc((size_t)screen.fb.size);
    if(!source) return __LINE__;
    memset(source, 0x5a, (size_t)screen.fb.size);
    output_present(source, (gui_rect_t){2, 3, 4, 2}, 0);
    size_t pos = 3 * screen.fb.pitch + 2 * 4;
    int bad = screen.front[pos] != 0x5a || screen.front[pos-1] != 0 ||
              screen.front[pos+16] != 0 || screen.front[pos+screen.fb.pitch] != 0x5a ||
              screen.front[pos+2*screen.fb.pitch] != 0;
    output_present(source, (gui_rect_t){-1, 0, 2, 2}, 0);
    if(screen.front[0] != 0) bad = 1;
    output_present(source, (gui_rect_t){0, 0, SCREEN_W, SCREEN_H}, 1);
    if(memcmp(source, screen.front, (size_t)screen.fb.size)) bad = 1;
    free(source);
    frame_clock_t other;
    frame_clock_init(&other);
    frame_clock_record(&screen.clock, 100, 133, 1);
    if(screen.clock.composed != 100 || other.composed || other.interval != 16) bad = 1;
    output_close();
    output_close();
    if(bad || screen.front || screen.fb.width) return __LINE__;
    /* Exercise the actual renderer init/close and a backend without a direct
     * target; the existing scene tests below exercise the framebuffer path. */
    if(render_init(-1)) return __LINE__;
    damage_all();
    render_compose();
    render_close();
    if(screen.back || screen.front || output_select(&display_framebuffer_backend))
        return __LINE__;
    if(output_open(-1) != -1 || errno != EBADF || screen.front) return __LINE__;
    return 0;
}

static int buffer_budget(void) {
    /* Synthetic mappings: only dimensions and pointer presence are inspected. */
    const int size = 4096;
    const uint64_t bytes = 64ULL * 1024 * 1024;
    if(buffer_budget_check(&clients[1], NULL, 0, 1) != EINVAL) return __LINE__;
    for(int i = 0; i < 10; i++) {
        int slot = window_alloc();
        if(slot != i) return __LINE__;
        desk.win[i].used = 1;
        desk.win[i].owner = &clients[1+i/4];
        desk.win[i].buf[0] = (buffer_t){pixels[0],size,size};
    }
    if(buffer_mapped_bytes(NULL) != 10*bytes ||
       buffer_mapped_bytes(&clients[1]) != 4*bytes ||
       buffer_budget_check(&clients[1], NULL, 1, 1) != ENOMEM ||
       buffer_budget_check(&clients[2], &desk.win[0].buf[0], 1, 1) != ENOMEM)
        return __LINE__;
    if(buffer_budget_check(&clients[1], &desk.win[0].buf[0], size, size))
        return __LINE__;
    if(buffer_budget_check(&clients[3], NULL, 1, 1) != ENOMEM) return __LINE__;
    clients[0].trusted = 1;
    if(buffer_budget_check(&clients[0], NULL, size, size)) return __LINE__;
    clients[0].trusted = 0;
    desk.win[0].buf[0] = (buffer_t){0};
    if(buffer_mapped_bytes(&clients[1]) != 3*bytes ||
       buffer_budget_check(&clients[1], NULL, size, size)) return __LINE__;
    desk.win[0].buf[0] = (buffer_t){pixels[0],1,1};
    if(buffer_mapped_bytes(&clients[1]) != 3*bytes+4096) return __LINE__;
    window_storage_close();
    return 0;
}

static int graph_runs;
static int graph_run(void *context) {
    int *count=context;
    (*count)++; graph_runs++;
    return 0;
}
static int graph_fail(void *context) { (void)context; return -17; }

static int render_resource_test(void) {
    rr_manager_t m; rr_init(&m,1024);
    rr_desc_t d={8,8,32,4};
    if(rr_acquire(&m,(rr_desc_t){8,8,31,4},1) ||
       rr_acquire(&m,(rr_desc_t){0,8,32,4},1)) return __LINE__;
    rr_id a=rr_acquire(&m,d,1);
    if(!a || m.allocated!=256 || rr_get(&m,a)->bytes!=256 ||
       rr_retain(&m,a) || rr_release(&m,a) || rr_close(&m)!=-1) return __LINE__;
    uint8_t *data=rr_get(&m,a)->data;
    if(rr_release(&m,a) || rr_get(&m,a) || rr_release(&m,a)!=-1 ||
       m.allocated!=256) return __LINE__;
    rr_id b=rr_acquire(&m,d,1);
    if(!b || b==a || rr_get(&m,b)->data!=data) return __LINE__;
    uint32_t imported[64]={0};
    rr_id c=rr_import(&m,d,imported,sizeof(imported));
    if(!c || rr_get(&m,c)->owned || m.allocated!=256 ||
       rr_import(&m,d,imported,255)) return __LINE__;
    rr_id large=rr_acquire(&m,(rr_desc_t){16,16,64,4},0);
    if(large || rr_release(&m,b) || rr_release(&m,c)) return __LINE__;
    large=rr_acquire(&m,(rr_desc_t){16,16,64,4},0);
    if(!large || m.allocated!=1024 || rr_release(&m,large) ||
       m.allocated || rr_close(&m)) return __LINE__;
    return 0;
}

typedef struct { uint32_t live; int acquired,released,fail; } graph_lifetime_t;
static int life_acquire(void *context,unsigned resource) {
    graph_lifetime_t *s=context;
    if((int)resource==s->fail) return -19;
    s->live|=1u<<resource; s->acquired++;
    return 0;
}
static void life_release(void *context,unsigned resource) {
    graph_lifetime_t *s=context;
    s->live&=~(1u<<resource); s->released++;
}
static int life_pass(void *context) {
    graph_lifetime_t *s=context;
    return s->live ? 0 : -20;
}
static int graph_lifetimes(void) {
    render_graph_t g; rg_init(&g,0);
    if(rg_add(&g,"a",0,1,life_pass)<0 || rg_add(&g,"b",1,2,life_pass)<0 ||
       rg_add(&g,"c",2,4,life_pass)<0 || rg_compile(&g) ||
       g.begin[0]!=1 || g.end[1]!=1 || g.begin[2]!=4 || g.end[2]!=6)
        return __LINE__;
    graph_lifetime_t s={.fail=-1};
    if(rg_execute_resources(&g,&s,life_acquire,life_release) ||
       s.live || s.acquired!=3 || s.released!=3) return __LINE__;
    s=(graph_lifetime_t){.fail=2};
    if(rg_execute_resources(&g,&s,life_acquire,life_release)!=-19 ||
       s.live || s.acquired!=2 || s.released!=2) return __LINE__;
    return 0;
}

static int render_graph_test(void) {
    render_graph_t g;
    rg_init(&g,0);
    if(rg_add(&g,"producer",0,1,graph_run)!=0 ||
       rg_add(&g,"read 1",1,0,graph_run)!=1 ||
       rg_add(&g,"read 2",1,0,graph_run)!=2 ||
       rg_add(&g,"overwrite",0,1,graph_run)!=3 ||
       rg_add(&g,"consume",1,2,graph_run)!=4 ||
       rg_compile(&g) || g.dependencies[1]!=1 ||
       g.dependencies[3]!=(1u|2u|4u) || g.dependencies[4]!=8u) return __LINE__;
    int count=0; graph_runs=0;
    if(rg_execute(&g,&count) || count!=5 || graph_runs!=5) return __LINE__;
    if(rg_depend(&g,0,4) || rg_compile(&g)!=RG_CYCLE || g.compiled ||
       rg_execute(&g,&count)!=RG_INVALID) return __LINE__;
    rg_init(&g,0);
    if(rg_add(&g,"uninitialized",1,2,graph_run)<0 ||
       rg_compile(&g)!=RG_UNINITIALIZED) return __LINE__;
    rg_init(&g,1);
    if(rg_add(&g,"imported",1,2,graph_run)<0 ||
       rg_add(&g,"failure",2,4,graph_fail)<0 ||
       rg_add(&g,"not executed",4,8,graph_run)<0 ||
       rg_compile(&g)) return __LINE__;
    count=0;
    if(rg_execute(&g,&count)!=-17 || count!=1) return __LINE__;
    rg_init(&g,0);
    if(rg_add(&g,"first",0,1,graph_run)<0 ||
       rg_add(&g,"second",0,2,graph_run)<0 ||
       rg_depend(&g,0,1) || rg_compile(&g) || g.order[0]!=1 ||
       g.order[1]!=0) return __LINE__;
    return 0;
}

static int snapshot_payload(void) {
    add(0,GUI_ROLE_WINDOW,10,10,8,8,pixels[0]);
    window_t *w=&desk.win[0];
    const scene_node_t *nodes;
    render_image_t image;
    if(scene_update(&nodes)!=1 || scene_image(&nodes[0],&image) ||
       image.host_data!=pixels[0] || image.slot!=0 || !nodes[0].image ||
       !nodes[0].node_id || !nodes[0].decoration.enabled) return __LINE__;
    sg_id id=nodes[0].node_id;
    uint32_t spans=nodes[0].count;
    w->buf[1]=(buffer_t){pixels[1],8,8}; w->front=1;
    w->filter=GUI_FILTER_LINEAR;
    if(scene_update(&nodes)!=1 || scene_image(&nodes[0],&image) ||
       image.host_data!=pixels[1] || image.slot!=1 ||
       nodes[0].node_id!=id || nodes[0].count!=spans ||
       nodes[0].filter!=GUI_FILTER_LINEAR) return __LINE__;
    window_storage_close();
    return 0;
}

static int graph_topology(void) {
    scene_graph_t g; sg_init(&g);
    sg_id root=sg_create(&g,SG_GROUP,0), group=sg_create(&g,SG_GROUP,1);
    sg_id a=sg_create(&g,SG_SURFACE,1000), b=sg_create(&g,SG_SURFACE,2000);
    if(!root || !group || !a || !b || sg_link(&g,group,root,0) ||
       sg_link(&g,a,group,0) || sg_link(&g,b,group,a) ||
       sg_get(&g,group)->first!=b || sg_get(&g,b)->next!=a ||
       sg_get(&g,a)->prev!=b || sg_link(&g,root,a,0)!=-1 ||
       sg_destroy(&g,group)!=-1) return __LINE__;
    if(sg_link(&g,a,root,0) || sg_get(&g,group)->last!=b ||
       sg_enable(&g,group,0) || sg_get(&g,group)->enabled ||
       sg_destroy(&g,b) || sg_get(&g,b)) return __LINE__;
    sg_id replacement=sg_create(&g,SG_SURFACE,3000);
    if(!replacement || replacement==b || sg_get(&g,b) ||
       sg_link(&g,replacement,group,0) || sg_unlink(&g,group) ||
       sg_get(&g,group)->parent || sg_get(&g,replacement)->parent!=group)
        return __LINE__;
    if(sg_destroy(&g,replacement) || sg_destroy(&g,group) ||
       sg_destroy(&g,a) || sg_destroy(&g,root) || g.count) return __LINE__;
    return 0;
}

static int tree_order(void) {
    /* Insertion order interleaves roots and descendants. Paint order must
     * keep the entire subtree between its root and the next root. */
    add(0, GUI_ROLE_WINDOW, 10, 10, 20, 20, pixels[0]);
    add(1, GUI_ROLE_WINDOW, 15, 15, 20, 20, pixels[1]);
    add(2, GUI_ROLE_SUBSURFACE, 2, 2, 15, 15, pixels[2]);
    desk.win[2].parent = 0; scene_window_attach(2);
    add(3, GUI_ROLE_SUBSURFACE, 5, 5, 10, 10, pixels[3]);
    desk.win[3].parent = 2; scene_window_attach(3);
    add(4, GUI_ROLE_SUBSURFACE, 18, 18, 10, 10, pixels[4]);
    desk.win[4].parent = 0; scene_window_attach(4);
    scene_node_t nodes[MAX_SCENE_NODES];
    int count = scene_collect(nodes);
    if(count != 5 || nodes[0].index != 0 || nodes[1].index != 2 ||
       nodes[2].index != 3 || nodes[3].index != 4 || nodes[4].index != 1 ||
       nodes[3].w != 2 || nodes[3].h != 2 ||
       nodes[2].origin_x != 17 || nodes[2].origin_y != 17) return __LINE__;
    window_order_remove(0); window_order_append(0);
    if(scene_collect(nodes)!=5 || nodes[0].index!=1 || nodes[1].index!=0 ||
       nodes[2].index!=2 || nodes[3].index!=3 || nodes[4].index!=4) return __LINE__;
    window_order_place(0,0);
    desk.win[2].minimized = 1;
    if(scene_collect(nodes) != 3 || nodes[1].index != 4) return __LINE__;
    window_storage_close();
    return 0;
}

static int surface_storage(void) {
    if(desk.capacity != INITIAL_WINDOWS) return __LINE__;
    for(int i = 0; i < MAX_WINDOWS; i++) {
        int slot = window_alloc();
        if(slot != i) return __LINE__;
        desk.win[i].used = 1;
        desk.win[i].id = window_next_id();
        desk.win[i].parent = i - 1;
        window_order_append(i);
    }
    if(window_alloc() != -1 || desk.capacity != MAX_WINDOWS ||
       window_find(1) != 0 || window_find(MAX_WINDOWS) != MAX_WINDOWS-1 ||
       desk.win[MAX_WINDOWS-1].parent != MAX_WINDOWS-2 ||
       desk.order[MAX_WINDOWS-1] != MAX_WINDOWS-1) return __LINE__;
    desk.next_id = UINT32_MAX;
    if(window_next_id() != UINT32_MAX || window_next_id() != MAX_WINDOWS+1) return __LINE__;
    desk.win[17].used = 0;
    window_order_remove(17);
    if(window_alloc() != 17) return __LINE__;
    window_storage_close();
    if(desk.capacity != INITIAL_WINDOWS || desk.count || desk.win[0].used ||
       desk.focus != -1 || desk.next_id != 1) return __LINE__;
    return 0;
}

static int client_storage(void) {
    client_t *shell = client_slot_acquire(1);
    if(shell != &clients[0] || client_capacity()!=INITIAL_CLIENTS) return __LINE__;
    shell->active = 1;
    if(client_slot_acquire(1)) return __LINE__;
    client_t *first = NULL;
    for(int i=1; i<MAX_CLIENTS; i++) {
        client_t *c = client_slot_acquire(0);
        if(!c || c!=client_at(i)) return __LINE__;
        c->active=1;
        c->windows=i;
        if(i==1) first=c;
    }
    if(client_capacity()!=MAX_CLIENTS || client_slot_acquire(0) ||
       client_at(MAX_CLIENTS) || client_at(-1) ||
       first!=client_at(1) || first->windows!=1 ||
       client_at(MAX_CLIENTS-1)->windows!=MAX_CLIENTS-1) return __LINE__;
    client_at(20)->active=0;
    if(client_slot_acquire(0)!=client_at(20)) return __LINE__;
    client_storage_close();
    if(client_capacity()!=INITIAL_CLIENTS || clients[0].active || client_at(20))
        return __LINE__;
    return 0;
}

int main(void) {
    int resources=render_resource_test();
    if(resources) { fprintf(stderr,"render resources failed at line %d\n",resources); return 1; }
    int lifetime=graph_lifetimes();
    if(lifetime) { fprintf(stderr,"graph lifetime failed at line %d\n",lifetime); return 1; }
    int passes=render_graph_test();
    if(passes) { fprintf(stderr,"render graph failed at line %d\n",passes); return 1; }
    int payload=snapshot_payload();
    if(payload) { fprintf(stderr,"snapshot payload failed at line %d\n",payload); return 1; }
    int graph=graph_topology();
    if(graph) { fprintf(stderr,"graph topology failed at line %d\n",graph); return 1; }
    int storage_clients=client_storage();
    if(storage_clients) { fprintf(stderr,"client storage failed at line %d\n",storage_clients); return 1; }
    int storage = surface_storage();
    if(storage) { fprintf(stderr,"surface storage failed at line %d\n",storage); return 1; }
    int budget = buffer_budget();
    if(budget) { fprintf(stderr,"buffer budget failed at line %d\n",budget); return 1; }
    int topology = tree_order();
    if(topology) { fprintf(stderr,"scene tree failed at line %d\n",topology); return 1; }
    int device=device_boundary();
    if(device) { fprintf(stderr,"device boundary failed at line %d\n",device); return 1; }
    int out = output_lifecycle();
    if(out) { fprintf(stderr,"output lifecycle failed at line %d\n",out); return 1; }
    int pace = pacing();
    if(pace) { fprintf(stderr,"pacing failed at line %d\n",pace); return 1; }
    screen.fb = (fb_info_t){.width=W, .height=H, .pitch=W*4, .bytes_per_pixel=4,
                            .red_pos=16, .green_pos=8, .red_size=8, .green_size=8, .blue_size=8};
    screen.fast32 = 1;
    screen.front = (uint8_t *)front;
    screen.back = (uint8_t *)back;
    render_title_canvas(title);
    desk.work = (gui_rect_t){0, 0, W, H - 20};
    for(int i = 0; i < W*H; i++) bg[i] = i + 100;
    for(int n = 0; n < WINDOWS; n++)
        for(int i = 0; i < W*H; i++) pixels[n][i] = 0x654321 + n * 0x10101;
    /* Even when created last, the desktop belongs below every window. */
    add(0, GUI_ROLE_WINDOW, 45, 60, 120, 80, pixels[0]);
    add(1, GUI_ROLE_WINDOW, 90, 50, 120, 80, pixels[1]);
    add(2, GUI_ROLE_DESKTOP, 0, 0, W, H, bg);
    input.x = input.y = 10;
    for(options.scene = 0; options.scene <= 1; options.scene++) {
        int line = fixed_scene();
        if(line) { fprintf(stderr,"fixed_scene failed at line %d\n",line); return 1; }
    }
    options.scene = 1;
    int visual_decor=decoration_visual();
    if(visual_decor) { fprintf(stderr,"decoration visual failed at line %d\n",visual_decor); return 1; }
    int resize=edge_resize();
    if(resize) { fprintf(stderr,"edge resize failed at line %d\n",resize); return 1; }
    int tile = tiling();
    if(tile) { fprintf(stderr,"tiling failed at line %d\n",tile); return 1; }
    int configure = configure_serials();
    if(configure) { fprintf(stderr,"configure serials failed at line %d\n",configure); return 1; }
    int release = buffer_release_events();
    if(release) { fprintf(stderr,"buffer release failed at line %d\n",release); return 1; }
    int region = surface_regions();
    if(region) { fprintf(stderr,"surface regions failed at line %d\n",region); return 1; }
    int viewport=viewport_scene();
    if(viewport) { fprintf(stderr,"viewport failed at line %d\n",viewport); return 1; }
    int linear=linear_scene();
    if(linear) { fprintf(stderr,"linear sampling failed at line %d\n",linear); return 1; }
    int affine=affine_scene();
    if(affine) { fprintf(stderr,"affine failed at line %d\n",affine); return 1; }
    int animation=animation_scene();
    if(animation) { fprintf(stderr,"animation failed at line %d\n",animation); return 1; }
    int offscreen=offscreen_capture();
    if(offscreen) { fprintf(stderr,"offscreen capture failed at line %d\n",offscreen); return 1; }
    int solid=independent_solid();
    if(solid) { fprintf(stderr,"independent solid failed at line %d\n",solid); return 1; }
    int visual = visual_scene();
    if(visual) { fprintf(stderr,"visual_scene failed at line %d\n",visual); return 1; }
    /* A title bar can't be put where nobody could reach it */
    desk.win[0].y = H;
    desk.win[0].x = W + 50;
    policy_keep_reachable(&desk.win[0]);
    if(desk.win[0].y > H - 20 || desk.win[0].x > W - 48) return __LINE__;
    for(int i = 3; i < WINDOWS; i++)
        add(i, i == 3 ? GUI_ROLE_POPUP : GUI_ROLE_WINDOW, 30 * i, 20 * i, 60 + 20 * i, 50, pixels[i]);
    desk.win[3].parent = 0; scene_window_attach(3);
    damage_all();
    render_compose();
    int step = random_steps(3000);
    if(step) fprintf(stderr,"random_steps failed at step %d\n",step);
    return step != 0;
}
