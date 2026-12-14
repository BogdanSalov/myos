/* Host-side runtime tests for the actual lib/gui.c clipping functions.
 * Link with -ffunction-sections -Wl,--gc-sections to omit compositor I/O.
 */
#include <lib/gui.h>
#include <lib/gui_draw.h>

#define CHECK(expr) do { if(!(expr)) return __LINE__; } while(0)

static uint32_t pixels[8 * 8];

static void clear_pixels(void) {
    for(int i = 0; i < 64; i++) pixels[i] = 0;
}

int main(void) {
    gui_window_t win = {0};
    CHECK(gui_canvas_init(&win.canvas, pixels, 8, 8, 8) == 0);
    gui_clip_reset(&win);
    CHECK(win.canvas.clip_depth == 1);
    CHECK(win.canvas.clip_stack[0].w == 8 && win.canvas.clip_stack[0].h == 8);

    /* Pixels outside the framebuffer must not modify the buffer. */
    clear_pixels();
    gui_pixel(&win, -1, 0, 1);
    gui_pixel(&win, 8, 0, 1);
    gui_pixel(&win, 0, 8, 1);
    for(int i = 0; i < 64; i++) CHECK(pixels[i] == 0);
    gui_pixel(&win, 7, 7, 0x123456);
    CHECK(pixels[63] == 0x123456);

    /* Nested clips are intersections, and pop restores the parent. */
    clear_pixels();
    CHECK(gui_clip_push(&win, 1, 1, 6, 6) == 0);
    CHECK(gui_clip_push(&win, 3, 2, 8, 3) == 0);
    gui_fill(&win, 0, 0, 8, 8, 7);
    for(int y = 0; y < 8; y++)
        for(int x = 0; x < 8; x++)
            CHECK(pixels[y * 8 + x] == ((x >= 3 && x < 7 && y >= 2 && y < 5) ? 7u : 0u));
    CHECK(gui_clip_pop(&win) == 0);
    gui_pixel(&win, 1, 1, 9);
    CHECK(pixels[9] == 9);
    CHECK(gui_clip_pop(&win) == 0);
    CHECK(gui_clip_pop(&win) == -1);

    /* Empty intersections suppress all drawing, even nested pushes. */
    clear_pixels();
    CHECK(gui_clip_push(&win, 20, 20, 2, 2) == 0);
    gui_fill(&win, 0, 0, 8, 8, 1);
    gui_pixel(&win, 0, 0, 1);
    CHECK(gui_clip_push(&win, 0, 0, 8, 8) == 0);
    gui_fill(&win, 0, 0, 8, 8, 1);
    for(int i = 0; i < 64; i++) CHECK(pixels[i] == 0);
    CHECK(gui_clip_pop(&win) == 0);
    CHECK(gui_clip_pop(&win) == 0);

    /* Legacy wrappers and canvas API share one live clip stack. */
    gui_clip_reset(&win);
    CHECK(gui_canvas_from_window(&win) == &win.canvas);
    CHECK(gui_clip_push(&win,1,1,6,6)==0);
    CHECK(gui_canvas_clip_push(&win.canvas,2,2,2,2)==0);
    clear_pixels();
    gui_pixel(&win,1,1,3);
    gui_canvas_pixel(&win.canvas,2,2,4);
    CHECK(pixels[9]==0 && pixels[18]==4);
    CHECK(gui_clip_pop(&win)==0);
    gui_canvas_pixel(&win.canvas,1,1,5);
    CHECK(pixels[9]==5);
    CHECK(gui_canvas_clip_pop(&win.canvas)==0);

    /* Clip stack capacity and failed push must preserve the state. */
    for(int i = 1; i < GUI_CLIP_MAX; i++)
        CHECK(gui_clip_push(&win, 0, 0, 8, 8) == 0);
    CHECK(win.canvas.clip_depth == GUI_CLIP_MAX);
    CHECK(gui_clip_push(&win, 0, 0, 8, 8) == -1);
    CHECK(win.canvas.clip_depth == GUI_CLIP_MAX);
    CHECK(gui_clip_push(&win, 0, 0, -1, 8) == -1);
    CHECK(win.canvas.clip_depth == GUI_CLIP_MAX);
    gui_clip_reset(&win);
    CHECK(win.canvas.clip_depth == 1);

    /* Fill clipping at negative and oversized coordinates. */
    clear_pixels();
    gui_fill(&win, -3, -3, 5, 5, 4);
    CHECK(pixels[0] == 4 && pixels[1] == 4 && pixels[8] == 4 && pixels[9] == 4);
    CHECK(pixels[10] == 0);
    gui_fill(&win, 100, 100, 4, 4, 5);
    CHECK(pixels[63] == 0);
    return 0;
}
