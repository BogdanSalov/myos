#include <lib/gui_draw.h>
#define CHECK(x) do { if(!(x)) return __LINE__; } while(0)
static uint32_t pixels[80];
int main(void) {
    gui_canvas_t c;
    CHECK(gui_canvas_init(&c,pixels,8,8,10)==0);
    CHECK(gui_canvas_init(&c,pixels,8,8,7)==-1);
    CHECK(gui_canvas_init(&c,pixels,8,8,10)==0);
    gui_canvas_pixel(&c,7,7,9);
    CHECK(pixels[77]==9 && pixels[78]==0);
    CHECK(gui_canvas_clip_push(&c,2,2,3,3)==0);
    gui_canvas_fill(&c,0,0,8,8,1);
    CHECK(pixels[22]==1 && pixels[44]==1 && pixels[11]==0);
    CHECK(gui_canvas_clip_pop(&c)==0);
    gui_canvas_rect(&c,0,0,3,3,2);
    CHECK(pixels[0]==2 && pixels[2]==2 && pixels[20]==2);
    gui_canvas_line(&c,0,7,7,0,3);
    CHECK(pixels[70]==3 && pixels[7]==3);
    return 0;
}
