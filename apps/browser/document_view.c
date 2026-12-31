/* Document viewport: paint the engine's fragments, not HTML. */
#include "browser.h"
#include <gui_text.h>
#include <input.h>
#include <string.h>

#define PAD BROWSER_PAD
#define TRACK BROWSER_TRACK

static int limit(browser_view_t *v) {
    if(!v->tab) return 0;
    int h=v->widget.bounds.h-2*PAD;
    if(h<1) h=1;
    int max=v->tab->layout.height-h;
    return max>0?max:0;
}
void browser_view_scroll(browser_view_t *v,int64_t delta) {
    if(!v->tab) return;
    int max=limit(v);
    int64_t next=(int64_t)v->tab->offset+delta;
    int offset=next<0?0:next>max?max:(int)next;
    if(offset!=v->tab->offset) {
        v->tab->offset=offset;
        web_page_window_metrics(&v->tab->page,NULL,offset,v->tab->zoom);
        gui_widget_invalidate(&v->widget);
        browser_forms_position(v);
    }
}
void browser_view_scroll_at(browser_view_t *v,int x,int y,int delta,int horizontal){
    if(!v->tab)return;
    gui_rect_t b=gui_widget_window_bounds(&v->widget);
    if(web_layout_scroll_at(&v->tab->layout,x-b.x-PAD,y-b.y-PAD,v->tab->offset,delta,horizontal)){
        browser_forms_sync(v);gui_widget_invalidate(&v->widget);return;
    }
    if(!horizontal)browser_view_scroll(v,delta);
}
void browser_view_set(browser_view_t *v,browser_tab_t *tab) {
    if(v->tab!=tab) {browser_forms_clear(v);v->scroll_drag=v->scroll_press=v->content_press=0;}
    v->tab=tab; browser_forms_sync(v); browser_view_scroll(v,0); gui_widget_invalidate(&v->widget);
}
typedef struct {int top,track,thumb,travel,max;} scrollbar_t;
static scrollbar_t scrollbar(browser_view_t *v,gui_rect_t b) {
    scrollbar_t s={.top=b.y+PAD,.track=b.h-2*PAD,.max=limit(v)};
    if(s.track<=0 || !s.max)return (scrollbar_t){0};
    s.thumb=(int)((int64_t)s.track*s.track/((int64_t)s.track+s.max));
    if(s.thumb<24)s.thumb=s.track<24?s.track:24;
    s.travel=s.track-s.thumb;
    return s;
}
static int thumb_top(browser_view_t *v,scrollbar_t s) {
    return s.top+(int)((int64_t)s.travel*v->tab->offset/s.max);
}
static void drag_scroll(browser_view_t *v,scrollbar_t s,int y) {
    if(!s.max || !s.travel)return;
    int64_t pos=(int64_t)y-s.top-v->scroll_grab;
    if(pos<0)pos=0;
    if(pos>s.travel)pos=s.travel;
    int64_t offset=(pos*s.max+s.travel/2)/s.travel;
    browser_view_scroll(v,offset-v->tab->offset);
}
static uint32_t mix(uint32_t a,uint32_t b,unsigned part,unsigned total) {
    uint32_t out=0;
    for(unsigned s=0;s<24;s+=8)out|=((((a>>s)&255)*(total-part)+((b>>s)&255)*part)/total)<<s;
    return out;
}
static void gradient(gui_renderer_t *r,gui_rect_t box,int radius,const web_box_rect_t *style) {
    int horizontal=style->gradient==2;
    int extent=horizontal?box.w:box.h;
    if(extent<=0)return;
    int steps=extent<32?extent:32;
    gui_rect_t saved=r->clip;
    for(int i=0;i<steps;i++) {
        int a=extent*i/steps,b=extent*(i+1)/steps;
        gui_rect_t band=horizontal?(gui_rect_t){box.x+a,box.y,b-a,box.h}:(gui_rect_t){box.x,box.y+a,box.w,b-a};
        r->clip=gui_render_intersect(saved,band);
        gui_render_rounded_fill(r,box,radius,mix(style->gradient_start,style->gradient_end,(unsigned)i,(unsigned)(steps>1?steps-1:1)));
    }
    r->clip=saved;
}
static void image_fit(gui_renderer_t *r,gui_rect_t box,const web_block_t *block,int zoom){
    int sw=block->pixels.width,sh=block->pixels.height;
    if(sw<=0||sh<=0||box.w<=0||box.h<=0)return;
    gui_rect_t src={0,0,sw,sh},dst=box;
    int fit=block->box.object_fit,px=block->box.object_position_set?block->box.object_x:50,py=block->box.object_position_set?block->box.object_y:50;
    if(fit==3){
        if((int64_t)sw*box.h>(int64_t)sh*box.w){src.w=(int)((int64_t)sh*box.w/box.h);if(src.w<1)src.w=1;src.x=(sw-src.w)*px/100;}
        else{src.h=(int)((int64_t)sw*box.h/box.w);if(src.h<1)src.h=1;src.y=(sh-src.h)*py/100;}
    }else if(fit==2||fit==4||fit==5){
        int w=sw*zoom,h=sh*zoom;
        if(fit==2||(fit==5&&(w>box.w||h>box.h))){
            if((int64_t)sw*box.h>(int64_t)sh*box.w){w=box.w;h=(int)((int64_t)sh*w/sw);}
            else{h=box.h;w=(int)((int64_t)sw*h/sh);}
        }
        if(w<1)w=1;
        if(h<1)h=1;
        dst=(gui_rect_t){box.x+(box.w-w)*px/100,box.y+(box.h-h)*py/100,w,h};
    }
    gui_rect_t old=r->clip;r->clip=gui_render_intersect(old,box);
    gui_render_image(r,dst,block->pixels.rgba,sw,src);r->clip=old;
}
static int corner_inset(int radius,int row){
    if(radius<=0||row>=radius)return 0;
    int lo=0,hi=radius,y=2*(radius-row)-1;
    while(lo<hi){int mid=(lo+hi)/2,x=2*(radius-mid)-1;if(x*x+y*y<=4*radius*radius)hi=mid;else lo=mid+1;}
    return lo;
}
static void corner_fill(gui_renderer_t *r,gui_rect_t box,const int input[4],uint32_t color){
    if(box.w<=0||box.h<=0||color==WEB_TRANSPARENT)return;
    int rad[4],top=0,bottom=0;
    for(unsigned i=0;i<4;i++){int n=input[i];if(n>box.w/2)n=box.w/2;if(n>box.h/2)n=box.h/2;if(n>256)n=256;rad[i]=n>0?n:0;}
    top=rad[0]>rad[1]?rad[0]:rad[1];bottom=rad[2]>rad[3]?rad[2]:rad[3];
    for(int row=0;row<top;row++){
        int a=corner_inset(rad[0],row),z=corner_inset(rad[1],row);
        gui_render_fill(r,(gui_rect_t){box.x+a,box.y+row,box.w-a-z,1},color);
    }
    if(box.h>top+bottom)gui_render_fill(r,(gui_rect_t){box.x,box.y+top,box.w,box.h-top-bottom},color);
    for(int row=0;row<bottom;row++){
        int a=corner_inset(rad[3],row),z=corner_inset(rad[2],row);
        gui_render_fill(r,(gui_rect_t){box.x+a,box.y+box.h-1-row,box.w-a-z,1},color);
    }
}
static void paint_background_image(gui_renderer_t *r,gui_rect_t box,const web_block_t *b,int zoom){
    int sw=b->pixels.width,sh=b->pixels.height;
    if(!b->pixels.rgba||sw<=0||sh<=0||box.w<=0||box.h<=0)return;
    const web_box_style_t *s=&b->box;
    int w=sw*zoom,h=sh*zoom;
    if(s->bg_size==1||s->bg_size==2){
        int wide=(int64_t)sw*box.h>(int64_t)sh*box.w;
        if(wide==(s->bg_size==2)){w=box.w;h=(int)((int64_t)sh*w/sw);}
        else{h=box.h;w=(int)((int64_t)sw*h/sh);}
    }else if(s->bg_size==3){
        if(s->bg_width)w=s->bg_width*zoom;
        if(s->bg_height)h=s->bg_height*zoom;
        if(!s->bg_width)w=(int)((int64_t)sw*h/sh);
        if(!s->bg_height)h=(int)((int64_t)sh*w/sw);
    }
    if(w<1)w=1;if(h<1)h=1;
    int x=box.x+(box.w-w)*(s->bg_position_set?s->bg_x:0)/100;
    int y=box.y+(box.h-h)*(s->bg_position_set?s->bg_y:0)/100;
    int rx=s->bg_repeat==0||s->bg_repeat==2,ry=s->bg_repeat==0||s->bg_repeat==3;
    gui_rect_t saved=r->clip;r->clip=gui_render_intersect(saved,box);
    if(rx){int delta=(r->clip.x-x)%w;if(delta<0)delta+=w;x=r->clip.x-delta;}
    if(ry){int delta=(r->clip.y-y)%h;if(delta<0)delta+=h;y=r->clip.y-delta;}
    unsigned count=0;
    for(int yy=y;yy<box.y+box.h&&count<4096;yy+=h){
        for(int xx=x;xx<box.x+box.w&&count<4096;xx+=w){
            gui_render_image(r,(gui_rect_t){xx,yy,w,h},b->pixels.rgba,sw,(gui_rect_t){0,0,sw,sh});count++;
            if(!rx)break;
        }
        if(!ry)break;
    }
    r->clip=saved;
}
static gui_rect_t fragment_clip(const web_layout_t *layout,size_t parent,int scroll,gui_rect_t content,gui_rect_t clip){
    int r[4]={clip.x-content.x,clip.y-content.y,clip.w,clip.h};
    web_layout_clip(layout,parent,scroll,r);
    return (gui_rect_t){content.x+r[0],content.y+r[1],r[2],r[3]};
}
static void paint(gui_widget_t *widget,gui_renderer_t *r,gui_rect_t b,unsigned state) {
    (void)state;
    browser_view_t *v=(browser_view_t *)widget;
    browser_tab_t *t=v->tab;
    if(!t || b.w<=0 || b.h<=0) return;
    gui_render_fill(r,b,t->page.background);
    gui_rect_t saved=r->clip;
    gui_rect_t content={b.x+PAD,b.y+PAD,b.w-2*PAD-TRACK,b.h-2*PAD};
    if(content.w<=0 || content.h<=0) return;
    gui_rect_t viewport_clip=gui_render_intersect(saved,content);
    r->clip=viewport_clip;
    for(size_t i=0;i<t->layout.paint_count;i++){
    const web_paint_item_t *item=&t->layout.paint[i];
    if(item->is_box==2){gui_render_alpha(r,255);gui_render_layer_end(r);continue;}
    if(item->is_box){
        const web_box_rect_t *v=&t->layout.boxes[item->index];
        if(v->opacity_set||v->affine_set){
            r->clip=viewport_clip;double m[6]={1,0,0,1,0,0};
            if(v->affine_set){memcpy(m,v->affine,sizeof(m));double ox=content.x+v->x+v->w*v->origin_x/100.0,oy=content.y+web_viewport_y(v->y,v->position,v->pin_top,v->pin_origin,t->offset)+v->h*v->origin_y/100.0;m[4]+=ox-m[0]*ox-m[2]*oy;m[5]+=oy-m[1]*ox-m[3]*oy;}
            gui_render_layer_begin(r,v->opacity_set?(unsigned)v->opacity:255,m);
        }
        if(v->hidden)continue;
        r->clip=fragment_clip(&t->layout,v->clip_parent,t->offset,content,viewport_clip);
        if(r->clip.w<=0||r->clip.h<=0)continue;
        gui_rect_t box={content.x+v->x,content.y+web_viewport_y(v->y,v->position,v->pin_top,v->pin_origin,t->offset),v->w,v->h};
        if(box.h<=0 || box.y+box.h<=r->clip.y || box.y>=r->clip.y+r->clip.h)continue;
        int border=v->border;
        if(v->shadow) {
            int blur=v->shadow_blur,steps=blur?4:1;
            for(int i=steps;i>0;i--) {
                int expand=blur*i/steps;
                gui_rect_t sh={box.x+v->shadow_x-expand,box.y+v->shadow_y-expand,box.w+2*expand,box.h+2*expand};
                gui_render_rounded_fill(r,sh,v->radius+expand,mix(t->page.background,v->shadow_color,(unsigned)(steps-i+1),(unsigned)(steps+1)));
            }
        }
        int edges[4];memcpy(edges,v->border_sides,sizeof(edges));
        if(edges[0]+edges[2]>box.h){edges[0]=box.h/2;edges[2]=box.h-edges[0];}
        if(edges[1]+edges[3]>box.w){edges[3]=box.w/2;edges[1]=box.w-edges[3];}
        int inner_rad[4];for(unsigned j=0;j<4;j++){int a=edges[j==0||j==1?0:2],b=edges[j==0||j==3?3:1];inner_rad[j]=v->corners[j]-(a>b?a:b);if(inner_rad[j]<0)inner_rad[j]=0;}
        gui_rect_t inner={box.x+edges[3],box.y+edges[0],box.w-edges[1]-edges[3],box.h-edges[0]-edges[2]};
        if(v->gradient)gradient(r,inner,v->radius>border?v->radius-border:0,v);
        else {gui_render_alpha(r,v->background_alpha_set?v->background_alpha:255);corner_fill(r,inner,inner_rad,v->background);gui_render_alpha(r,255);}
        paint_background_image(r,inner,&t->page.blocks[v->block],t->zoom);
        /* Side-specific bands clipped by the outer corner outline. */
        gui_rect_t clip=r->clip;
        gui_rect_t sides[4]={{box.x,box.y,box.w,edges[0]},{box.x+box.w-edges[1],box.y+edges[0],edges[1],inner.h},{box.x,box.y+box.h-edges[2],box.w,edges[2]},{box.x,box.y+edges[0],edges[3],inner.h}};
        for(unsigned j=0;j<4;j++)if(edges[j]>0&&v->border_colors[j]!=WEB_TRANSPARENT){
            r->clip=gui_render_intersect(clip,sides[j]);corner_fill(r,box,v->corners,v->border_colors[j]);
        }
        r->clip=clip;
    }else{
        const web_line_t *f=&t->layout.lines[item->index];
        r->clip=fragment_clip(&t->layout,f->clip_parent,t->offset,content,viewport_clip);
        if(r->clip.w<=0||r->clip.h<=0)continue;
        int y=content.y+web_viewport_y(f->y,f->position,f->pin_top,f->pin_origin,t->offset);
        if(y+f->h<=r->clip.y || y>=r->clip.y+r->clip.h) continue;
        const web_block_t *block=&t->page.blocks[f->block];
        if(block->hidden||block->control) continue; /* Native child widget paints this fragment. */
        gui_rect_t box={content.x+f->x,y,f->w,f->h};
        if(block->background!=WEB_TRANSPARENT){gui_render_alpha(r,block->background_alpha_set?block->background_alpha:255);gui_render_fill(r,box,block->background);gui_render_alpha(r,255);}
        if(block->pixels.rgba) {
            image_fit(r,box,block,t->zoom);
            continue;
        }
        char text[256];
        if(!f->length || f->length>=sizeof(text)) continue;
        memcpy(text,block->text+f->start,f->length); text[f->length]=0;
        int scale=block->scale*t->zoom;
        if(f->ellipsis){
            size_t n=strlen(text);int dots=gui_text_width_shaped("…",scale);
            while(n&&gui_text_width_shaped(text,scale)+dots>box.w){do{n--;}while(n&&((unsigned char)text[n]&0xc0)==0x80);text[n]=0;}
            if(n+3<sizeof(text))memcpy(text+n,"…",4);
        }
        gui_render_alpha(r,block->color_alpha_set?block->color_alpha:255);
        if(block->font_px||block->font_family[0]||block->font_weight||block->font_italic||f->visual_scale||block->letter_spacing||block->word_spacing){
            unsigned px=(unsigned)(block->font_px?block->font_px:12*block->scale)*t->zoom;
            if(f->visual_scale)px=(unsigned)((uint64_t)px*f->visual_scale/1000);
            if(!px)px=1;if(px>256)px=256;
            gui_font_t *font=browser_font_face(t,block);
            if(font)gui_render_text_face_spaced(r,box.x,box.y,box.w,box.h,text,block->color,font,px,block->letter_spacing*t->zoom,block->word_spacing*t->zoom);
            else gui_render_text_shaped(r,box.x,box.y,box.w,text,block->color,scale);
        }else gui_render_text_shaped(r,box.x,box.y,box.w,text,block->color,scale);
        gui_render_alpha(r,255);
        int thick=block->decoration_thickness?block->decoration_thickness*t->zoom:1;
        if(thick>box.h)thick=box.h;
        uint32_t dc=block->decoration_color_set?block->decoration_color:block->color;
        if(block->decoration&WEB_DECOR_UNDERLINE)gui_render_fill(r,(gui_rect_t){box.x,box.y+box.h-thick,box.w,thick},dc);
        if(block->decoration&WEB_DECOR_OVERLINE)gui_render_fill(r,(gui_rect_t){box.x,box.y,box.w,thick},dc);
        if(block->decoration&WEB_DECOR_STRIKE)gui_render_fill(r,(gui_rect_t){box.x,box.y+(box.h-thick)/2,box.w,thick},dc);
    }
    }
    r->clip=saved;
    scrollbar_t s=scrollbar(v,b);
    if(s.max) {
        gui_render_rounded_fill(r,(gui_rect_t){b.x+b.w-TRACK,s.top,TRACK-2,s.track},4,0xe5e8eb);
        gui_render_rounded_fill(r,(gui_rect_t){b.x+b.w-TRACK+1,thumb_top(v,s),TRACK-4,s.thumb},4,v->scroll_drag?0x596778:0x8796a8);
    }
}
size_t browser_view_hit(browser_view_t *v,int wx,int wy){
    if(!v->tab)return SIZE_MAX;
    gui_rect_t b=gui_widget_window_bounds(&v->widget);
    int x=wx-b.x-PAD,y=wy-b.y-PAD;
    if(x<0||x>=b.w-2*PAD-TRACK||y<0||y>=b.h-2*PAD)return SIZE_MAX;
    const web_layout_t *l=&v->tab->layout;
    for(size_t i=l->paint_count;i>0;){
        const web_paint_item_t *p=&l->paint[--i];
        size_t block,parent,clip_parent;int bx,by,bw,bh,position,top,origin;
        if(p->is_box==1){const web_box_rect_t *f=&l->boxes[p->index];
            if(f->hidden)continue;
            block=f->block;parent=f->affine_set?p->index+1:f->stack_parent;clip_parent=f->clip_parent;
            bx=f->x;by=f->y;bw=f->w;bh=f->h;position=f->position;top=f->pin_top;origin=f->pin_origin;
        }else if(!p->is_box){const web_line_t *f=&l->lines[p->index];
            block=f->block;parent=f->stack_parent;clip_parent=f->clip_parent;
            bx=f->x;by=f->y;bw=f->w;bh=f->h;position=f->position;top=f->pin_top;origin=f->pin_origin;
        }else continue;
        if(block>=v->tab->page.count||v->tab->page.blocks[block].hidden||v->tab->page.blocks[block].pointer_none)continue;
        int lx=x,ly=y;web_layout_local_point(l,parent,v->tab->offset,&lx,&ly);
        by=web_viewport_y(by,position,top,origin,v->tab->offset);
        int clip[4]={lx,ly,1,1};web_layout_clip(l,clip_parent,v->tab->offset,clip);
        if(clip[2]&&clip[3]&&lx>=bx&&lx<bx+bw&&ly>=by&&ly<by+bh)return block;
    }
    return SIZE_MAX;
}
static int event(gui_widget_t *widget,const gui_event_t *e) {
    browser_view_t *v=(browser_view_t *)widget;
    if(!v->tab) return 0;
    if(e->type==GUI_WHEEL) { browser_view_scroll_at(v,e->x,e->y,-e->value*48,!!(e->mods&INPUT_MOD_SHIFT)); return 1; }
    if(e->type==GUI_KEY && e->value && !(e->mods&(INPUT_MOD_CTRL|INPUT_MOD_ALT))) {
        int step=widget->bounds.h-2*PAD;
        if(step<1) step=1;
        switch(e->code) {
        case KC_PAGEDOWN: browser_view_scroll(v,step); return 1;
        case KC_PAGEUP: browser_view_scroll(v,-step); return 1;
        case KC_DOWN: browser_view_scroll(v,48); return 1;
        case KC_UP: browser_view_scroll(v,-48); return 1;
        case KC_HOME: browser_view_scroll(v,-(int64_t)v->tab->offset); return 1;
        case KC_END: browser_view_scroll(v,limit(v)); return 1;
        }
    }
    if(e->type==GUI_MOTION && v->scroll_drag) {
        if(widget->tree && widget->tree->capture==widget)drag_scroll(v,scrollbar(v,gui_widget_window_bounds(widget)),e->y);
        else {v->scroll_drag=v->scroll_press=0;gui_widget_invalidate(widget);}
        return 1;
    }
    if(e->type==GUI_BUTTON && e->code==BTN_LEFT) {
        gui_rect_t b=gui_widget_window_bounds(widget);
        scrollbar_t s=scrollbar(v,b);
        int x=e->x-b.x-PAD,y=e->y-b.y-PAD;
        if(e->value) {
            v->scroll_drag=v->scroll_press=v->content_press=0;
            if(s.max && e->x>=b.x+b.w-TRACK-4 && e->y>=s.top && e->y<s.top+s.track) {
                v->scroll_press=1;
                int top=thumb_top(v,s);
                if(e->y>=top && e->y<top+s.thumb) {
                    v->scroll_drag=1;v->scroll_grab=e->y-top;
                    gui_widget_invalidate(widget);
                } else browser_view_scroll(v,e->y<top?-s.track:s.track);
            } else if(x>=0 && x<b.w-2*PAD-TRACK && y>=0 && y<b.h-2*PAD)v->content_press=1;
            return 1;
        }
        if(v->scroll_press) {
            if(v->scroll_drag)drag_scroll(v,s,e->y);
            v->scroll_drag=v->scroll_press=0;gui_widget_invalidate(widget);return 1;
        }
        if(!v->content_press)return 1;
        v->content_press=0;
        if(v->loading)return 1;
        if(x>=0 && x<b.w-2*PAD-TRACK && y>=0 && y<b.h-2*PAD) {
            for(size_t i=v->tab->layout.paint_count;i>0;) {
                const web_paint_item_t *item=&v->tab->layout.paint[--i];
                if(item->is_box)continue;
                const web_line_t *f=&v->tab->layout.lines[item->index];
                int fy=web_viewport_y(f->y,f->position,f->pin_top,f->pin_origin,v->tab->offset);
                int lx=x,ly=y;web_layout_local_point(&v->tab->layout,f->stack_parent,v->tab->offset,&lx,&ly);
                int clip[4]={lx,ly,1,1};web_layout_clip(&v->tab->layout,f->clip_parent,v->tab->offset,clip);
                if(clip[2]&&clip[3]&&lx>=f->x && lx<f->x+f->w && ly>=fy && ly<fy+f->h) {
                    if(v->tab->page.blocks[f->block].hidden||v->tab->page.blocks[f->block].pointer_none)continue;
                    const char *url=v->tab->page.blocks[f->block].href;
                    if(!web_page_click(&v->tab->page,f->block) && url && v->navigate) v->navigate(url);
                    return 1;
                }
            }
        }
        return 1;
    }
    return 0;
}
void browser_view_init(browser_view_t *v,void (*navigate)(const char *)) {
    static const gui_widget_ops_t ops={.paint=paint,.event=event,.focusable=1,.ignores_state=1,.drags=1};
    *v=(browser_view_t){.navigate=navigate};
    gui_widget_init(&v->widget,&ops,(gui_rect_t){0});
}
