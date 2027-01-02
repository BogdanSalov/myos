/* What a page loads: requests with its policy, style sheets with their
 * imports, pictures, fonts. Interface: page.h. */
#include "page.h"
#include <gd_rgba.h>
#include <lexbor/encoding/encoding.h>
#include <lexbor/html/encoding.h>
#include <mbedtls/base64.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---- requests ---- */
typedef struct { web_view_t *v; web_load_t *load; web_fetch_t *f; char *data; size_t size; int event; } note_t;
/* How many answers are still to come to each view: web_view_destroy() waits for them. */
typedef struct counter { struct counter *next; web_view_t *v; int n; } counter_t;
static counter_t *counters;static pthread_mutex_t counters_lock=PTHREAD_MUTEX_INITIALIZER;
static int count(web_view_t *v,int d){
    pthread_mutex_lock(&counters_lock);counter_t **p=&counters;while(*p&&(*p)->v!=v)p=&(*p)->next;
    if(!*p&&d>0){*p=calloc(1,sizeof(**p));if(*p)(*p)->v=v;}
    int n=0;if(*p){n=(*p)->n+=d;if(!n){counter_t *k=*p;*p=k->next;free(k);}}
    pthread_mutex_unlock(&counters_lock);return n;
}
int web_view_loads_left(web_view_t *v);
int web_view_loads_left(web_view_t *v){return count(v,0);}
static void unlink_fetch(web_fetch_t *f){if(f->back){*f->back=f->next;if(f->next)f->next->back=f->back;f->back=NULL;f->next=NULL;}}
static void fetch_end(web_fetch_t *f){unlink_fetch(f);if(f->load)web_load_free(f->load);free(f->own);free(f);}
static void deliver(void *ctx){ /* on the thread of the page */
    note_t *n=ctx;web_fetch_t *f=n->f;web_load_t *l=f->load;int event=n->event;
    if(f->page&&f->fn){
        f->url=l->url;f->status=l->status;f->headers=l->headers;f->body=event==WEB_LOAD_DATA?n->data:l->body;f->size=event==WEB_LOAD_DATA?n->size:l->size;memcpy(f->error,l->error,sizeof(f->error));
        if(event==WEB_LOAD_DONE){unlink_fetch(f);if(!l->status){f->page->failed_loads++;}}
        f->fn(f->ctx,f,event);
    }
    if(event==WEB_LOAD_DONE){count(n->v,-1);fetch_end(f);}
    free(n->data);free(n);
}
static void arrived(void *ctx,web_load_t *l,int event){ /* on the network thread */
    web_view_t *v=ctx;note_t *n;while(!(n=calloc(1,sizeof(*n))))sched_yield();
    n->v=v;n->f=l->user;n->event=event;if(event==WEB_LOAD_DATA&&l->size){n->data=malloc(l->size);if(n->data){memcpy(n->data,l->body,l->size);n->size=l->size;}}
    /* The structure of the request is filled in before web_page_fetch() returns; the page looks at it later than that. */
    web_view_post(v,deliver,n);
}
static void own_done(void *ctx){void **a=ctx;web_fetch_t *f=a[0];count(a[1],-1);free(a);if(f->page&&f->fn){unlink_fetch(f);if(!f->status)f->page->failed_loads++;f->fn(f->ctx,f,WEB_LOAD_HEAD);if(f->fn)f->fn(f->ctx,f,WEB_LOAD_DONE);}free((char *)(uintptr_t)f->body);free((char *)(uintptr_t)f->headers);free((char *)(uintptr_t)f->url);unlink_fetch(f);free(f);}
uint8_t *web_decode_base64(const char *s,size_t n,size_t *out){
    uint8_t *o=malloc(n*3/4+4);if(!o)return NULL;
    uint32_t v=0;int bits=0;size_t k=0;
    for(size_t i=0;i<n;i++){
        int c=(unsigned char)s[i],x=c>='A'&&c<='Z'?c-'A':c>='a'&&c<='z'?c-'a'+26:c>='0'&&c<='9'?c-'0'+52:c=='+'||c=='-'?62:c=='/'||c=='_'?63:-1;
        if(x<0){if(c=='='||c<=' ')continue;if(c=='%')continue;free(o);return NULL;}
        v=v<<6|(uint32_t)x;bits+=6;if(bits>=8){bits-=8;o[k++]=(uint8_t)(v>>bits);}
    }
    o[k]=0;*out=k;return o;
}
static int hex(int c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:-1;}
static void unescape(char *s,size_t *n){size_t k=0;for(size_t i=0;i<*n;i++){if(s[i]=='%'&&i+2<*n&&hex(s[i+1])>=0&&hex(s[i+2])>=0){s[k++]=(char)(hex(s[i+1])<<4|hex(s[i+2]));i+=2;}else s[k++]=s[i];}s[k]=0;*n=k;}
char *web_data_url(const char *url,size_t *size,char **kind){ /* data:[type][;base64],... */
    const char *c=strchr(url,','),*end=url+strcspn(url,"#");if(!c)return NULL;
    size_t n=c<end?(size_t)(end-c-1):0;char *type=strndup(url+5,(size_t)(c-url-5)),*body=type?malloc(n+1):NULL;if(!body){free(type);return NULL;}
    char *b=strcasestr(type,";base64");int base64=b&&!b[7];if(base64)*b=0;
    memcpy(body,c+1,n);body[n]=0;unescape(body,&n);if(base64){size_t k=0;char *q=(char *)web_decode_base64(body,n,&k);free(body);body=q;n=k;}
    *size=n;*kind=type;return body;
}
static const char *type_of(const char *path){
    static const char *const t[][2]={{"html","text/html"},{"htm","text/html"},{"xhtml","application/xhtml+xml"},{"css","text/css"},{"js","text/javascript"},{"mjs","text/javascript"},{"json","application/json"},{"svg","image/svg+xml"},{"png","image/png"},{"jpg","image/jpeg"},{"jpeg","image/jpeg"},{"gif","image/gif"},{"mp4","video/mp4"},{"m4v","video/mp4"},{"mov","video/quicktime"},{"webm","video/webm"},{"mkv","video/x-matroska"},{"ogv","video/ogg"},{"mp3","audio/mpeg"},{"m4a","audio/mp4"},{"ogg","audio/ogg"},{"opus","audio/ogg"},{"wav","audio/wav"},{"flac","audio/flac"},{"vtt","text/vtt"},{"webp","image/webp"},{"bmp","image/bmp"},{"woff","font/woff"},{"woff2","font/woff2"},{"ttf","font/ttf"},{"txt","text/plain"},{"c","text/plain"},{"h","text/plain"},{"md","text/plain"},{"log","text/plain"},{"wasm","application/wasm"},{"mp4","video/mp4"},{"webm","video/webm"},{"mp3","audio/mpeg"}};
    const char *dot=strrchr(path,'.');if(dot)for(size_t i=0;i<sizeof(t)/sizeof(*t);i++)if(!strcasecmp(dot+1,t[i][0]))return t[i][1];
    return dot&&!strchr(dot,'/')?"application/octet-stream":"text/plain";
}
static void file_url(web_fetch_t *f,const char *url){
    web_url_parts_t u;if(web_url_split(url,&u))return;
    size_t n=strlen(u.pathname);unescape(u.pathname,&n);FILE *i=fopen(u.pathname,"rb");char *b=NULL;size_t used=0,cap=0;
    if(i){
        for(;;){if(used+65537>cap){size_t c=cap?cap*2:65537*2;char *q=c>(256u<<20)?NULL:realloc(b,c);if(!q){free(b);b=NULL;break;}b=q;cap=c;}size_t k=fread(b+used,1,65536,i);used+=k;if(k<65536)break;}
        if(ferror(i)){free(b);b=NULL;}
        fclose(i);if(b){b[used]=0;char *h=NULL;if(asprintf(&h,"content-type: %s\n",type_of(u.pathname))>0){f->headers=h;f->body=b;f->size=used;f->status=200;b=NULL;}}free(b);
    }
    if(!f->status)snprintf(f->error,sizeof(f->error),"The file can't be read");
    web_url_parts_free(&u);
}
int web_page_may(web_page_t *p,int kind,const char *url,const web_node_t *n){
    static const int kinds[]={-1,CSP_STYLE,CSP_SCRIPT,CSP_IMAGE,CSP_FONT,CSP_CONNECT,CSP_MEDIA};
    if(kind==WEB_FOR_PAGE)return 1;
    char *nonce=n?web_attr(n,"nonce"):NULL,*sri=n?web_attr(n,"integrity"):NULL;web_csp_ask_t a={.url=url,.nonce=nonce,.integrity=sri,.dynamic=n&&!(web_extra_of(n)&&web_extra_of(n)->parsed)};
    int ok=web_csp_allow(&p->csp,(web_csp_kind_t)kinds[kind],p->url,&a);free(nonce);free(sri);if(ok&&!web_url_is(url,"blob")&&!web_url_is(url,"data"))return 1;
    if(!ok)web_page_log(p,"warning","The policy of the page blocks %.200s",url);
    return ok;
}
web_fetch_t *web_page_fetch(web_page_t *p,const web_load_request_t *r,int kind,web_fetch_fn fn,void *ctx){
    web_fetch_t *f=calloc(1,sizeof(*f));if(!f)return NULL;
    web_page_t *top=p;while(top->up)top=top->up;
    f->page=p;f->fn=fn;f->ctx=ctx;f->kind=kind;f->next=p->fetches;if(f->next)f->next->back=&f->next;f->back=&p->fetches;p->fetches=f;
    int web=web_url_is(r->url,"http")||web_url_is(r->url,"https");char *blob=NULL;
    if(!web){
        f->url=strdup(r->url);size_t n=0;char *type=NULL;
        if(web_url_is(r->url,"file")&&(kind==WEB_FOR_PAGE||p->local))file_url(f,r->url);
        else if((blob=web_url_is(r->url,"blob")?web_script_blob(p,r->url,&n,&type):web_url_is(r->url,"data")?web_data_url(r->url,&n,&type):NULL)){char *h=NULL;if(asprintf(&h,"content-type: %s\ncontent-length: %zu\n",type&&*type&&*type!=';'?type:web_url_is(r->url,"data")?"text/plain;charset=US-ASCII":"",n)>0)f->headers=h;f->body=blob;f->size=n;f->status=200;free(type);}
        if(!f->status&&!f->error[0])snprintf(f->error,sizeof(f->error),"This kind of address isn't supported");
        void **a=malloc(2*sizeof(*a));if(a){a[0]=f;a[1]=p->view;count(p->view,1);web_view_post(p->view,own_done,a);}return f;
    }
    web_load_request_t q=*r;char *url=NULL,*headers=NULL;
    if(kind!=WEB_FOR_PAGE){ /* an old address in a secure page is asked for in the secure way */
        if(web_url_is(p->url,"https")&&web_url_is(r->url,"http")&&asprintf(&url,"https%s",r->url+4)>0)q.url=url;
        q.top=top->url;
    }else q.top=p->up?top->url:q.url;
    if(!q.referrer&&kind!=WEB_FOR_PAGE)q.referrer=web_url_is(p->url,"http")||web_url_is(p->url,"https")?p->url:NULL;
    static const char *const accept[]={"text/html,application/xhtml+xml,application/xml;q=0.9,image/webp,*/*;q=0.8","text/css,*/*;q=0.1","*/*","image/webp,image/png,image/svg+xml,image/*;q=0.8,*/*;q=0.5","*/*","*/*","*/*"},*const dest[]={"document","style","script","image","font","empty","video"};
    const char *site=kind==WEB_FOR_PAGE?(!q.referrer?"none":web_url_same_origin(q.referrer,q.url)?"same-origin":web_url_same_site(q.referrer,q.url)?"same-site":"cross-site"):web_url_same_origin(p->url,q.url)?"same-origin":web_url_same_site(p->url,q.url)?"same-site":"cross-site";
    const web_page_t *from=web_view_page(p->view);int user=kind==WEB_FOR_PAGE&&!p->up&&(!q.referrer||(from&&from->activated)); /* typed, or after a click in the page before */
    if(asprintf(&headers,"%s%s%s%s%sSec-Fetch-Dest: %s\nSec-Fetch-Mode: %s\nSec-Fetch-Site: %s\n%s%s",r->headers?r->headers:"",r->headers&&strcasestr(r->headers,"accept:")?"":"Accept: ",r->headers&&strcasestr(r->headers,"accept:")?"":accept[kind],r->headers&&strcasestr(r->headers,"accept:")?"":"\n","",
        kind==WEB_FOR_PAGE&&p->up?"iframe":dest[kind],kind==WEB_FOR_PAGE?"navigate":kind==WEB_FOR_FONT||kind==WEB_FOR_FETCH||r->cors?"cors":"no-cors",site,kind==WEB_FOR_PAGE?"Upgrade-Insecure-Requests: 1\n":"",user?"Sec-Fetch-User: ?1\n":"")>0)q.headers=headers;
    count(p->view,1);f->load=web_loader_start(p->engine->loader,&q,arrived,p->view,f);free(url);free(headers);
    if(!f->load){count(p->view,-1);unlink_fetch(f);free(f);return NULL;}
    return f;
}
/* ---- CORS ---- */
char *web_page_origin(const web_page_t *p){ /* "null": a page without one */
    if(p->worker&&p->worker->origin)return strdup(p->worker->origin);
    if(!p->opaque)for(const web_page_t *k=p;k;k=k->up){web_url_parts_t u;if(web_url_is(k->url,"about"))continue;if(web_url_split(k->url,&u))break;char *o=strdup(u.origin);web_url_parts_free(&u);return o;}
    return strdup("null");
}
int web_page_same_origin(const web_page_t *p,const char *url){
    if(web_url_is(url,"data")||web_url_is(url,"blob"))return 1;
    if(web_url_is(url,"file"))return p->local;
    char *mine=web_page_origin(p);web_url_parts_t u;int same=mine&&!web_url_split(url,&u);if(same){same=strcmp(mine,"null")&&!strcmp(mine,u.origin);web_url_parts_free(&u);}
    free(mine);return same;
}
web_fetch_t *web_page_fetch_cors(web_page_t *p,const web_load_request_t *r,int kind,web_fetch_fn fn,void *ctx,int credentials){
    web_load_request_t q=*r;q.cors=1;int same=web_page_same_origin(p,r->url);char *origin=web_page_origin(p),*h=NULL;
    if(origin&&(!same||(r->method&&strcmp(r->method,"GET")&&strcmp(r->method,"HEAD")))&&asprintf(&h,"%sOrigin: %s\n",r->headers?r->headers:"",origin)>0)q.headers=h;
    if(credentials<0||(!same&&credentials<1))q.no_cookies=1;
    web_fetch_t *f=web_page_fetch(p,&q,kind,fn,ctx);free(h);free(origin);return f;
}
int web_page_cors(web_page_t *p,const web_fetch_t *f,int credentials){
    if(web_page_same_origin(p,f->url))return 1;
    char *a=web_fetch_header(f,"access-control-allow-origin"),*c=credentials>0?web_fetch_header(f,"access-control-allow-credentials"):NULL,*o=web_page_origin(p);
    int ok=a&&o&&((!strcmp(a,"*")&&credentials<1)||!strcmp(a,o))&&(credentials<1||(c&&!strcmp(c,"true")));free(a);free(c);free(o);return ok;
}
static int cors_of(const web_node_t *n){return !n||!web_has(n,"crossorigin")?-1:web_attr_is(n,"crossorigin","use-credentials");}
web_fetch_t *web_page_fetch_of(web_page_t *p,const web_node_t *n,const char *url,int kind,web_fetch_fn fn,void *ctx){web_load_request_t r={.url=url};int c=cors_of(n);return c<0?web_page_fetch(p,&r,kind,fn,ctx):web_page_fetch_cors(p,&r,kind,fn,ctx,c);}
int web_page_cors_of(web_page_t *p,const web_node_t *n,const web_fetch_t *f){int c=cors_of(n);return c<0||web_page_cors(p,f,c);}
void web_fetch_cancel(web_fetch_t *f){if(!f)return;unlink_fetch(f);f->page=NULL;f->fn=NULL;if(f->load)web_load_cancel(f->load);}
char *web_fetch_header(const web_fetch_t *f,const char *name){web_load_t l={.headers=(char *)(uintptr_t)f->headers};return web_load_header(&l,name);}

/* ---- text ---- */
static const lxb_encoding_data_t *encoding(const char *s,size_t n){
    while(n&&((unsigned char)*s<=' '||*s=='"'||*s=='\'')){s++;n--;}
    size_t k=0;while(k<n&&(unsigned char)s[k]>' '&&s[k]!=';'&&s[k]!='"'&&s[k]!='\'')k++;
    return k?lxb_encoding_data_by_pre_name((const lxb_char_t *)s,k):NULL;
}
char *web_decode_text(const char *s,size_t n,const char *type,const char *other,size_t *out){
    const lxb_encoding_data_t *e=NULL;const unsigned char *u=(const unsigned char *)s;
    if(n>=3&&u[0]==0xef&&u[1]==0xbb&&u[2]==0xbf){s+=3;n-=3;e=lxb_encoding_data(LXB_ENCODING_UTF_8);}
    else if(n>=2&&u[0]==0xff&&u[1]==0xfe){s+=2;n-=2;e=lxb_encoding_data(LXB_ENCODING_UTF_16LE);}
    else if(n>=2&&u[0]==0xfe&&u[1]==0xff){s+=2;n-=2;e=lxb_encoding_data(LXB_ENCODING_UTF_16BE);}
    const char *c=type?strcasestr(type,"charset="):NULL;if(!e&&c)e=encoding(c+8,strlen(c+8));
    if(!e&&other&&!strcmp(other,"<meta>")){
        lxb_html_encoding_t h;if(!lxb_html_encoding_init(&h)){
            size_t m=n<4096?n:4096;if(!lxb_html_encoding_determine(&h,(const lxb_char_t *)s,(const lxb_char_t *)s+m)){lxb_html_encoding_entry_t *k=lxb_html_encoding_meta_entry(&h,0);if(k){e=encoding((const char *)k->name,(size_t)(k->end-k->name));if(e&&(e->encoding==LXB_ENCODING_UTF_16LE||e->encoding==LXB_ENCODING_UTF_16BE))e=lxb_encoding_data(LXB_ENCODING_UTF_8);}}
            lxb_html_encoding_destroy(&h,false);
        }
    }else if(!e&&other)e=encoding(other,strlen(other));
    if(e&&e->encoding!=LXB_ENCODING_UTF_8&&e->encoding!=LXB_ENCODING_DEFAULT){
        lxb_encoding_decode_t d;lxb_codepoint_t cp[1024];char *o=NULL;size_t used=0,cap=0;if(lxb_encoding_decode_init(&d,e,cp,1024))return NULL;
        lxb_encoding_decode_replace_set(&d,LXB_ENCODING_REPLACEMENT_BUFFER,LXB_ENCODING_REPLACEMENT_BUFFER_LEN);const lxb_char_t *p=(const lxb_char_t *)s,*end=p+n;lxb_status_t st=LXB_STATUS_OK;
        do{
            st=e->decode(&d,&p,end);if(p>=end&&st!=LXB_STATUS_SMALL_BUFFER)lxb_encoding_decode_finish(&d);
            size_t k=lxb_encoding_decode_buf_used(&d);if(used+k*4+1>cap){cap=(used+k*4+1)*2;char *q=realloc(o,cap);if(!q){free(o);return NULL;}o=q;}
            for(size_t i=0;i<k;i++){uint32_t x=cp[i];if(x<0x80)o[used++]=(char)x;else if(x<0x800){o[used++]=(char)(0xc0|x>>6);o[used++]=(char)(0x80|(x&63));}else if(x<0x10000){o[used++]=(char)(0xe0|x>>12);o[used++]=(char)(0x80|(x>>6&63));o[used++]=(char)(0x80|(x&63));}else{o[used++]=(char)(0xf0|x>>18);o[used++]=(char)(0x80|(x>>12&63));o[used++]=(char)(0x80|(x>>6&63));o[used++]=(char)(0x80|(x&63));}}
            lxb_encoding_decode_buf_used_set(&d,0);
        }while(st==LXB_STATUS_SMALL_BUFFER);
        if(!o)o=malloc(1);if(o)o[used]=0;
        *out=used;return o;
    }
    /* UTF-8: wrong bytes become U+FFFD */
    size_t bad=0;const unsigned char *p=(const unsigned char *)s;
#define STEP(i,len) do{unsigned char x=p[i];size_t want=x<0x80?1:x>=0xc2&&x<0xe0?2:x>=0xe0&&x<0xf0?3:x>=0xf0&&x<0xf5?4:0;len=want&&i+want<=n?want:0;for(size_t q=1;q<len;q++)if((p[i+q]&0xc0)!=0x80){len=0;break;}if(len==3&&((x==0xe0&&p[i+1]<0xa0)||(x==0xed&&p[i+1]>=0xa0)))len=0;if(len==4&&((x==0xf0&&p[i+1]<0x90)||(x==0xf4&&p[i+1]>=0x90)))len=0;}while(0)
    for(size_t i=0;i<n;){if(p[i]<0x80){i++;continue;}size_t l;STEP(i,l);if(!l){bad++;i++;}else i+=l;}
    char *o=malloc(n+bad*2+1);if(!o)return NULL;
    if(!bad){memcpy(o,s,n);o[n]=0;*out=n;return o;}
    size_t k=0;for(size_t i=0;i<n;){size_t l;STEP(i,l);if(l){memcpy(o+k,s+i,l);k+=l;i+=l;}else{memcpy(o+k,"\xef\xbf\xbd",3);k+=3;i++;}}
#undef STEP
    o[k]=0;*out=k;return o;
}

/* ---- style sheets ---- */
static css_cond_t *media_cond(const char *text){if(!text||!*text)return NULL;css_cond_t *c=calloc(1,sizeof(*c)+strlen(text)+1);if(c){char *t=(char *)(c+1);strcpy(t,text);c->text=t;c->length=strlen(t);}return c;}
static void discard(web_page_t *p,css_sheet_t *s){if(!s)return;struct web_trash *t=malloc(sizeof(*t));if(!t)return;t->sheet=s;t->next=p->trash;p->trash=t;}
static void sheet_wait(web_page_t *p,web_sheet_t *s,int on){
    if(on==s->blocking)return;
    s->blocking=(uint8_t)on;p->waiting_sheets+=on?1:-1;if(!on&&p->parser)web_parser_go(p);
}
static void sheet_free(web_page_t *p,web_sheet_t *s){
    for(web_sheet_t *k=s->imports,*n;k;k=n){n=k->next;sheet_free(p,k);}
    web_fetch_cancel(s->fetch);if(s->blocking){s->blocking=0;p->waiting_sheets--;}
    discard(p,s->sheet);free(s->url);free(s->base);free(s->text);free(s->cond);free(s->layer);free(s);
}
static void sheet_text(web_page_t *p,web_sheet_t *s,const char *text,size_t n);
static unsigned kind(const web_sheet_t *s){return web_sheet_inside(s)?WEB_DIRTY_SCOPES|WEB_DIRTY_TREE:WEB_DIRTY_SHEETS;}
static void sheet_done(void *ctx,web_fetch_t *f,int event){
    web_sheet_t *s=ctx;web_page_t *p=f->page;if(event!=WEB_LOAD_DONE)return;
    s->fetch=NULL;char *type=web_fetch_header(f,"content-type"),*sri=s->node?web_attr(s->node,"integrity"):NULL;
    int ok=f->status>=200&&f->status<300&&(!type||!*type||!strncasecmp(type,"text/css",8)||(web_page_quirks(p)&&web_url_same_origin(p->url,f->url)))&&web_page_cors_of(p,s->node,f)&&web_sri_verify(sri,f->body,f->size);
    if(ok){size_t n=0;char *t=web_decode_text(f->body,f->size,type,p->charset,&n);free(s->base);s->base=strdup(f->url);if(t)sheet_text(p,s,t,n);free(t);}
    else{s->failed=1;if(f->status)p->failed_loads++;web_page_log(p,"error","Cannot use the style sheet %.300s (%d %s)",f->url,f->status,f->error);}
    free(type);free(sri);web_sheet_t *top=s;while(top->owner)top=top->owner;
    if(top->node&&!s->owner&&web_is(top->node,LXB_TAG_LINK))web_event(p,top->node,ok?"load":"error",0);
    sheet_wait(p,s,0);web_page_check_load(p);
}
static void sheet_fetch(web_page_t *p,web_sheet_t *s,int blocks){
    if(!web_page_may(p,WEB_FOR_STYLE,s->url,s->node)){s->failed=1;return;}
    s->fetch=web_page_fetch_of(p,s->node,s->url,WEB_FOR_STYLE,sheet_done,s);if(s->fetch&&blocks)sheet_wait(p,s,1);
}
static void sheet_text(web_page_t *p,web_sheet_t *s,const char *text,size_t n){
    css_sheet_t *k=css_sheet_parse(text,n,s->base,web_page_quirks(p));if(!k)return;
    for(web_sheet_t *i=s->imports,*q;i;i=q){q=i->next;sheet_free(p,i);}
    s->imports=NULL;discard(p,s->sheet);s->sheet=k;web_sheet_t **end=&s->imports;int depth=0;for(web_sheet_t *o=s->owner;o;o=o->owner)depth++;
    char *keep=malloc(n+1);if(keep){memcpy(keep,text,n);keep[n]=0;}free(s->text);s->text=keep;s->length=n;
    if(depth<8)for(const css_import_t *i=k->imports;i;i=i->next){
        web_sheet_t *x=calloc(1,sizeof(*x));if(!x)break;
        x->owner=s;x->url=strdup(i->url);x->base=strdup(i->url);x->layer=i->layer?strdup(i->layer):NULL;
        if(i->cond){x->cond=calloc(1,sizeof(css_cond_t)+i->cond->length+1);if(x->cond){*x->cond=*i->cond;char *t=(char *)(x->cond+1);memcpy(t,i->cond->text,i->cond->length);x->cond->text=t;x->cond->up=NULL;}}
        *end=x;end=&x->next;sheet_fetch(p,x,s->blocking||s->node);
    }
    web_page_dirty(p,kind(s));
}
static int precedes(const web_node_t *a,const web_node_t *b){ /* in the order of the document */
    int da=0,db=0;for(const web_node_t *n=a;n;n=n->parent)da++;
    for(const web_node_t *n=b;n;n=n->parent)db++;
    const web_node_t *x=a,*y=b;for(;da>db;da--)x=x->parent;
    for(;db>da;db--)y=y->parent;
    if(x==y)return a==x;
    while(x->parent!=y->parent){x=x->parent;y=y->parent;}
    if(!x->parent)return 1; /* of different shadow trees: no matter */
    for(const web_node_t *n=x;n;n=n->next)if(n==y)return 1;
    return 0;
}
void web_sheet_reload(web_page_t *p,web_node_t *n){
    web_sheet_t **at=&p->sheets,*old=NULL;for(;*at;at=&(*at)->next)if((*at)->node==n){old=*at;*at=old->next;break;}
    char *rel=NULL,*href=NULL,*media=NULL;int keep=0;
    if(web_connected(p,n)){
        if(web_is(n,LXB_TAG_STYLE)||(n->type==LXB_DOM_NODE_TYPE_ELEMENT&&n->local_name==LXB_TAG_STYLE)){char *t=web_attr(n,"type");keep=!t||!*t||!strcasecmp(t,"text/css");free(t);}
        else{
            rel=web_attr(n,"rel");href=web_attr(n,"href");if(rel){int style=0,alternate=0;for(char *s=NULL,*t=strtok_r(rel," \t\n\r\f",&s);t;t=strtok_r(NULL," \t\n\r\f",&s)){style|=!strcasecmp(t,"stylesheet");alternate|=!strcasecmp(t,"alternate");}keep=style&&!alternate&&href&&*href&&!web_has(n,"disabled");}
        }
    }
    if(!keep){if(old){web_page_dirty(p,kind(old));sheet_free(p,old);}free(rel);free(href);return;}
    media=web_attr(n,"media");char *url=href?web_url_resolve(p->base,href):NULL;web_sheet_t *s=NULL;
    if(old&&url&&old->url&&!strcmp(url,old->url)){s=old;old=NULL;free(s->cond);s->cond=NULL;} /* only media= changed */
    else s=calloc(1,sizeof(*s));
    if(s){
        static uint32_t serial;s->serial=__atomic_add_fetch(&serial,1,__ATOMIC_RELAXED)&0x7fffffffu;int fresh=!s->node;s->node=n;s->cond=media_cond(media);at=&p->sheets;while(*at&&((*at)->adopted?0:precedes((*at)->node,n)))at=&(*at)->next;
        s->next=*at;*at=s;
        if(fresh&&href){
            s->url=url;s->base=url?strdup(url):NULL;url=NULL;
            css_media_t m=web_page_media(p);int now=!media||css_media_match(media,strlen(media),&m);
            if(s->url)sheet_fetch(p,s,p->parser&&now&&web_extra_of(n)&&web_extra_of(n)->parsed);
        }else if(fresh){
            size_t k=0;char *t=web_text(n,&k),*nonce=web_attr(n,"nonce");s->base=strdup(p->base);web_csp_ask_t a={.nonce=nonce,.source=t?t:"",.length=k};
            if(t&&web_csp_allow(&p->csp,CSP_STYLE,p->url,&a))sheet_text(p,s,t,k);else web_page_log(p,"warning","The policy of the page blocks a <style>");
            free(t);free(nonce);
        }
        web_page_dirty(p,kind(s));
    }
    if(old)sheet_free(p,old);
    free(url);free(rel);free(href);free(media);
}

void web_sheet_free(web_page_t *p,web_sheet_t *s){sheet_free(p,s);}
void web_sheet_write(web_page_t *p,web_sheet_t *s,char *text,size_t n){free(s->text);s->text=text;s->length=n;s->stale=1;if(!s->base)s->base=strdup(p->base);int main=!web_sheet_inside(s);if(s->adopted){main=0;for(web_sheet_t *k=p->sheets;k;k=k->next)main|=k==s;}web_page_dirty(p,main?WEB_DIRTY_SHEETS:WEB_DIRTY_SCOPES|WEB_DIRTY_TREE);}
static void fresh_text(web_page_t *p,web_sheet_t *s){if(!s->stale||!s->text)return;s->stale=0;char *t=s->text;s->text=NULL;sheet_text(p,s,t,s->length);free(t);}
void web_sheet_drop(web_page_t *p,css_sheet_t *s){discard(p,s);}
void web_sheets_fresh(web_page_t *p){for(web_sheet_t *s=p->sheets;s;s=s->next)fresh_text(p,s);
    for(size_t i=0;i<p->root_count;i++){web_extra_t *e=web_extra_of(p->roots[i]);for(uint32_t k=0;k<e->adopted_count;k++)fresh_text(p,e->adopted[k]);}}
void web_sheets_adopt(web_page_t *p,web_sheet_t *const *list,size_t count){
    for(web_sheet_t **at=&p->sheets;*at;)if((*at)->adopted){web_sheet_t *s=*at;*at=s->next;s->next=NULL;}else at=&(*at)->next;
    web_sheet_t **end=&p->sheets;while(*end)end=&(*end)->next;
    for(size_t i=0;i<count;i++){int twice=0;for(web_sheet_t *k=p->sheets;k;k=k->next)if(k==list[i])twice=1;if(!twice){list[i]->next=NULL;*end=list[i];end=&list[i]->next;}}
    web_page_dirty(p,WEB_DIRTY_SHEETS);
}
void web_sheet_reload_text(web_page_t *p,web_node_t *n){ /* the text of a <style> changed */
    for(web_sheet_t **at=&p->sheets;*at;at=&(*at)->next)if((*at)->node==n){web_sheet_t *s=*at;*at=s->next;web_page_dirty(p,kind(s));sheet_free(p,s);break;}
    web_sheet_reload(p,n);
}

/* ---- pictures ---- */
typedef struct { web_page_t *page; web_view_t *view; web_picture_t *pic; char *data; size_t size; web_image_t *image; } decode_t;
static void release(web_page_t *p,web_picture_t *k,int ok){ /* tells the elements that wait */
    web_node_t **w=k->waiting;size_t n=k->waiting_count;k->waiting=NULL;k->waiting_count=k->waiting_capacity=0;
    for(size_t i=0;i<n;i++){
        web_extra_t *e=web_extra_of(w[i]);if(p->waiting_other>0)p->waiting_other--;
        if(e&&e->picture_url&&!strcmp(e->picture_url,k->url)){e->loaded=(uint8_t)(ok?1:2);if(!ok&&web_is(w[i],LXB_TAG_IMG)&&!css_attr(w[i],"alt",NULL))web_page_dirty(p,WEB_DIRTY_BOXES);web_event(p,w[i],ok?"load":"error",0);}
    }
    free(w);web_page_check_load(p);
}
static void decoded(web_page_t *p,web_picture_t *k,const char *data,size_t n,const char *type){
    int ok=0;size_t i=0;while(i<n&&(unsigned char)data[i]<=' ')i++;
    if((type&&strcasestr(type,"svg"))||(i<n&&data[i]=='<')){size_t m=0;char *t=web_decode_text(data,n,type,NULL,&m);k->svg=t?web_svg_parse(t,m):NULL;ok=k->svg!=NULL;free(t);}
    else{
        const uint8_t *d=(const uint8_t *)data;gd_rgba_t g={0};
        if(n>30&&!memcmp(data+8,"WEBPVP8X",8)&&d[20]&2){ /* an animated WebP: libgd doesn't read them */
            uint32_t w=(d[24]|(uint32_t)d[25]<<8|(uint32_t)d[26]<<16)+1,h=(d[27]|(uint32_t)d[28]<<8|(uint32_t)d[29]<<16)+1;uint8_t *none=(uint64_t)w*h<=16u*1000u*1000u?calloc(w,(size_t)h*4):NULL;
            k->image=none?web_image_from_rgba(none,(int)w,(int)h):NULL;free(none);if(k->image)k->moves=web_moves_start(d,n,k->image,&ok);
        }else if(!gd_rgba_decode_limit(data,n,40u*1000u*1000u,&g)&&g.rgba){k->image=web_image_from_rgba(g.rgba,(int)g.width,(int)g.height);ok=k->image!=NULL;if(ok)k->moves=web_moves_start((const uint8_t *)data,n,k->image,NULL);}gd_rgba_free(&g);
    }
    k->state=ok?1:2;if(ok)web_page_dirty(p,WEB_DIRTY_BOXES);if(k->svg&&p->reuse)css_reuse_drawings_drop(p->reuse); /* <use> may have waited for it */
    release(p,k,ok);
}
static void picture_done(void *ctx,web_fetch_t *f,int event){
    web_picture_t *k=ctx;web_page_t *p=f->page;if(event!=WEB_LOAD_DONE)return;
    k->fetch=NULL;if(!f->status||!f->size){k->state=2;release(p,k,0);return;}
    k->readable=(uint8_t)web_page_cors(p,f,0);
    char *type=web_fetch_header(f,"content-type");decoded(p,k,f->body,f->size,type);free(type);
}
web_picture_t *web_page_picture(web_page_t *p,const char *url,web_node_t *waits){
    web_picture_t *k=p->pictures;while(k&&strcmp(k->url,url))k=k->next;
    if(!k){
        k=calloc(1,sizeof(*k));if(!k)return NULL;
        k->url=strdup(url);k->next=p->pictures;p->pictures=k;if(!k->url)return k;
        if(web_page_may(p,WEB_FOR_IMAGE,url,NULL))k->fetch=web_page_fetch_of(p,waits,url,WEB_FOR_IMAGE,picture_done,k);
        if(!k->fetch)k->state=2;
    }
    if(waits){
        for(size_t i=0;i<k->waiting_count;i++)if(k->waiting[i]==waits)return k;
        if(!WEB_GROW(k->waiting,k->waiting_capacity,k->waiting_count+1)){k->waiting[k->waiting_count++]=waits;p->waiting_other++;if(k->state)web_view_post(p->view,(void (*)(void *))(uintptr_t)web_pictures_ready,p);}
    }
    return k;
}
void web_pictures_ready(void *ctx){web_page_t *p=ctx;if(!web_page_alive(p))return;for(web_picture_t *k=p->pictures;k;k=k->next)if(k->state&&k->waiting_count)release(p,k,k->state==1);}
static float pixels(web_page_t *p,const char *s,size_t n){css_env_t e={.em=16,.rem=16,.vw=p->width,.vh=p->height};css_len_t l;return css_parse_length(s,n,&e,&l)?css_len(&l,p->width):-1;}
static float source_size(web_page_t *p,const char *sizes){ /* (media) length, ..., length */
    css_media_t m=web_page_media(p);if(!sizes)return p->width;
    for(const char *s=sizes;*s;){
        const char *e=s;int depth=0;while(*e&&(depth||*e!=',')){if(*e=='(')depth++;else if(*e==')')depth--;e++;}
        const char *a=s,*z=e;while(a<z&&(unsigned char)*a<=' ')a++;while(z>a&&(unsigned char)z[-1]<=' ')z--;
        const char *v=z;depth=0;while(v>a&&(depth||(unsigned char)v[-1]>' ')){v--;if(*v==')')depth++;else if(*v=='(')depth--;}
        const char *q=v;while(q>a&&(unsigned char)q[-1]<=' ')q--;
        if(v<z&&(q==a||css_media_match(a,(size_t)(q-a),&m))){float w=pixels(p,v,(size_t)(z-v));if(w>=0)return w;}
        s=*e?e+1:e;
    }
    return p->width;
}
static char *from_set(web_page_t *p,const char *set,const char *sizes){
    float size=source_size(p,sizes),best=0;char *url=NULL;if(size<1)size=1;
    for(const char *s=set;*s;){
        while(*s&&((unsigned char)*s<=' '||*s==','))s++;
        if(!*s)break;
        const char *e=s;while(*e&&(unsigned char)*e>' ')e++;
        const char *ue=e;int ended=0;while(ue>s&&ue[-1]==','){ue--;ended=1;}
        float d=1;if(!ended){while(*e&&(unsigned char)*e<=' ')e++;const char *q=e;while(*e&&*e!=',')e++;char *x;float v=strtof(q,&x);if(x>q&&x<=e)d=*x=='w'?v/size:*x=='x'?v:1;}
        /* the smallest that has enough pixels, else the biggest */
        int better=!url||(d>=p->scale?best<p->scale||d<best:best<p->scale&&d>best);if(better&&ue>s){free(url);url=strndup(s,(size_t)(ue-s));best=d;}
        s=e;
    }
    return url;
}
static int known_type(const char *t){return !t||!*t||!strncasecmp(t,"image/png",9)||!strncasecmp(t,"image/jpeg",10)||!strncasecmp(t,"image/jpg",9)||!strncasecmp(t,"image/webp",10)||!strncasecmp(t,"image/gif",9)||!strncasecmp(t,"image/svg+xml",13)||!strncasecmp(t,"image/bmp",9);}
static char *choose(web_page_t *p,web_node_t *n){
    char *url=NULL,*src=NULL;if(web_is(n,LXB_TAG_IMG)&&web_is(n->parent,LXB_TAG_PICTURE))for(web_node_t *s=n->parent->first_child;s&&s!=n&&!url;s=s->next){
        if(!web_is(s,LXB_TAG_SOURCE))continue;
        char *set=web_attr(s,"srcset"),*media=web_attr(s,"media"),*type=web_attr(s,"type"),*sizes=web_attr(s,"sizes");css_media_t m=web_page_media(p);
        if(set&&*set&&known_type(type)&&(!media||css_media_match(media,strlen(media),&m)))url=from_set(p,set,sizes);
        free(set);free(media);free(type);free(sizes);
    }
    if(!url&&web_is(n,LXB_TAG_IMG)){char *set=web_attr(n,"srcset"),*sizes=web_attr(n,"sizes");if(set&&*set)url=from_set(p,set,sizes);free(set);free(sizes);}
    if(!url)url=web_attr(n,web_is(n,LXB_TAG_VIDEO)?"poster":"src");
    if(url&&*url)src=web_url_resolve(p->base,url);
    free(url);return src;
}
const char *web_img_url(web_page_t *p,web_node_t *n){web_extra_t *e=web_extra(n);if(!e)return NULL;if(!e->picture_url&&!e->picture){e->picture=1;e->picture_url=choose(p,n);}return e->picture_url;}
void web_img_start(web_page_t *p,web_node_t *n){ /* src= and the like are new */
    web_extra_t *e=web_extra(n);if(!e)return;
    char *old=e->picture_url;e->picture_url=NULL;e->picture=0;const char *url=web_img_url(p,n);
    if(url&&old&&!strcmp(url,old)&&e->loaded!=0){free(old);return;}
    free(old);e->loaded=0;web_page_dirty(p,WEB_DIRTY_BOXES);
    if(!url){if(web_has(n,"src")&&web_is(n,LXB_TAG_IMG))e->loaded=2;return;}
    if(web_attr_is(n,"loading","lazy")&&p->scripts){e->loaded=3;return;} /* web_img_near() */
    web_page_picture(p,url,n);
}
void web_img_near(web_page_t *p,web_node_t *n){web_extra_t *e=web_extra_of(n);if(e&&e->loaded==3&&e->picture_url){e->loaded=0;web_page_picture(p,e->picture_url,n);}}
void web_page_loads_free(web_page_t *p){
    while(p->fetches)web_fetch_cancel(p->fetches);
    for(web_sheet_t *s=p->sheets,*n;s;s=n){n=s->next;s->blocking=0;if(!s->adopted)sheet_free(p,s);}
    p->sheets=NULL;for(struct web_trash *t=p->trash,*n;t;t=n){n=t->next;css_sheet_free(t->sheet);free(t);}
    p->trash=NULL;for(web_picture_t *k=p->pictures,*n;k;k=n){n=k->next;web_svg_free(k->svg);web_moves_free(k->moves);if(k->image){web_image_free(k->image);free(k->image);}if(k->drawn){web_image_free(k->drawn);free(k->drawn);}free(k->waiting);free(k->url);free(k);}
    p->pictures=NULL;
}

/* ---- fonts ---- */
typedef struct { web_page_t *page; int face; char *urls[6]; int count,at; } face_t;
static void face_next(face_t *t);
static void face_done(void *ctx,web_fetch_t *f,int event){
    face_t *t=ctx;if(event!=WEB_LOAD_DONE)return;
    web_page_t *p=f->page;if(f->status>=200&&f->status<300&&web_fonts_load(p->fonts,t->face,f->body,f->size)){web_page_dirty(p,WEB_DIRTY_TREE);p->fonts_loading--;web_event(p,NULL,"-fonts",0);return;}
    t->at++;face_next(t);
}
static void face_next(face_t *t){
    web_page_t *p=t->page;
    for(;t->at<t->count;t->at++){
        const char *u=t->urls[t->at];if(!strncmp(u,"local:",6)){if(web_fonts_load_local(p->fonts,t->face,u+6)){web_page_dirty(p,WEB_DIRTY_TREE);break;}continue;}
        web_load_request_t r={.url=u};if(web_page_may(p,WEB_FOR_FONT,u,NULL)&&web_page_fetch(p,&r,WEB_FOR_FONT,face_done,t))return;
    }
    if(t->at>=t->count)web_fonts_load(p->fonts,t->face,NULL,0); /* failed */
    p->fonts_loading--;web_event(p,NULL,"-fonts",0);
}
static uint32_t face_hash(const css_font_face_t *f){
    char key[1200];int k=snprintf(key,sizeof(key),"%s|%d|%d|%d|%s",f->family,f->weight_min,f->weight_max,f->italic,f->range?f->range:"");for(const css_font_source_t *s=f->sources;s&&k<(int)sizeof(key);s=s->next)k+=snprintf(key+k,sizeof(key)-(size_t)k,"|%.300s",s->url?s->url:s->local?s->local:"");
    return web_hash(key,strlen(key));
}
void web_page_declare_fonts(web_page_t *p){ /* the @font-face rules in use, each once */
    if(!p->styler)return;
    for(const css_font_face_t *f=NULL;(f=css_styler_font(p->styler,f));){
        uint32_t h=face_hash(f);size_t i=0;while(i<p->face_count&&p->faces[i].hash!=h)i++;
        if(i<p->face_count)continue;
        if(WEB_GROW(p->faces,p->face_capacity,p->face_count+1))return;
        face_t *t=calloc(1,sizeof(*t));if(!t)return;
        t->page=p;for(const css_font_source_t *s=f->sources;s&&t->count<6;s=s->next){
            if(s->local){char *q;if(asprintf(&q,"local:%s",s->local)>0)t->urls[t->count++]=q;continue;}
            if(!s->url||(s->format&&strcasecmp(s->format,"woff2")&&strcasecmp(s->format,"woff")&&strcasecmp(s->format,"truetype")&&strcasecmp(s->format,"opentype")&&!strcasestr(s->format,"variations")))continue;
            const char *dot=s->url+strcspn(s->url,"?#");if(!s->format&&dot-s->url>4&&!strncasecmp(dot-4,".eot",4))continue;
            t->urls[t->count++]=strdup(s->url);
        }
        t->face=web_fonts_declare(p->fonts,f->family,f->weight_min,f->weight_max,f->italic,f->range,t);p->faces[p->face_count++]=(struct web_face){h,t,t->face,0};
    }
}
const css_font_face_t *web_page_face(web_page_t *p,int face){
    for(size_t i=0;i<p->face_count;i++)if(p->faces[i].face==face)for(const css_font_face_t *f=NULL;p->styler&&(f=css_styler_font(p->styler,f));)if(face_hash(f)==p->faces[i].hash)return f;
    return NULL;
}
void web_page_want_fonts(web_page_t *p){int face;for(void *t;(t=web_fonts_wanted(p->fonts,&face));){p->fonts_loading++;face_next(t);}}
void web_page_faces_free(web_page_t *p){for(size_t i=0;i<p->face_count;i++){face_t *t=p->faces[i].tag;for(int k=0;k<t->count;k++)free(t->urls[k]);free(t);}free(p->faces);p->faces=NULL;p->face_count=0;}
