/* Exercise the real compositor against an in-memory XRGB framebuffer. */
#define main compositor_main
#include "../system/services/compositor/compositor.c"
#undef main

int gui_system_font_available(void) { return 0; }
int gui_system_font_draw(gui_canvas_t *c, int x, int y, const char *s, uint32_t rgb, uint32_t size) {
    (void)c; (void)x; (void)y; (void)s; (void)rgb; (void)size;
    return -1;
}

enum { W = 400, H = 200 };
static uint32_t front[W*H], scratch[W*H], bg[W*H], saved[W*H], surface[120*80];

static int matches_full(void) {
    const gui_rect_t *regions;
    int count = compositor_damage_regions(&regions);
    uint64_t pixels = 0;
    for(int i = 0; i < count; i++) pixels += (uint64_t)regions[i].w * regions[i].h;
    if(compositor_damage_requires_full() || count <= 0 || pixels >= W*H) return 0;
    compositor_render_compose();
    memcpy(saved, front, sizeof(saved));
    renderer_optimized = 0;
    compositor_render_compose();
    renderer_optimized = 1;
    return !memcmp(saved, front, sizeof(saved));
}

int main(void) {
    fb = (fb_info_t){.width=W, .height=H, .pitch=W*4, .bytes_per_pixel=4,
                     .red_pos=16, .green_pos=8, .red_size=8, .green_size=8, .blue_size=8};
    fast32 = 1;
    screen = (uint8_t *)front;
    back = (uint8_t *)scratch;
    for(int i=0; i<W*H; i++) bg[i] = i + 100;
    for(int i=0; i<120*80; i++) surface[i] = 0x654321;
    if(clamp_coordinate(INT32_MIN, -GUI_MAX_W, W) != -GUI_MAX_W ||
       clamp_coordinate(INT32_MAX, -GUI_MAX_W, W) != W) return __LINE__;
    wins[0].used = 1;
    wins[0].frame_wanted = 1;
    if(frame_notifications_pending()) return __LINE__;
    complete_frame_notifications();
    if(!frame_notifications_pending() || wins[0].frame_wanted) return __LINE__;
    wins[0] = (window_t){0};
    nwin = 3;
    order[1] = 1;
    order[2] = 2;
    /* Even when created last, the desktop belongs below every window. */
    wins[2] = (window_t){.used=1, .role=GUI_ROLE_DESKTOP, .w=W, .h=H, .buf=bg};
    wins[0] = (window_t){.used=1, .role=GUI_ROLE_WINDOW, .x=45, .y=70,
                         .w=120, .h=80, .buf=surface, .title="Test"};
    wins[1] = wins[0];
    for(int scene=0; scene<=1; scene++) {
        scenegraph_enabled = scene;
        wins[1].x = 90;
        wins[1].y = 50;
        cx = 10; cy = 10;
        mark_full_dirty();
        compositor_render_compose();
        int hit_part;
        if(window_at(380, 90, &hit_part) != 2 || hit_part != AT_CONTENT ||
           window_at(110, 90, &hit_part) != 1 || hit_part != AT_CONTENT ||
           front[90*W+380] != bg[90*W+380] ||
           front[90*W+110] != surface[0]) return __LINE__;
        mark_pointer_damage(cx, cy);
        cx = 370; cy = 170;
        mark_pointer_damage(cx, cy);
        if(!matches_full()) return __LINE__;
        mark_damage_rect(&wins[1]);
        wins[1].x = 268;
        mark_damage_rect(&wins[1]);
        if(!matches_full()) return __LINE__;
        sizing = 1;
        size_w = 90;
        size_h = 100;
        damage_resize_outline();
        if(!matches_full()) return __LINE__;
        damage_resize_outline();
        sizing = -1;
        if(!matches_full()) return __LINE__;
        mark_damage_rect(&wins[1]);
        wins[1].x = -20;
        wins[1].y = 12;
        mark_damage_rect(&wins[1]);
        if(!matches_full()) return __LINE__;

        wins[1].fullscreen = 1;
        if(shown(&wins[2]) || window_at(380, 90, &hit_part) != -1) return __LINE__;
        wins[1].fullscreen = 0;
        wins[2].used = 0;
        mark_full_dirty();
        compositor_render_compose();
        if(front[90*W+380] != 0) return __LINE__;
        wins[2].used = 1;
    }
    return 0;
}
