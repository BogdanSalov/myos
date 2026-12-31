#include <gui_renderer.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stdint.h>

struct gui_frame_image {
    struct gui_frame_image *next;
    uint8_t pixels[];
};
static void release_images(gui_renderer_t *r) {
    while(r->frame_images) {
        struct gui_frame_image *p=r->frame_images;
        r->frame_images=p->next;
        free(p);
    }
}

void gui_renderer_init(gui_renderer_t *renderer, const gui_renderer_ops_t *ops, void *target) {
    *renderer = (gui_renderer_t){.ops = ops, .target = target};
}

void gui_renderer_destroy(gui_renderer_t *renderer) {
    release_images(renderer);
    free(renderer->commands);
    free(renderer->strings);
    *renderer = (gui_renderer_t){0};
}

int gui_renderer_begin(gui_renderer_t *renderer, gui_rect_t damage) {
    if(!renderer->ops || !renderer->ops->submit || renderer->drawing ||
       damage.w <= 0 || damage.h <= 0) return -1;
    release_images(renderer);
    renderer->clip = renderer->damage = damage;
    renderer->count = renderer->strings_size = 0;
    renderer->failed = 0;renderer->alpha=255;
    renderer->drawing = 1;
    return 0;
}

int gui_renderer_end(gui_renderer_t *renderer) {
    if(!renderer->drawing) return -1;
    renderer->drawing = 0;
    if(renderer->failed) {
        release_images(renderer);
        errno = ENOMEM;
        return -1;
    }
    gui_draw_frame_t frame = {
        .damage = renderer->damage, .commands = renderer->commands,
        .count = renderer->count, .strings = renderer->strings,
        .strings_size = renderer->strings_size,
    };
    int result=renderer->ops->submit(renderer->target, &frame);
    release_images(renderer);
    return result;
}

gui_rect_t gui_render_intersect(gui_rect_t a, gui_rect_t b) {
    int x = a.x > b.x ? a.x : b.x, y = a.y > b.y ? a.y : b.y;
    int64_t right = (int64_t)a.x + a.w, bottom = (int64_t)a.y + a.h;
    int64_t br = (int64_t)b.x + b.w, bb = (int64_t)b.y + b.h;
    if(right > br) right = br;
    if(bottom > bb) bottom = bb;
    if(right <= x || bottom <= y) return (gui_rect_t){0};
    return (gui_rect_t){x, y, right - x, bottom - y};
}

static void *reserve(void *buffer, size_t *capacity, size_t need, size_t element) {
    if(need <= *capacity) return buffer;
    if(need > SIZE_MAX / element) return NULL;
    size_t next = *capacity;
    if(next <= SIZE_MAX / element / 2) next *= 2;
    if(next < need) next = need;
    if(next < 16 && 16 <= SIZE_MAX / element) next = 16;
    void *result = realloc(buffer, next * element);
    if(result) *capacity = next;
    return result;
}

static gui_draw_command_t *record(gui_renderer_t *renderer, gui_draw_kind_t kind,
                                  gui_rect_t bounds, uint32_t color, int scale,
                                  const char *text) {
    if(!renderer->drawing || renderer->failed) return NULL;
    gui_rect_t clip = gui_render_intersect(renderer->damage, renderer->clip);
    if(gui_render_intersect(clip, bounds).w == 0) return NULL;

    gui_draw_command_t *commands = reserve(renderer->commands, &renderer->capacity,
                                          renderer->count + 1, sizeof(*commands));
    if(!commands) goto out_of_memory;
    renderer->commands = commands;

    size_t offset = renderer->strings_size;
    if(text) {
        size_t len = strlen(text) + 1;
        if(len > SIZE_MAX - offset) goto out_of_memory;
        char *strings = reserve(renderer->strings, &renderer->strings_capacity, offset + len, 1);
        if(!strings) goto out_of_memory;
        renderer->strings = strings;
        memcpy(strings + offset, text, len);
        renderer->strings_size += len;
    }

    renderer->commands[renderer->count++] = (gui_draw_command_t){
        .kind = kind, .clip = clip, .bounds = bounds, .color = color,
        .scale = scale, .text_offset = offset,.alpha=renderer->alpha,
    };
    return &renderer->commands[renderer->count - 1];

out_of_memory:
    renderer->failed = 1;
    return NULL;
}

void gui_render_alpha(gui_renderer_t *r,unsigned a){r->alpha=a>255?255:a;}
void gui_render_layer_begin(gui_renderer_t *r,unsigned a,const double m[6]){
    gui_rect_t clip=r->clip;r->clip=r->damage;
    gui_draw_command_t *cmd=record(r,GUI_DRAW_LAYER_BEGIN,r->damage,0,0,NULL);
    if(cmd){cmd->alpha=a>255?255:a;cmd->clip=clip;if(m)memcpy(cmd->matrix,m,sizeof(cmd->matrix));else{cmd->matrix[0]=1;cmd->matrix[3]=1;}}
    r->clip=clip;
}
void gui_render_layer_end(gui_renderer_t *r){
    gui_rect_t clip=r->clip;r->clip=r->damage;record(r,GUI_DRAW_LAYER_END,r->damage,0,0,NULL);r->clip=clip;
}
void gui_render_fill(gui_renderer_t *renderer, gui_rect_t rect, uint32_t color) {
    record(renderer, GUI_DRAW_FILL, rect, color, 0, NULL);
}

void gui_render_outline(gui_renderer_t *renderer, gui_rect_t rect, uint32_t color) {
    record(renderer, GUI_DRAW_OUTLINE, rect, color, 0, NULL);
}

static void record_text(gui_renderer_t *renderer, gui_draw_kind_t kind, int x, int y,
                        int width, const char *text, uint32_t color, int scale) {
    if(!text || !*text || width <= 0) return;
    if(scale < 1) scale = 1;
    if(scale > 256) scale = 256;
    /* 12 px per scale unit plus room for descenders (see gui_text.c). */
    record(renderer, kind, (gui_rect_t){x, y, width, scale * 16}, color, scale, text);
}

void gui_render_text_clipped(gui_renderer_t *renderer, int x, int y, int width,
                             const char *text, uint32_t color, int scale) {
    record_text(renderer, GUI_DRAW_TEXT, x, y, width, text, color, scale);
}

void gui_render_text(gui_renderer_t *renderer, int x, int y, int width,
                     const char *text, uint32_t color, int scale) {
    record_text(renderer, GUI_DRAW_TEXT_ELLIPSIZED, x, y, width, text, color, scale);
}

void gui_render_text_shaped(gui_renderer_t *r,int x,int y,int width,
                            const char *text,uint32_t color,int scale) {
    record_text(r,GUI_DRAW_TEXT_SHAPED,x,y,width,text,color,scale);
}

void gui_render_text_face_spaced(gui_renderer_t *r,int x,int y,int width,int height,const char *text,uint32_t color,struct gui_font *font,unsigned px,int letter,int word){
    if(!font||!text||!*text||width<=0||height<=0||!px||px>256)return;
    gui_draw_command_t *cmd=record(r,GUI_DRAW_TEXT_FACE,(gui_rect_t){x,y,width,height},color,(int)px,text);
    if(cmd){cmd->font=font;cmd->letter_spacing=letter;cmd->word_spacing=word;}
}
void gui_render_text_face(gui_renderer_t *r,int x,int y,int width,int height,const char *text,uint32_t color,struct gui_font *font,unsigned px){gui_render_text_face_spaced(r,x,y,width,height,text,color,font,px,0,0);}
static void record_image(gui_renderer_t *renderer, gui_draw_kind_t kind, gui_rect_t dst,
                         const uint8_t *rgba, const uint32_t *pixels, uint32_t stride,
                         gui_rect_t source) {
    if((!rgba && !pixels) || source.w <= 0 || source.h <= 0 || source.x < 0 || source.y < 0 ||
       (uint64_t)source.x + source.w > stride) return;
    gui_draw_command_t *cmd = record(renderer, kind, dst, 0, 0, NULL);
    if(!cmd) return;
    cmd->image = rgba;
    cmd->pixels = pixels;
    cmd->image_stride = stride;
    cmd->source = source;
}

void gui_render_image(gui_renderer_t *renderer, gui_rect_t dst, const uint8_t *rgba,
                      uint32_t stride, gui_rect_t source) {
    record_image(renderer, GUI_DRAW_IMAGE, dst, rgba, NULL, stride, source);
}

void gui_render_image_mask(gui_renderer_t *r, gui_rect_t dst, const uint8_t *rgba,
                           uint32_t width, uint32_t height, uint32_t color) {
    if(!r->drawing || r->failed || !rgba || !width || !height ||
       width>512 || height>512 || !gui_render_intersect(r->clip,dst).w ||
       !gui_render_intersect(r->damage,dst).w) return;
    size_t count=(size_t)width*height;
    struct gui_frame_image *p=malloc(sizeof(*p)+count*4);
    if(!p) { r->failed=1; return; }
    p->next=r->frame_images; r->frame_images=p;
    for(size_t i=0;i<count;i++) {
        p->pixels[i*4]=(uint8_t)(color>>16);
        p->pixels[i*4+1]=(uint8_t)(color>>8);
        p->pixels[i*4+2]=(uint8_t)color;
        p->pixels[i*4+3]=rgba[i*4+3];
    }
    gui_render_image(r,dst,p->pixels,width,(gui_rect_t){0,0,(int)width,(int)height});
}

void gui_render_pixels(gui_renderer_t *renderer, gui_rect_t dst, const uint32_t *pixels,
                       uint32_t stride, gui_rect_t source) {
    record_image(renderer, GUI_DRAW_PIXELS, dst, NULL, pixels, stride, source);
}

/* Match compositor decoration coverage at integer pixel centers. */
void gui_render_rounded_fill(gui_renderer_t *r, gui_rect_t b, int radius, uint32_t color) {
    if(b.w <= 0 || b.h <= 0) return;
    if(radius > 16) radius = 16;
    if(radius > b.w / 2) radius = b.w / 2;
    if(radius > b.h / 2) radius = b.h / 2;
    if(radius <= 0) { gui_render_fill(r, b, color); return; }
    for(int row = 0; row < radius; row++) {
        int y = 2 * (radius - row) - 1, inset = 0;
        while(inset < radius) {
            int x = 2 * (radius - inset) - 1;
            if(x*x + y*y <= 4*radius*radius) break;
            inset++;
        }
        gui_render_fill(r, (gui_rect_t){b.x+inset,b.y+row,b.w-2*inset,1}, color);
        gui_render_fill(r, (gui_rect_t){b.x+inset,b.y+b.h-1-row,b.w-2*inset,1}, color);
    }
    if(b.h > 2*radius)
        gui_render_fill(r, (gui_rect_t){b.x,b.y+radius,b.w,b.h-2*radius}, color);
}

void gui_render_rounded_box(gui_renderer_t *r, gui_rect_t b, int radius,
                            uint32_t background, uint32_t border) {
    gui_render_rounded_fill(r, b, radius, border);
    if(b.w > 2 && b.h > 2)
        gui_render_rounded_fill(r, (gui_rect_t){b.x+1,b.y+1,b.w-2,b.h-2},
                                radius > 0 ? radius-1 : 0, background);
}
