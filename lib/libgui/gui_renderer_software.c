#include <gui_renderer.h>
#include <gui_text.h>
#include <gui_pixels.h>
#include <string.h>
#include <stdlib.h>

/* Inside the clip rectangle */
static void draw_pixels(gui_canvas_t *canvas, gui_rect_t clip, const gui_draw_command_t *cmd) {
    gui_rect_t d = cmd->bounds, s = cmd->source;
    gui_rect_t full = {0, 0, canvas->width, canvas->height};
    gui_rect_t r = gui_render_intersect(gui_render_intersect(clip, full), d);
    for(int y = r.y; y < r.y + r.h; y++) {
        uint32_t *out = canvas->pixels + (size_t)y * canvas->stride + r.x;
        const uint32_t *in = cmd->pixels + (size_t)(s.y + (int64_t)(y - d.y) * s.h / d.h) *
                                           cmd->image_stride + s.x;
        if(s.w == d.w)
            memcpy(out, in + (r.x - d.x), (size_t)r.w * 4);
        else
            for(int x = 0; x < r.w; x++)
                out[x] = in[(int64_t)(r.x - d.x + x) * s.w / d.w];
    }
}

static uint32_t mix_alpha(uint32_t dst,uint32_t src,unsigned a){
    uint32_t color=0;for(unsigned s=0;s<24;s+=8)color|=((((dst>>s)&255)*(255-a)+((src>>s)&255)*a+127)/255)<<s;return color;
}
static int render_range(gui_canvas_t *,const gui_draw_frame_t *,size_t,size_t,unsigned,size_t *);
static int layer(gui_canvas_t *canvas,const gui_draw_frame_t *frame,size_t begin,size_t end,unsigned depth,size_t *budget){
    const gui_draw_command_t *cmd=&frame->commands[begin];if(!cmd->alpha)return 0;
    gui_rect_t full={0,0,canvas->width,canvas->height};
    gui_rect_t region=gui_render_intersect(gui_render_intersect(full,frame->damage),cmd->clip);
    if(region.w<=0||region.h<=0)return 0;
    const double *m=cmd->matrix;int affine=m[0]!=1||m[1]!=0||m[2]!=0||m[3]!=1||m[4]!=0||m[5]!=0;
    size_t pixels=(size_t)canvas->width*canvas->height;
    if(depth>=8||pixels>4194304||pixels>*budget/(affine?2:1))return -1;
    *budget-=pixels*(affine?2:1);
    if(!affine){
        size_t n=(size_t)region.w*region.h;uint32_t *old=malloc(n*4);if(!old)return -1;
        for(int y=0;y<region.h;y++)memcpy(old+(size_t)y*region.w,canvas->pixels+(size_t)(region.y+y)*canvas->stride+region.x,(size_t)region.w*4);
        int rc=render_range(canvas,frame,begin+1,end,depth+1,budget);
        for(int y=0;y<region.h;y++)for(int x=0;x<region.w;x++){
            uint32_t *out=canvas->pixels+(size_t)(region.y+y)*canvas->stride+region.x+x;
            *out=mix_alpha(old[(size_t)y*region.w+x],*out,cmd->alpha);
        }
        free(old);return rc;
    }
    uint32_t *black=calloc(pixels,4),*white=malloc(pixels*4);
    if(!black||!white){free(black);free(white);return -1;}
    memset(white,255,pixels*4);gui_canvas_t a=*canvas,b=*canvas;a.pixels=black;b.pixels=white;a.stride=b.stride=canvas->width;
    int rc=render_range(&a,frame,begin+1,end,depth+1,budget);
    if(!rc)rc=render_range(&b,frame,begin+1,end,depth+1,budget);
    double det=m[0]*m[3]-m[1]*m[2];
    if(!rc&&(det>0.0001||det< -0.0001))for(int y=region.y;y<region.y+region.h;y++)for(int x=region.x;x<region.x+region.w;x++){
        double xx=x+0.5-m[4],yy=y+0.5-m[5];
        double sx=(m[3]*xx-m[2]*yy)/det,sy=(-m[1]*xx+m[0]*yy)/det;
        if(sx<0||sy<0||sx>=canvas->width||sy>=canvas->height)continue;
        size_t at=(size_t)(int)sy*canvas->width+(int)sx;uint32_t p=black[at],q=white[at];
        int diff=0;for(unsigned s=0;s<24;s+=8)diff+=(int)((q>>s)&255)-(int)((p>>s)&255);
        int alpha=255-diff/3;if(alpha<=0)continue;if(alpha>255)alpha=255;
        uint32_t *out=canvas->pixels+(size_t)y*canvas->stride+x,color=0;
        unsigned opa=cmd->alpha,inv=255-(unsigned)alpha*opa/255;
        for(unsigned s=0;s<24;s+=8){unsigned v=(((p>>s)&255)*opa+((*out>>s)&255)*inv+127)/255;color|=(v>255?255:v)<<s;}*out=color;
    }
    free(black);free(white);return rc;
}
static int render_range(gui_canvas_t *canvas,const gui_draw_frame_t *frame,size_t begin,size_t end,unsigned depth,size_t *budget){
    for(size_t i=begin;i<end;i++){
        const gui_draw_command_t *cmd = &frame->commands[i];
        gui_rect_t r = cmd->bounds;
        gui_rect_t clip = cmd->clip;
        if(cmd->kind==GUI_DRAW_LAYER_BEGIN){
            size_t j=i+1;unsigned nest=1;for(;j<end;j++){if(frame->commands[j].kind==GUI_DRAW_LAYER_BEGIN)nest++;else if(frame->commands[j].kind==GUI_DRAW_LAYER_END&&!--nest)break;}
            if(j==end||layer(canvas,frame,i,j,depth,budget))return -1;i=j;continue;
        }
        if(cmd->kind==GUI_DRAW_LAYER_END)return -1;
        if(!cmd->alpha)continue;
        if(cmd->kind == GUI_DRAW_FILL) {
            r = gui_render_intersect(clip, r);
            if(cmd->alpha==255)gui_canvas_fill(canvas,r.x,r.y,r.w,r.h,cmd->color);
            else{
                r=gui_render_intersect(r,(gui_rect_t){0,0,canvas->width,canvas->height});
                r=gui_render_intersect(r,canvas->clip_stack[canvas->clip_depth-1]);
                for(int y=r.y;y<r.y+r.h;y++)for(int x=r.x;x<r.x+r.w;x++){uint32_t *p=canvas->pixels+(size_t)y*canvas->stride+x;*p=mix_alpha(*p,cmd->color,cmd->alpha);}
            }
            continue;
        }
        if(cmd->kind == GUI_DRAW_PIXELS) {
            draw_pixels(canvas, clip, cmd);
            continue;
        }
        gui_rect_t save=gui_render_intersect(gui_render_intersect(clip,r),(gui_rect_t){0,0,canvas->width,canvas->height});
        uint32_t *old=NULL;
        if(cmd->alpha<255&&save.w>0&&save.h>0){size_t count=(size_t)save.w*save.h;if(count>4194304)return -1;old=malloc(count*4);if(!old)return -1;for(int y=0;y<save.h;y++)memcpy(old+(size_t)y*save.w,canvas->pixels+(size_t)(save.y+y)*canvas->stride+save.x,(size_t)save.w*4);}
        if(gui_canvas_clip_push(canvas, clip.x, clip.y, clip.w, clip.h) < 0){free(old);return -1;}
        switch(cmd->kind) {
        case GUI_DRAW_OUTLINE:
            gui_canvas_rect(canvas, r.x, r.y, r.w, r.h, cmd->color);
            break;
        case GUI_DRAW_TEXT:
            gui_canvas_text_clipped(canvas, r.x, r.y, r.w, frame->strings + cmd->text_offset,
                                    cmd->color, cmd->scale);
            break;
        case GUI_DRAW_TEXT_FACE:
            if(cmd->font&&gui_font_set_size(cmd->font,(unsigned)cmd->scale)==GUI_FONT_OK&&gui_canvas_clip_push(canvas,r.x,r.y,r.w,r.h)>=0){
                gui_font_draw_spaced(cmd->font,canvas,r.x,r.y+cmd->scale,frame->strings+cmd->text_offset,cmd->color,cmd->letter_spacing,cmd->word_spacing);gui_canvas_clip_pop(canvas);
            }
            break;
        case GUI_DRAW_TEXT_SHAPED:
            gui_canvas_text_shaped(canvas,r.x,r.y,r.w,frame->strings+cmd->text_offset,cmd->color,cmd->scale);
            break;
        case GUI_DRAW_IMAGE:
            gui_rgba_scale(canvas, NULL, NULL, r, cmd->image, cmd->image_stride, cmd->source);
            break;
        case GUI_DRAW_TEXT_ELLIPSIZED:
            gui_canvas_text_ellipsized(canvas, r.x, r.y, r.w, frame->strings + cmd->text_offset,
                                        cmd->color, cmd->scale);
            break;
        default:
            gui_canvas_clip_pop(canvas);free(old);
            return -1;
        }
        gui_canvas_clip_pop(canvas);
        if(old){for(int y=0;y<save.h;y++)for(int x=0;x<save.w;x++){uint32_t *p=canvas->pixels+(size_t)(save.y+y)*canvas->stride+save.x+x;*p=mix_alpha(old[(size_t)y*save.w+x],*p,cmd->alpha);}free(old);}
    }
    return 0;
}
static int software_submit(void *target,const gui_draw_frame_t *frame){
    gui_canvas_t *canvas=target;if(!canvas||!canvas->pixels||canvas->clip_depth<1||canvas->clip_depth>GUI_CLIP_MAX-2)return -1;
    size_t budget=33554432;return render_range(canvas,frame,0,frame->count,0,&budget);
}

void gui_renderer_init_software(gui_renderer_t *renderer, gui_canvas_t *canvas) {
    static const gui_renderer_ops_t ops = {.submit = software_submit};
    gui_renderer_init(renderer, &ops, canvas);
}
