#include <lib/gui_draw.h>
#include <lib/string.h>
#include <lib/font8x8.h>
#include <lib/gui.h>

static gui_rect_t intersect(gui_rect_t a, gui_rect_t b) {
    int64_t x0 = a.x > b.x ? a.x : b.x;
    int64_t y0 = a.y > b.y ? a.y : b.y;
    int64_t x1 = (int64_t)a.x + a.w;
    int64_t y1 = (int64_t)a.y + a.h;
    int64_t bx1 = (int64_t)b.x + b.w;
    int64_t by1 = (int64_t)b.y + b.h;
    if(bx1 < x1) x1 = bx1;
    if(by1 < y1) y1 = by1;
    if(x1 <= x0 || y1 <= y0) return (gui_rect_t){0, 0, 0, 0};
    return (gui_rect_t){(int)x0, (int)y0, (int)(x1-x0), (int)(y1-y0)};
}

int gui_canvas_init(gui_canvas_t *c, uint32_t *pixels, int width, int height, int stride) {
    if(!c || !pixels || width <= 0 || height <= 0 || stride < width) return -1;
    c->pixels = pixels;
    c->width = width;
    c->height = height;
    c->stride = stride;
    gui_canvas_clip_reset(c);
    return 0;
}

gui_canvas_t *gui_canvas_from_window(gui_window_t *win) { return win ? &win->canvas : NULL; }

void gui_canvas_clip_reset(gui_canvas_t *c) {
    if(!c) return;
    c->clip_stack[0] = (gui_rect_t){0, 0, c->width, c->height};
    c->clip_depth = 1;
}

int gui_canvas_clip_push(gui_canvas_t *c, int x, int y, int w, int h) {
    if(!c || c->clip_depth < 1 || c->clip_depth >= GUI_CLIP_MAX || w < 0 || h < 0) return -1;
    c->clip_stack[c->clip_depth] = intersect(c->clip_stack[c->clip_depth - 1], (gui_rect_t){x,y,w,h});
    c->clip_depth++;
    return 0;
}

int gui_canvas_clip_pop(gui_canvas_t *c) {
    if(!c || c->clip_depth <= 1) return -1;
    c->clip_depth--;
    return 0;
}

void gui_canvas_pixel(gui_canvas_t *c, int x, int y, uint32_t color) {
    if(!c || !c->pixels || c->clip_depth < 1 || x < 0 || y < 0 || x >= c->width || y >= c->height) return;
    gui_rect_t r = c->clip_stack[c->clip_depth - 1];
    if(x < r.x || y < r.y || (int64_t)x >= (int64_t)r.x+r.w || (int64_t)y >= (int64_t)r.y+r.h) return;
    c->pixels[(size_t)y*c->stride+x] = color;
}

void gui_canvas_fill(gui_canvas_t *c, int x, int y, int w, int h, uint32_t color) {
    if(!c || !c->pixels || c->clip_depth < 1 || w <= 0 || h <= 0) return;
    gui_rect_t r = intersect((gui_rect_t){x,y,w,h}, (gui_rect_t){0,0,c->width,c->height});
    r = intersect(r, c->clip_stack[c->clip_depth-1]);
    for(int j = 0; j < r.h; j++) {
        uint32_t *p = c->pixels + (size_t)(r.y+j)*c->stride+r.x;
        for(int i = 0; i < r.w; i++) p[i] = color;
    }
}

void gui_canvas_rect(gui_canvas_t *c, int x, int y, int w, int h, uint32_t color) {
    if(w <= 0 || h <= 0) return;
    gui_canvas_fill(c,x,y,w,1,color);
    if(h > 1) gui_canvas_fill(c,x,(int)((int64_t)y+h-1),w,1,color);
    if(h > 2) {
        gui_canvas_fill(c,x,y+1,1,h-2,color);
        if(w > 1) gui_canvas_fill(c,(int)((int64_t)x+w-1),y+1,1,h-2,color);
    }
}

/* Clip in 64-bit arithmetic before rasterization to bound iteration count. */
void gui_canvas_line(gui_canvas_t *c, int x0, int y0, int x1, int y1, uint32_t color) {
    if(!c || !c->pixels || c->clip_depth < 1) return;
    gui_rect_t r = intersect(c->clip_stack[c->clip_depth-1], (gui_rect_t){0,0,c->width,c->height});
    if(!r.w || !r.h) return;
    int64_t ax=x0, ay=y0, bx=x1, by=y1;
    int64_t xmin=r.x, ymin=r.y, xmax=(int64_t)r.x+r.w-1, ymax=(int64_t)r.y+r.h-1;
    for(int n=0; n<8; n++) {
        int ca=(ax<xmin?1:0)|(ax>xmax?2:0)|(ay<ymin?4:0)|(ay>ymax?8:0);
        int cb=(bx<xmin?1:0)|(bx>xmax?2:0)|(by<ymin?4:0)|(by>ymax?8:0);
        if(!(ca|cb)) break;
        if(ca&cb) return;
        int out=ca?ca:cb;
        int64_t nx=0,ny=0;
        if(out&4) { if(by==ay) return; ny=ymin; nx=ax+(bx-ax)*(ymin-ay)/(by-ay); }
        else if(out&8) { if(by==ay) return; ny=ymax; nx=ax+(bx-ax)*(ymax-ay)/(by-ay); }
        else if(out&2) { if(bx==ax) return; nx=xmax; ny=ay+(by-ay)*(xmax-ax)/(bx-ax); }
        else { if(bx==ax) return; nx=xmin; ny=ay+(by-ay)*(xmin-ax)/(bx-ax); }
        if(ca) { ax=nx; ay=ny; } else { bx=nx; by=ny; }
    }
    int64_t dx=bx>ax?bx-ax:ax-bx, dy=by>ay?by-ay:ay-by;
    int64_t sx=ax<bx?1:-1, sy=ay<by?1:-1, err=dx-dy;
    for(;;) {
        gui_canvas_pixel(c,(int)ax,(int)ay,color);
        if(ax==bx && ay==by) break;
        int64_t e2=2*err;
        if(e2>-dy) { err-=dy; ax+=sx; }
        if(e2<dx) { err+=dx; ay+=sy; }
    }
}

void gui_canvas_blit(gui_canvas_t *dst, int dx, int dy,
                     const gui_canvas_t *src, int sx, int sy, int w, int h) {
    if(!dst || !src || !dst->pixels || !src->pixels || dst->clip_depth < 1 || w <= 0 || h <= 0) return;
    gui_rect_t r = intersect((gui_rect_t){dx,dy,w,h},(gui_rect_t){0,0,dst->width,dst->height});
    r = intersect(r,dst->clip_stack[dst->clip_depth-1]);
    /* Translate source bounds to destination coordinates without overflowing int. */
    int64_t tx=(int64_t)dx-sx, ty=(int64_t)dy-sy;
    int64_t left=tx, top=ty, right=tx+src->width, bottom=ty+src->height;
    int64_t x0=r.x>left?r.x:left, y0=r.y>top?r.y:top;
    int64_t x1=(int64_t)r.x+r.w<right?(int64_t)r.x+r.w:right;
    int64_t y1=(int64_t)r.y+r.h<bottom?(int64_t)r.y+r.h:bottom;
    if(x1<=x0 || y1<=y0) return;
    /* memmove rows handles horizontal overlap; reverse rows for downward overlap. */
    int reverse=dst->pixels==src->pixels && dst->stride==src->stride && y0>y0-ty;
    for(int j=0; j<y1-y0; j++) {
        int64_t row=reverse?y1-1-j:y0+j;
        uint32_t *d=dst->pixels+(size_t)row*dst->stride+(size_t)x0;
        const uint32_t *s=src->pixels+(size_t)(row-ty)*src->stride+(size_t)(x0-tx);
        memmove(d,s,(size_t)(x1-x0)*sizeof(uint32_t));
    }
}


int gui_canvas_text(gui_canvas_t *c, int x, int y, const char *str, uint32_t color, int scale) {
    if(!c || !str) return x;
    if(scale < 1) scale = 1;
    for(; *str; str++, x += 8 * scale) {
        const unsigned char *glyph = font8x8[(unsigned char)*str & 0x7F];
        for(int row = 0; row < 8; row++) for(int col = 0; col < 8; col++)
            if(glyph[row] & (0x80 >> col)) gui_canvas_fill(c,x+col*scale,y+row*scale,scale,scale,color);
    }
    return x;
}
