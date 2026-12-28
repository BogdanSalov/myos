#include <web.h>
#include <stdlib.h>
#include <string.h>

void web_layout_free(web_layout_t *l) {
    if(l) { free(l->lines); memset(l,0,sizeof(*l)); }
}
static size_t next(const char *s,size_t at,size_t n) {
    at++;
    while(at<n && ((unsigned char)s[at]&0xc0)==0x80) at++;
    return at;
}
static int push(web_layout_t *l,web_line_t fragment) {
    if(l->count==WEB_LINE_MAX) { l->truncated=1; return 1; }
    if(l->count==l->capacity) {
        size_t cap=l->capacity?l->capacity*2:64;
        web_line_t *p=realloc(l->lines,cap*sizeof(*p));
        if(!p) return -1;
        l->lines=p; l->capacity=cap;
    }
    l->lines[l->count++]=fragment;
    return 0;
}
typedef struct {
    web_layout_t *out;
    int width,x,y,height,zoom;
    size_t first;
} flow_t;
static void end_line(flow_t *f,int gap) {
    /* Bottom align differently sized runs and images on one line. */
    for(size_t i=f->first;i<f->out->count;i++)
        f->out->lines[i].y=f->y+f->height-f->out->lines[i].h;
    f->y+=f->height;
    if(f->y && gap==2) f->y+=8*f->zoom;
    f->x=0; f->height=0; f->first=f->out->count;
}
static int fragment(flow_t *f,size_t b,size_t at,size_t n,int w,int h) {
    if(w>f->width) w=f->width;
    if(w<1) w=1;
    if(f->x && w>f->width-f->x) end_line(f,0);
    int rc=push(f->out,(web_line_t){.block=b,.start=at,.length=n,.x=f->x,.y=f->y,.w=w,.h=h});
    if(!rc) {
        f->x+=w;
        if(h>f->height) f->height=h;
    }
    return rc;
}
static int measured(web_measure_t measure,void *ctx,const char *s,size_t n,int scale) {
    char buf[256];
    memcpy(buf,s,n); buf[n]=0;
    int w=measure(buf,scale,ctx);
    return w>0?w:1;
}
int web_layout_zoom(const web_page_t *p,int width,int zoom,web_measure_t measure,void *ctx,web_layout_t *out) {
    if(!out) return -1;
    memset(out,0,sizeof(*out));
    if(!p || !measure || width<=0 || width>32768 || zoom<1 || zoom>2) return -1;
    flow_t f={.out=out,.width=width,.zoom=zoom};
    int rc=0;
    for(size_t b=0;b<p->count;b++) {
        const web_block_t *block=&p->blocks[b];
        if(block->break_before) end_line(&f,block->break_before);
        if(block->pixels.rgba && block->pixels.width && block->pixels.height) {
            uint64_t w=(uint64_t)block->pixels.width*zoom,h=(uint64_t)block->pixels.height*zoom;
            if(w>(unsigned)width) { h=h*(unsigned)width/w; w=(unsigned)width; }
            if(h>480u*(unsigned)zoom) { w=w*480u*(unsigned)zoom/h; h=480u*(unsigned)zoom; }
            rc=fragment(&f,b,0,0,(int)(w?w:1),(int)(h?h:1));
            if(rc) break;
            continue;
        }
        if(!block->text) continue;
        const char *s=block->text;
        size_t n=strlen(s),at=0;
        int scale=block->scale<1?1:block->scale>3?3:block->scale;
        int height=16*scale*zoom;
        while(at<n) {
            if(s[at]==' ') {
                size_t end=at+1;
                while(end<n && s[end]==' ') end++;
                int w=measured(measure,ctx," ",1,scale);
                if(f.x && w<width-f.x) f.x+=w;
                else if(f.x) end_line(&f,0);
                at=end; continue;
            }
            /* Keep a whole word on the line where possible. Long words split
             * at UTF-8 boundaries; contiguous same-style words share a run. */
            size_t end=at;
            while(end<n && s[end]!=' ') {
                size_t k=next(s,end,n);
                if(k-at>255) break;
                end=k;
            }
            if(end==at) { rc=-1; goto done; }
            int w=measured(measure,ctx,s+at,end-at,scale);
            if(f.x && w>width-f.x) end_line(&f,0);
            if(w<=width) {
                /* Extend the run by complete words while it fits. */
                size_t trial=end;
                while(trial<n && s[trial]==' ') {
                    size_t k=trial;
                    while(k<n && s[k]==' ') k++;
                    if(k==n) break;
                    while(k<n && s[k]!=' ') {
                        size_t j=next(s,k,n);
                        if(j-at>255) break;
                        k=j;
                    }
                    if(k<=trial || k-at>255 || (k<n && s[k]!=' ')) break;
                    int more=measured(measure,ctx,s+at,k-at,scale);
                    if(more>width-f.x) break;
                    trial=k; end=k; w=more;
                }
            } else {
                size_t bounds[255],count=0;
                for(size_t k=at;k<end;) { k=next(s,k,n); bounds[count++]=k; }
                size_t lo=0,hi=count;
                while(lo<hi) {
                    size_t mid=lo+(hi-lo)/2;
                    if(measured(measure,ctx,s+at,bounds[mid]-at,scale)<=width) lo=mid+1;
                    else hi=mid;
                }
                end=bounds[lo?lo-1:0];
                w=measured(measure,ctx,s+at,end-at,scale);
            }
            rc=fragment(&f,b,at,end-at,w,height);
            if(rc) goto done;
            at=end;
        }
    }
done:
    end_line(&f,0); out->height=f.y;
    if(rc<0) { web_layout_free(out); return -1; }
    return 0;
}
int web_layout(const web_page_t *p,int width,web_measure_t measure,void *ctx,web_layout_t *out) {
    return web_layout_zoom(p,width,1,measure,ctx,out);
}
