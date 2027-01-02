/* Animated pictures: GIF, WebP and PNG. The file is kept and each frame is
 * made when it is due, so a long animation needs no more memory than one
 * picture. Only what was drawn goes on. Interface: page.h. */
#include "page.h"
#include <gd_rgba.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <webp/demux.h>

struct web_moves {
    uint8_t *data; size_t size,at,start; int kind,width,height,loops,round,frame; /* loops 0: without end; at: the next frame in the file, start: the first */
    uint32_t *px,*before; WebPAnimDecoder *webp; int last; /* the time of the last frame of a WebP */
    struct { int x,y,w,h,how; } old; /* what becomes of the last frame: 2 cleared, 3 as before it */
    double due; web_node_t *in[8]; int count,everywhere,fresh; /* where it is shown; fresh: another frame since the last drawing */
};
enum { GIF, WEBP, PNG };
static uint32_t le16(const uint8_t *p){return p[0]|(uint32_t)p[1]<<8;}
static uint32_t be32(const uint8_t *p){return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];}
static uint32_t pixel(const uint8_t *p){uint32_t a=p[3];return a==255?0xff000000u|(uint32_t)p[0]<<16|(uint32_t)p[1]<<8|p[2]:a<<24|(p[0]*a+127)/255<<16|(p[1]*a+127)/255<<8|(p[2]*a+127)/255;}
static void clear(struct web_moves *m,int x,int y,int w,int h){for(int r=y<0?0:y;r<y+h&&r<m->height;r++)for(int c=x<0?0:x;c<x+w&&c<m->width;c++)m->px[(size_t)r*(size_t)m->width+(size_t)c]=0;}
static void dispose(struct web_moves *m){ /* before the next frame */
    if(m->old.how==2)clear(m,m->old.x,m->old.y,m->old.w,m->old.h);else if(m->old.how==3&&m->before)memcpy(m->px,m->before,(size_t)m->width*(size_t)m->height*4);
    m->old.how=0;
}
static void remember(struct web_moves *m,int x,int y,int w,int h,int how){
    m->old.x=x;m->old.y=y;m->old.w=w;m->old.h=h;m->old.how=how;size_t n=(size_t)m->width*(size_t)m->height*4;
    if(how==3){if(!m->before)m->before=malloc(n);if(m->before)memcpy(m->before,m->px,n);}
}
/* ---- GIF ---- */
static size_t blocks(const struct web_moves *m,size_t at){while(at<m->size&&m->data[at])at+=m->data[at]+1u;return at+1;} /* past them */
static int gif_frame(struct web_moves *m){ /* -> ms, 0: there are no more */
    int delay=100,clear_to=-1,how=0;size_t at=m->at;const uint8_t *d=m->data;
    while(at<m->size){
        uint8_t type=d[at++];
        if(type==0x21&&at+1<m->size){
            uint8_t label=d[at++];if(label==0xf9&&at+5<m->size){how=d[at+1]>>2&7;delay=(int)le16(d+at+2)*10;if(d[at+1]&1)clear_to=d[at+4];}
            else if(label==0xff&&at+16<m->size&&d[at]==11&&!memcmp(d+at+1,"NETSCAPE2.0",11)&&d[at+12]==3)m->loops=le16(d+at+14)?(int)le16(d+at+14)+1:0;
            at=blocks(m,at);continue;
        }
        if(type!=0x2c||at+9>m->size)return 0;
        int x=(int)le16(d+at),y=(int)le16(d+at+2),w=(int)le16(d+at+4),h=(int)le16(d+at+6),flags=d[at+8];at+=9;const uint8_t *colors=NULL;int many=0;
        if(flags&128){many=2<<(flags&7);colors=d+at;at+=(size_t)many*3;}else if(d[10]&128){many=2<<(d[10]&7);colors=d+13;}
        if(at>=m->size||!w||!h||!colors)return 0;
        int min=d[at++];if(min<1||min>8)return 0;
        dispose(m);remember(m,x,y,w,h,how);
        static __thread uint16_t prefix[4096];static __thread uint8_t suffix[4096],first[4096],stack[4097]; /* LZW */
        int reset=1<<min,end=reset+1,next=end+1,bits=min+1,old=-1,row=0,col=0,step=flags&64?8:1,pass=0;uint32_t hold=0;int have=0;size_t left=0;for(int i=0;i<reset;i++){suffix[i]=first[i]=(uint8_t)i;prefix[i]=0;}
        for(int done=0;!done;){
            while(have<bits){if(!left){if(at>=m->size||!(left=d[at++])){done=1;if(at>0)at--;break;}}if(at>=m->size){done=1;break;}hold|=(uint32_t)d[at++]<<have;have+=8;left--;}
            if(done)break;
            int code=(int)(hold&((1u<<bits)-1));hold>>=bits;have-=bits;
            if(code==reset){next=end+1;bits=min+1;old=-1;continue;}
            if(code==end){at+=left;break;}
            if(code>next||(code==next&&old<0))break;
            int n=0,k=code;if(code==next){stack[n++]=first[old];k=old;}
            while(k>=reset&&n<4096){stack[n++]=suffix[k];k=prefix[k];}
            stack[n++]=(uint8_t)k;
            if(old>=0&&next<4096){prefix[next]=(uint16_t)old;suffix[next]=(uint8_t)k;first[next]=first[old];next++;if(next==1<<bits&&bits<12)bits++;}
            first[code<4096?code:0]=(uint8_t)k;old=code;
            while(n&&row<h){
                int c=stack[--n],px=x+col,py=y+row;if(c!=clear_to&&c<many&&px<m->width&&py<m->height)m->px[(size_t)py*(size_t)m->width+(size_t)px]=0xff000000u|(uint32_t)colors[c*3]<<16|(uint32_t)colors[c*3+1]<<8|colors[c*3+2];
                if(++col==w){col=0;row+=step;if(flags&64)while(row>=h&&pass<3){static const int from[]={4,2,1},by[]={8,4,2};row=from[pass];step=by[pass++];}}
            }
        }
        m->at=blocks(m,at);return delay<=10?100:delay;
    }
    return 0;
}
/* ---- PNG: every frame is made a file of its own ---- */
static uint32_t crc(const uint8_t *p,size_t n){uint32_t c=~0u;while(n--){c^=*p++;for(int i=0;i<8;i++)c=c&1?c>>1^0xedb88320u:c>>1;}return ~c;}
static size_t chunk(uint8_t *to,const char *type,const uint8_t *data,size_t n){uint8_t h[4]={(uint8_t)(n>>24),(uint8_t)(n>>16),(uint8_t)(n>>8),(uint8_t)n};memcpy(to,h,4);memcpy(to+4,type,4);if(n)memcpy(to+8,data,n);uint32_t c=crc(to+4,n+4);for(int i=0;i<4;i++)to[8+n+(size_t)i]=(uint8_t)(c>>(24-8*i));return n+12;}
static int png_frame(struct web_moves *m){
    const uint8_t *d=m->data,*f=NULL;uint8_t *o=NULL;size_t n=0,at=m->at;int delay=0;
    while(at+12<=m->size){
        size_t k=be32(d+at);const uint8_t *b=d+at+8;if(k>m->size-at-12)break;
        int is_control=!memcmp(d+at+4,"fcTL",4),more=!memcmp(d+at+4,"fdAT",4);
        if(is_control){
            if(f)break;
            if(k<26)break;
            f=b;o=malloc(m->size*2+200);if(!o)return 0;
            memcpy(o,d,8);n=8;uint8_t head[13];memcpy(head,d+16,13);memcpy(head,f+4,8);n+=chunk(o+n,"IHDR",head,13);
            for(size_t q=33;q+12<=m->size;){size_t z=be32(d+q);if(z>m->size-q-12||!memcmp(d+q+4,"IDAT",4))break;if(!memcmp(d+q+4,"PLTE",4)||!memcmp(d+q+4,"tRNS",4)){memcpy(o+n,d+q,z+12);n+=z+12;}q+=z+12;}
        }else if(f&&!memcmp(d+at+4,"IDAT",4)){memcpy(o+n,d+at,k+12);n+=k+12;}
        else if(f&&more&&k>4)n+=chunk(o+n,"IDAT",b+4,k-4);
        at+=k+12;
    }
    if(!f)return 0;
    n+=chunk(o+n,"IEND",NULL,0);m->at=at;int w=(int)be32(f+4),h=(int)be32(f+8),x=(int)be32(f+12),y=(int)be32(f+16),top=(int)(f[20]<<8|f[21]),low=(int)(f[22]<<8|f[23]);delay=top*1000/(low?low:100);
    gd_rgba_t g={0};if(w<1||h<1||x<0||y<0||x>m->width-w||y>m->height-h||gd_rgba_decode(o,n,&g)){free(o);return 0;}
    free(o);dispose(m);remember(m,x,y,w,h,f[24]==1?2:f[24]==2?3:0);
    for(int r=0;r<h&&r<(int)g.height;r++)for(int c=0;c<w&&c<(int)g.width;c++){
        uint32_t s=pixel(g.rgba+((size_t)r*g.width+(size_t)c)*4),*t=&m->px[(size_t)(y+r)*(size_t)m->width+(size_t)(x+c)],a=255-(s>>24);
        if(!f[25]||!a){*t=s;continue;}
        if(a==255)continue;
        uint32_t v=0;for(int q=0;q<32;q+=8)v|=((s>>q&255)+((*t>>q&255)*a+127)/255)<<q;
        *t=v;
    }
    gd_rgba_free(&g);return delay<=10?100:delay;
}
static int webp_frame(struct web_moves *m){
    uint8_t *px;int time;if(!WebPAnimDecoderHasMoreFrames(m->webp)||!WebPAnimDecoderGetNext(m->webp,&px,&time))return 0;
    for(size_t i=0,n=(size_t)m->width*(size_t)m->height;i<n;i++)m->px[i]=pixel(px+i*4);
    int delay=time-m->last;m->last=time;return delay<=10?100:delay;
}
static int frame(struct web_moves *m){return m->kind==GIF?gif_frame(m):m->kind==PNG?png_frame(m):webp_frame(m);}
static void rewind_(struct web_moves *m){m->at=m->start;m->old.how=0;m->last=0;if(m->webp)WebPAnimDecoderReset(m->webp);memset(m->px,0,(size_t)m->width*(size_t)m->height*4);}
/* ---- for the page ---- */
void web_moves_free(struct web_moves *m){if(!m)return;if(m->webp)WebPAnimDecoderDelete(m->webp);free(m->before);free(m->data);free(m);}
struct web_moves *web_moves_start(const uint8_t *d,size_t n,web_image_t *i,int *drawn){ /* the first frame goes to the picture; NULL: it stands still */
    struct web_moves t={.width=i->width,.height=i->height,.size=n,.px=i->px,.loops=1,.due=INFINITY};int still=0;
    if(n>13&&!memcmp(d,"GIF8",4)){t.kind=GIF;t.start=13+(d[10]&128?3u*(2u<<(d[10]&7)):0);if((int)le16(d+6)!=i->width||(int)le16(d+8)!=i->height)return NULL;}
    else if(n>30&&!memcmp(d+8,"WEBPVP8X",8)&&d[20]&2)t.kind=WEBP;
    else if(n>57&&!memcmp(d,"\x89PNG\r\n\x1a\n",8)){size_t q=33;while(q+12<=n&&memcmp(d+q+4,"acTL",4)&&memcmp(d+q+4,"IDAT",4)){size_t z=be32(d+q);if(z>n-q-12)return NULL;q+=z+12;}if(q+20>n||memcmp(d+q+4,"acTL",4)||!be32(d+q+8))return NULL;t.kind=PNG;still=be32(d+q+8)==1;t.start=33;t.loops=(int)be32(d+q+12);}
    else return NULL;
    struct web_moves *m=malloc(sizeof(*m));if(!m)return NULL;
    *m=t;m->data=malloc(n);if(!m->data){free(m);return NULL;}
    memcpy(m->data,d,n);
    if(m->kind==WEBP){WebPData w={m->data,n};WebPAnimDecoderOptions o;WebPAnimInfo k;WebPAnimDecoderOptionsInit(&o);o.color_mode=MODE_RGBA;m->webp=WebPAnimDecoderNew(&w,&o);if(!m->webp||!WebPAnimDecoderGetInfo(m->webp,&k)||!k.frame_count||(int)k.canvas_width!=m->width||(int)k.canvas_height!=m->height){web_moves_free(m);return NULL;}still=k.frame_count==1;m->loops=(int)k.loop_count;still=k.frame_count==1;}
    if(m->kind==GIF){ /* one frame only: nothing moves */
        uint32_t *keep=malloc((size_t)m->width*(size_t)m->height*4);if(!keep){web_moves_free(m);return NULL;}
        m->px=keep;rewind_(m);int two=gif_frame(m)&&gif_frame(m);m->px=i->px;free(keep);free(m->before);m->before=NULL;if(!two){web_moves_free(m);return NULL;}
    }
    rewind_(m);m->last=0;int k=frame(m);if(drawn)*drawn=k!=0;if(!k||still){web_moves_free(m);return NULL;}
    m->frame=k;return m; /* until the first drawing it waits */
}
void web_moves_seen(struct web_moves *m,const web_node_t *n){ /* it is drawn now */
    if(m->due==INFINITY&&m->frame)m->due=web_clock()+m->frame;
    m->fresh=0;int i=0;while(i<m->count&&m->in[i]!=n)i++;
    if(!n||i==8)m->everywhere=1;else if(i==m->count)m->in[m->count++]=(web_node_t *)(uintptr_t)n;
}
double web_moves_next(const web_page_t *p){
    double t=INFINITY;for(const web_picture_t *k=p->pictures;k;k=k->next)if(k->moves&&!k->moves->fresh&&k->moves->due<t)t=k->moves->due;
    for(const web_page_t *f=p->frames;f;f=f->next_frame){double k=web_moves_next(f);if(k<t)t=k;}
    return t;
}
void web_moves_tick(web_page_t *p,double now){
    for(web_picture_t *k=p->pictures;k;k=k->next){
        struct web_moves *m=k->moves;if(!m||m->fresh||m->due>now)continue;
        int ms=frame(m);
        if(!ms){m->round++;if(m->loops&&m->round>=m->loops){m->due=INFINITY;m->frame=0;continue;}rewind_(m);ms=frame(m);if(!ms){m->due=INFINITY;m->frame=0;continue;}}
        m->due=m->due+ms<now?now+ms:m->due+ms;m->fresh=1;if(k->image->half){web_image_free(k->image->half);free(k->image->half);k->image->half=NULL;}
        if(m->everywhere||p->up)web_page_dirty(p,WEB_DIRTY_PAINT);else p->dirty|=WEB_DIRTY_VIDEO;
    }
    for(web_page_t *f=p->frames;f;f=f->next_frame)web_moves_tick(f,now);
}
int web_moves_area(web_page_t *p,web_rect_t *o,int any){ /* grows by what has to be drawn again */
    for(web_picture_t *k=p->pictures;k;k=k->next){
        struct web_moves *m=k->moves;if(!m||!m->fresh)continue;
        m->fresh=0;int shown=0;
        for(int i=0;i<m->count;i++){
            web_rect_t r;if(!web_connected(p,m->in[i])||!web_page_rect(p,m->in[i],&r)||r.x>p->width||r.y>p->height||r.x+r.w<0||r.y+r.h<0)continue;
            shown=1;float x1=any?fmaxf(o->x+o->w,r.x+r.w):r.x+r.w,y1=any?fmaxf(o->y+o->h,r.y+r.h):r.y+r.h;if(!any||r.x<o->x)o->x=r.x;if(!any||r.y<o->y)o->y=r.y;o->w=x1-o->x;o->h=y1-o->y;any=1;
        }
        if(!shown){m->due=INFINITY;m->count=0;} /* out of sight: until it is drawn again */
    }
    return any;
}
