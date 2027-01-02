/* <video> and <audio>: brings the bytes to the player of media/ and its
 * pictures to the page. What an element does is in script/js/media.js.
 * Interface: page.h. */
#include "page.h"
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BLOCK 65536u
#define KEEP (96u<<20) /* of a file in memory */
#define AHEAD (24u<<20) /* more than this before the reader isn't asked for */
#define NEAR (1u<<20) /* what is so close is waited for, not asked for anew */
struct web_video {
    web_video_t *next; web_page_t *page; web_node_t *node; const web_media_api_t *api; web_media_t *m; web_surface_t frame,whole; int shown,readable,full,cors,posted; double due; web_media_range_t last;
    char *url; web_fetch_t *fetch; web_media_range_t none;
    /* the file; the player's thread reads, the page's thread writes */
    pthread_mutex_t lock; pthread_cond_t cond; uint8_t **block; uint32_t *fill; size_t blocks,bytes; int64_t size; uint64_t reader,at,wanted; int stopped,failed,known,ranges,wants,asked; /* at: where the next bytes of the load go; wants: `wanted` has to be asked for */
};
static __thread web_video_t *videos; /* of this thread */
static pthread_once_t once=PTHREAD_ONCE_INIT; static const web_media_api_t *player;
static void find(void){void *l=dlopen("libwebmedia.so",RTLD_NOW|RTLD_LOCAL);const web_media_api_t *(*f)(void)=l?(const web_media_api_t *(*)(void))dlsym(l,"web_media_api"):NULL;if(f)player=f();}
const web_media_api_t *web_media_player(void){pthread_once(&once,find);return player;}
static int alive(const web_video_t *v){for(const web_video_t *k=videos;k;k=k->next)if(k==v)return 1;return 0;}
/* ---- the file ---- */
static void ask(web_video_t *v);
static void arrived(void *x,web_fetch_t *f,int event){
    web_video_t *v=x;
    if(event==WEB_LOAD_HEAD){
        int ok=f->status==200||f->status==206;if(ok&&v->cors>=0&&!web_page_cors(v->page,f,v->cors)){ok=0;web_page_log(v->page,"error","The server doesn't let this page use %s",v->url);}
        pthread_mutex_lock(&v->lock);
        if(!ok)v->failed=1;
        else{
            char *r=web_fetch_header(f,"content-range"),*n=web_fetch_header(f,"content-length"),*t=r?strchr(r,'/'):NULL;
            if(f->status==206){v->ranges=1;if(t&&t[1]!='*')v->size=strtoll(t+1,NULL,10);}
            else{v->at=0;if(n)v->size=strtoll(n,NULL,10);char *a=web_fetch_header(f,"accept-ranges");v->ranges=(a&&!strcmp(a,"bytes")&&v->size>0)?1:2;free(a);}
            free(r);free(n);v->known=1;
        }
        pthread_cond_broadcast(&v->cond);pthread_mutex_unlock(&v->lock);return;
    }
    pthread_mutex_lock(&v->lock);const uint8_t *d=(const uint8_t *)f->body;size_t n=f->size;
    while(n&&!v->failed){
        size_t i=(size_t)(v->at/BLOCK),o=(size_t)(v->at%BLOCK),c=BLOCK-o<n?BLOCK-o:n;
        if(i>=v->blocks){size_t k=i*2+16;void *a=realloc(v->block,k*sizeof(*v->block));if(a)v->block=a;void *b=a?realloc(v->fill,k*sizeof(*v->fill)):NULL;if(!b){v->failed=1;break;}v->fill=b;memset(v->block+v->blocks,0,(k-v->blocks)*sizeof(*v->block));memset(v->fill+v->blocks,0,(k-v->blocks)*sizeof(*v->fill));v->blocks=k;}
        if(!v->block[i]){v->block[i]=malloc(BLOCK);if(!v->block[i]){v->failed=1;break;}v->bytes+=BLOCK;v->fill[i]=0;}
        if(v->fill[i]>=o&&v->fill[i]<o+c){memcpy(v->block[i]+o,d,c);v->fill[i]=(uint32_t)(o+c);}
        d+=c;n-=c;v->at+=c;
    }
    if(v->bytes>KEEP&&v->ranges==1){ /* what is far from the reader goes */
        size_t r=(size_t)(v->reader/BLOCK);for(size_t i=4;i<v->blocks&&v->bytes>KEEP;i++)if(v->block[i]&&(i+64<r||i>r+AHEAD/BLOCK*2)){free(v->block[i]);v->block[i]=NULL;v->fill[i]=0;v->bytes-=BLOCK;}
    }
    int stop=event==WEB_LOAD_DATA&&v->ranges==1&&v->at>v->reader+AHEAD;
    if(event==WEB_LOAD_DONE){
        v->fetch=NULL;if(f->error[0]&&!f->status)v->failed=1;
        else if(v->size<0&&!v->failed)v->size=(int64_t)v->at;
        else if(v->ranges==2&&v->at<(uint64_t)v->size)v->size=(int64_t)v->at; /* it was cut off */
        v->known=1;
    }
    pthread_cond_broadcast(&v->cond);pthread_mutex_unlock(&v->lock);
    if(stop){web_fetch_cancel(v->fetch);v->fetch=NULL;}
}
static void request(web_video_t *v,uint64_t at){
    if(v->fetch){web_fetch_cancel(v->fetch);v->fetch=NULL;}
    at-=at%BLOCK;char h[96];snprintf(h,sizeof(h),"Range: bytes=%llu-\nAccept-Encoding: identity\n",(unsigned long long)at);
    web_load_request_t r={.url=v->url,.headers=h,.stream=1,.no_cache=1};pthread_mutex_lock(&v->lock);v->at=at;pthread_mutex_unlock(&v->lock);
    v->fetch=v->cors>=0?web_page_fetch_cors(v->page,&r,WEB_FOR_MEDIA,arrived,v,v->cors):web_page_fetch(v->page,&r,WEB_FOR_MEDIA,arrived,v);
    if(!v->fetch){pthread_mutex_lock(&v->lock);v->failed=1;pthread_cond_broadcast(&v->cond);pthread_mutex_unlock(&v->lock);}
}
static void ask(web_video_t *v){
    pthread_mutex_lock(&v->lock);int go=v->wants&&!v->stopped;uint64_t at=v->wanted;v->wants=0;pthread_mutex_unlock(&v->lock);if(go)request(v,at);
}
static void post(web_video_t *);
static int have(const web_video_t *v,uint64_t at){size_t i=(size_t)(at/BLOCK);return i<v->blocks&&v->block[i]&&v->fill[i]>at%BLOCK;}
static void want(web_video_t *v,uint64_t at){ /* with the lock: unless it is on its way */
    int coming=__atomic_load_n(&v->fetch,__ATOMIC_RELAXED)!=NULL||v->wants;uint64_t from=v->wants?v->wanted:v->at;
    if(coming&&((from<=at+BLOCK&&at<from+NEAR)||(v->ranges==2||(!v->known&&!v->wants))))return;
    if(v->ranges==2)return;
    v->wanted=at;v->wants=1;post(v);
}
static long read_at(void *x,uint64_t at,void *to,size_t n){
    web_video_t *v=x;long r=-1;pthread_mutex_lock(&v->lock);v->reader=at;
    while(!v->stopped){
        if(v->size>=0&&v->known&&at>=(uint64_t)v->size){r=0;break;}
        if(have(v,at)){
            size_t i=(size_t)(at/BLOCK),o=(size_t)(at%BLOCK),c=v->fill[i]-o;if(c>n)c=n;
            memcpy(to,v->block[i]+o,c);r=(long)c;
            if(v->ranges==1&&!v->fetch){uint64_t k=at-o;while(k<at+AHEAD/3&&have(v,k)&&v->fill[k/BLOCK]==BLOCK)k+=BLOCK;if(k<at+AHEAD/3&&k<(uint64_t)v->size&&!(have(v,k)&&k+v->fill[k/BLOCK]>=(uint64_t)v->size))want(v,k);}
            break;
        }
        if(v->failed)break;
        want(v,at);pthread_cond_wait(&v->cond,&v->lock);
    }
    pthread_mutex_unlock(&v->lock);return r;
}
static int64_t size_of(void *x){web_video_t *v=x;pthread_mutex_lock(&v->lock);while(!v->known&&!v->failed&&!v->stopped)pthread_cond_wait(&v->cond,&v->lock);int64_t n=v->ranges==2&&!have(v,0)&&v->size<0?-1:v->size;pthread_mutex_unlock(&v->lock);return n;}
static void stop(void *x){web_video_t *v=x;pthread_mutex_lock(&v->lock);v->stopped=1;pthread_cond_broadcast(&v->cond);pthread_mutex_unlock(&v->lock);}
/* ---- between the threads ---- */
static void look(void *x){
    web_video_t *v=x;if(!alive(v))return;
    __atomic_store_n(&v->posted,0,__ATOMIC_RELEASE);ask(v);v->due=0;web_event(v->page,v->node,"-media",0);
}
static void post(web_video_t *v){if(!__atomic_exchange_n(&v->posted,1,__ATOMIC_ACQ_REL))web_view_post(v->page->view,look,v);}
static void told(void *x){post(x);}
double web_videos_next(void){double d=INFINITY;for(const web_video_t *v=videos;v;v=v->next)if(v->due<d)d=v->due;return d;}
void web_videos_tick(double now){
    for(web_video_t *v=videos;v;v=v->next){
        if(v->due>now)continue;
        web_media_picture_t k;int got=v->api->picture(v->m,&k);double n=v->api->next(v->m);v->due=n==INFINITY?INFINITY:web_clock()+n;
        if(got!=2)continue;
        v->frame=(web_surface_t){.width=k.width,.height=k.height,.stride=k.width,.px=(uint32_t *)(uintptr_t)k.px};
        if(!v->shown){v->shown=1;web_page_dirty(v->page,WEB_DIRTY_BOXES|WEB_DIRTY_PAINT);web_event(v->page,v->node,"-media",0);} /* it may have another size than the poster */
        else if(v->page->up)web_page_dirty(v->page,WEB_DIRTY_PAINT);
        else v->page->dirty|=WEB_DIRTY_VIDEO;
        web_event(v->page,v->node,"-media-picture",0);if(!alive(v))return;
    }
}
int web_videos_area(web_page_t *p,web_rect_t *o){ /* where they are on the page */
    int any=0;float x0=0,y0=0,x1=0,y1=0;
    for(const web_video_t *v=videos;v;v=v->next){web_rect_t r;if(v->page!=p||!v->shown||!web_page_rect(p,v->node,&r))continue;if(!any||r.x<x0)x0=r.x;if(!any||r.y<y0)y0=r.y;if(!any||r.x+r.w>x1)x1=r.x+r.w;if(!any||r.y+r.h>y1)y1=r.y+r.h;any=1;}
    if(any)*o=(web_rect_t){x0,y0,x1-x0,y1-y0};
    return any;
}
/* ---- for the element ---- */
web_video_t *web_video_open(web_page_t *p,web_node_t *n,const char *url,int cors){
    web_extra_t *e=web_extra(n);const web_media_api_t *api=web_media_player();if(!e||!api)return NULL;
    web_video_close(n);web_video_t *v=calloc(1,sizeof(*v));if(!v)return NULL;
    v->page=p;v->node=n;v->api=api;v->size=-1;v->due=INFINITY;v->cors=cors;pthread_mutex_init(&v->lock,NULL);pthread_cond_init(&v->cond,NULL);v->next=videos;videos=v;e->video=v;
    web_media_source_t s={.ctx=v,.told=told};
    if(url){v->url=strdup(url);v->readable=cors>=0||web_page_same_origin(p,url);s.read=read_at;s.size=size_of;s.stop=stop;if(web_page_may(p,WEB_FOR_MEDIA,url,n))request(v,0);else v->failed=1;}else v->readable=1;
    v->m=api->open(&s);if(!v->m){web_video_close(n);return NULL;}
    return v;
}
void web_video_close(web_node_t *n){
    web_extra_t *e=web_extra_of(n);web_video_t *v=e?e->video:NULL;if(!v)return;
    if(v->fetch)web_fetch_cancel(v->fetch);
    v->fetch=NULL;if(v->m)v->api->close(v->m);
    e->video=NULL;web_video_t **k=&videos;while(*k&&*k!=v)k=&(*k)->next;if(*k)*k=v->next;
    for(size_t i=0;i<v->blocks;i++)free(v->block[i]);
    free(v->block);free(v->fill);free(v->url);if(v->whole.px)web_surface_free(&v->whole);pthread_mutex_destroy(&v->lock);pthread_cond_destroy(&v->cond);web_page_dirty(v->page,WEB_DIRTY_BOXES|WEB_DIRTY_PAINT);free(v);
}
void web_videos_leave(web_page_t *p){for(web_video_t *v=videos,*n;v;v=n){n=v->next;if(v->page==p)web_video_close(v->node);}}
web_media_t *web_video_player(web_video_t *v,const web_media_api_t **api){*api=v->api;return v->m;}
int web_video_loading(const web_video_t *v){return v->fetch!=NULL;}
double web_video_loaded(web_video_t *v){pthread_mutex_lock(&v->lock);double k=v->size>0?(double)v->bytes/(double)v->size:0;pthread_mutex_unlock(&v->lock);return k;}
int web_video_size(web_video_t *v,float *w,float *h){web_media_state_t s;v->api->state(v->m,&s);if(s.width<1||s.height<1)return 0;*w=(float)s.width;*h=(float)s.height;return 1;}
web_surface_t *web_video_frame(web_video_t *v,int w,int h){if(w>0&&!v->full)v->api->fit(v->m,w,h);return v->shown&&v->frame.px?&v->frame:NULL;}
int web_video_readable(const web_video_t *v){return v->readable;}
web_surface_t *web_video_whole(web_video_t *v){ /* for a canvas, which counts in pixels of the file */
    float w,h;if(!v->shown||!v->frame.px)return NULL;
    if(!v->full){v->full=1;v->api->fit(v->m,1<<15,1<<15);}
    if(!web_video_size(v,&w,&h)||(v->frame.width==(int)w&&v->frame.height==(int)h))return &v->frame;
    if(v->whole.width!=(int)w||v->whole.height!=(int)h){if(v->whole.px)web_surface_free(&v->whole);if(!web_surface_init(&v->whole,(int)w,(int)h))return NULL;}
    for(int y=0;y<v->whole.height;y++){const uint32_t *s=v->frame.px+(size_t)((int64_t)y*v->frame.height/v->whole.height)*(size_t)v->frame.stride;uint32_t *d=v->whole.px+(size_t)y*(size_t)v->whole.stride;for(int x=0;x<v->whole.width;x++)d[x]=s[(int64_t)x*v->frame.width/v->whole.width];}
    return &v->whole;
}
