/* A tab: the thread of its page, the queue of input and tasks, session
 * history, the picture and the state for the program. Interface: web.h. */
#include "page.h"
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

typedef struct task { struct task *next; void (*fn)(void *); void *ctx; int kind; web_view_t *v; web_input_event_t e; char *text,*url; size_t size; int number; float w,h,scale; web_screen_t screen; } task_t;
enum { TASK_CALL, TASK_MOUSE, TASK_WHEEL, TASK_KEY, TASK_TEXT, TASK_SIZE, TASK_GO, TASK_HTML, TASK_HISTORY, TASK_RELOAD, TASK_STOP, TASK_SHOW, TASK_FOCUS, TASK_DO, TASK_FIND, TASK_SCREEN, TASK_ANSWER, TASK_SCRIPTS, TASK_EVAL, TASK_SAVE };
typedef struct { char *url,*state; float x,y; unsigned document; } history_t;
typedef struct ask { struct ask *next; web_request_t r; void (*answer)(void *,int,const char *); void *ctx; int asked,done,ok; char *text; int wait; } ask_t;
struct web_view {
    web_engine_t *engine; void (*wake)(void *); void *wake_ctx; pthread_t thread; pthread_mutex_t lock; pthread_cond_t ready,told;
    task_t *first,**last; int quit,halt,visible,idle,pending; /* pending: a wake was sent and not answered */
    /* of the page thread */
    web_page_t *page,*next; history_t *history; int count,at; unsigned documents; int next_replace,next_step,scripts,width,height; float scale; double timer,next_frame; web_screen_t screen; char message[256]; int state_changed,focused; char *save; /* the next page is a file to keep, with this name ("": its own) */
    /* under the lock */
    web_surface_t front; int damage[4]; web_state_t state; ask_t *asks; int ask_id; unsigned frames; char *eval_result; int eval_done;
};
double web_clock(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (double)t.tv_sec*1e3+(double)t.tv_nsec/1e6;}
uint64_t web_now(void){return (uint64_t)web_clock();}
/* ---- the queue ---- */
static void task_free(task_t *t){free(t->text);free(t->url);free(t);}
static void push(web_view_t *v,task_t *t){
    if(!t)return;
    t->v=v;t->next=NULL;pthread_mutex_lock(&v->lock);v->idle=0;
    /* Of several moves in a row only the last one matters. */
    if(v->first&&(t->kind==TASK_MOUSE||t->kind==TASK_WHEEL||t->kind==TASK_SIZE)){
        task_t *l=v->first;while(l->next)l=l->next;
        if(l->kind==t->kind&&((t->kind==TASK_MOUSE&&t->e.type==WEB_MOUSE_MOVE&&l->e.type==WEB_MOUSE_MOVE)||t->kind==TASK_SIZE)){t->next=l->next;void *keep=l->next;l->e=t->e;l->w=t->w;l->h=t->h;l->scale=t->scale;l->next=keep;pthread_mutex_unlock(&v->lock);task_free(t);return;}
        if(l->kind==t->kind&&t->kind==TASK_WHEEL&&l->e.mods==t->e.mods){l->e.dx+=t->e.dx;l->e.dy+=t->e.dy;l->e.x=t->e.x;l->e.y=t->e.y;pthread_mutex_unlock(&v->lock);task_free(t);return;}
    }
    *v->last=t;v->last=&t->next;pthread_cond_signal(&v->ready);pthread_mutex_unlock(&v->lock);
}
static task_t *task(int kind){task_t *t=calloc(1,sizeof(*t));if(t)t->kind=kind;return t;}
void web_view_post(web_view_t *v,void (*fn)(void *),void *ctx){task_t *t;while(!(t=task(TASK_CALL)))sched_yield();t->fn=fn;t->ctx=ctx;push(v,t);}
static void wake(web_view_t *v){
    pthread_mutex_lock(&v->lock);int send=!v->pending;v->pending=1;pthread_mutex_unlock(&v->lock);if(send&&v->wake)v->wake(v->wake_ctx);
}
/* ---- requests ---- */
static char *dup(const char *s){return s?strdup(s):NULL;}
static ask_t *put_ask(web_view_t *v,const web_request_t *r,void (*answer)(void *,int,const char *),void *ctx,int wait){
    ask_t *a=calloc(1,sizeof(*a));if(!a)return NULL;
    a->r=*r;a->r.url=dup(r->url);a->r.text=dup(r->text);a->r.value=dup(r->value);a->r.data=NULL;if(r->data&&(a->r.data=malloc(r->size+1)))memcpy(a->r.data,r->data,r->size);
    a->answer=answer;a->ctx=ctx;a->wait=wait;pthread_mutex_lock(&v->lock);a->r.id=++v->ask_id;ask_t **p=&v->asks;while(*p)p=&(*p)->next;*p=a;pthread_mutex_unlock(&v->lock);wake(v);return a;
}
void web_view_ask(web_view_t *v,const web_request_t *r,void (*answer)(void *,int,const char *),void *ctx){if(!put_ask(v,r,answer,ctx,0)&&answer)answer(ctx,0,NULL);}
char *web_view_ask_wait(web_view_t *v,const web_request_t *r,int *ok){
    *ok=0;ask_t *a=put_ask(v,r,NULL,NULL,1);if(!a)return NULL;
    pthread_mutex_lock(&v->lock);while(!a->done&&!v->quit)pthread_cond_wait(&v->ready,&v->lock);
    for(ask_t **p=&v->asks;*p;p=&(*p)->next)if(*p==a){*p=a->next;break;}
    pthread_mutex_unlock(&v->lock);char *t=a->text;*ok=a->ok;if(!a->asked)web_request_free(&a->r);free(a);return t;
}
int web_view_request(web_view_t *v,web_request_t *o){
    int found=0;pthread_mutex_lock(&v->lock);v->pending=0;
    for(ask_t **p=&v->asks;*p&&!found;){ask_t *a=*p;if(!a->asked){*o=a->r;a->asked=1;found=1;if(!a->answer&&!a->wait){*p=a->next;free(a);}}else p=&a->next;}
    pthread_mutex_unlock(&v->lock);return found;
}
void web_request_free(web_request_t *r){free(r->url);free(r->text);free(r->value);free(r->data);memset(r,0,sizeof(*r));}
void web_view_answer(web_view_t *v,int id,int ok,const char *text){
    task_t *t=NULL;pthread_mutex_lock(&v->lock);
    for(ask_t **p=&v->asks;*p;p=&(*p)->next){
        ask_t *a=*p;if(a->r.id!=id)continue;
        if(a->wait){a->ok=ok;a->text=dup(text);a->done=1;pthread_cond_broadcast(&v->ready);}
        else{*p=a->next;t=task(TASK_ANSWER);if(t){t->fn=(void (*)(void *))(uintptr_t)a->answer;t->ctx=a->ctx;t->number=ok;t->text=dup(text);}free(a);}
        break;
    }
    pthread_mutex_unlock(&v->lock);push(v,t);
}
/* ---- history ---- */
static void entry_free(history_t *h){free(h->url);free(h->state);}
static void entry(web_view_t *v,const char *url,const char *state,int replace){
    if(replace&&v->at>=0){history_t *h=&v->history[v->at];free(h->url);free(h->state);h->url=strdup(url);h->state=dup(state);h->document=v->documents;return;}
    for(int i=v->at+1;i<v->count;i++)entry_free(&v->history[i]);
    v->count=v->at+1;if(v->count>=100){entry_free(&v->history[0]);memmove(v->history,v->history+1,(size_t)(v->count-1)*sizeof(history_t));v->count--;v->at--;}
    history_t *h=realloc(v->history,(size_t)(v->count+1)*sizeof(*h));if(!h)return;
    v->history=h;h[v->count]=(history_t){.url=strdup(url),.state=dup(state),.document=v->documents};v->at=v->count++;
}
void web_view_entry(web_view_t *v,const char *url,const char *state,int replace){entry(v,url,state,replace);v->state_changed=1;}
const char *web_view_entry_state(const web_view_t *v){return v->at>=0?v->history[v->at].state:NULL;}
int web_view_length(const web_view_t *v){return v->count>0?v->count:1;}
void web_view_store_scroll(web_view_t *v,float x,float y){if(v->at>=0){v->history[v->at].x=x;v->history[v->at].y=y;}}
static void step(web_view_t *v,int to);
static void step_later(void *p){void **a=p;step(a[0],(int)(intptr_t)a[1]);free(a);}
void web_view_step(web_view_t *v,int delta){void **a=malloc(2*sizeof(*a));if(!a)return;a[0]=v;a[1]=(void *)(intptr_t)(v->at+delta);web_view_post(v,step_later,a);}
/* ---- going to a page ---- */
static void drop_next(web_view_t *v){web_page_t *p=v->next;v->next=NULL;if(p)web_page_free(p);v->state_changed=1;}
void web_view_committed(web_view_t *v,web_page_t *p){
    if(p!=v->next)return;
    web_page_t *old=v->page;v->page=p;v->next=NULL;v->documents++;
    if(v->next_step>=0&&v->next_step<v->count){v->at=v->next_step;v->history[v->at].document=v->documents;free(v->history[v->at].url);v->history[v->at].url=strdup(p->url);}
    else entry(v,p->url,NULL,v->next_replace);
    v->next_step=-1;v->state_changed=1;v->message[0]=0;v->next_frame=0;
    if(old){if(old->script&&web_script_running(old->script)){old->closing=1;web_view_post(v,web_page_free_later,old);}else web_page_free(old);}
    web_page_size(p,(float)v->width/v->scale,(float)v->height/v->scale,v->scale);p->window_focus=(uint8_t)v->focused;
}
static void failed(web_view_t *v,web_page_t *p,const char *url,const char *error){
    char *text=NULL;size_t n=0;FILE *f=open_memstream(&text,&n);if(!f)return;
    fprintf(f,"<!DOCTYPE html><meta charset=utf-8><title>Cannot open the page</title><style>body{font:16px system-ui;color:#333;max-width:36em;margin:15vh auto;padding:0 1.5em}h1{font-size:1.4em}p{overflow-wrap:anywhere;color:#666}</style><h1>Cannot open the page</h1><p>");
    for(const char *c=url;*c;c++)if(*c=='<')fputs("&lt;",f);else if(*c=='&')fputs("&amp;",f);else fputc(*c,f);
    fprintf(f,"<p>");for(const char *c=error;*c;c++)if(*c=='<')fputs("&lt;",f);else fputc(*c,f);
    fclose(f);p->status=0;snprintf(v->message,sizeof(v->message),"%s",error);char keep[256];snprintf(keep,sizeof(keep),"%s",v->message);web_page_open(p,text,n,"text/html;charset=utf-8",NULL,0);snprintf(v->message,sizeof(v->message),"%s",keep);free(text);
}
static int shown(const char *type){ /* what a window can show; else it is a file to keep */
    static const char *const known[]={"text/","image/","application/xhtml","application/xml","application/json","application/javascript","application/ld+json","application/rss","application/atom"};
    if(!type||!*type)return 1;
    if(!strncasecmp(type,"video/",6)||!strncasecmp(type,"audio/",6)){const web_media_api_t *m=web_media_player();return m&&m->can_play(type);}
    for(size_t i=0;i<sizeof(known)/sizeof(*known);i++)if(!strncasecmp(type,known[i],strlen(known[i])))return 1;
    return 0;
}
static void arrived(void *ctx,web_fetch_t *f,int event){
    web_view_t *v=ctx;web_page_t *p=f->page;if(event!=WEB_LOAD_DONE||p!=v->next)return;
    if(v->save&&(!f->status||f->status>=400)){char why[200];if(f->status)snprintf(why,sizeof(why),"HTTP %d",(int)f->status);else snprintf(why,sizeof(why),"%s",f->error);drop_next(v);snprintf(v->message,sizeof(v->message),"Cannot save the file: %s",why);return;}
    if(!f->status){failed(v,p,f->url?f->url:p->url,f->error);return;}
    char *type=web_fetch_header(f,"content-type"),*how=web_fetch_header(f,"content-disposition");
    if(f->status==204||f->status==205){free(type);free(how);drop_next(v);return;}
    if(v->save||(how&&!strncasecmp(how,"attachment",10))||!shown(type)){
        char *name=v->save&&*v->save?strdup(v->save):NULL;const char *q=how&&!name?strcasestr(how,"filename="):NULL;if(q){q+=9;if(*q=='"')name=strndup(q+1,strcspn(q+1,"\""));else name=strndup(q,strcspn(q,"; "));}
        if(!name){const char *e=f->url+strcspn(f->url,"?#"),*s=e;while(s>f->url&&s[-1]!='/')s--;name=strndup(s,(size_t)(e-s));}
        web_request_t r={.kind=WEB_ASK_DOWNLOAD,.url=(char *)(uintptr_t)f->url,.text=name,.data=(void *)(uintptr_t)f->body,.size=f->size};web_view_ask(v,&r,NULL,NULL);free(name);free(type);free(how);drop_next(v);return;
    }
    free(how);free(p->url);p->url=strdup(f->url);web_page_open(p,f->body,f->size,type,f->headers,f->status);free(type);
}
static void go(web_view_t *v,const char *url,const char *referrer,int replace,int step_to,int reload,const web_load_request_t *post){
    if(v->next)drop_next(v);
    free(v->save);v->save=NULL;
    web_page_t *p=web_page_create(v,NULL,NULL,url,referrer);if(!p)return;
    v->next=p;v->next_replace=replace;v->next_step=step_to;v->state_changed=1;v->message[0]=0;p->scripts=(uint8_t)v->scripts;
    if(v->page)web_view_store_scroll(v,v->page->scroll_x,v->page->scroll_y);
    if(web_url_is(url,"about")){web_page_open(p,"",0,"text/html;charset=utf-8",NULL,200);return;}
    web_load_request_t r=post?*post:(web_load_request_t){0};r.url=url;r.referrer=referrer;r.reload=(uint8_t)reload;
    if(!web_page_fetch(p,&r,WEB_FOR_PAGE,arrived,v))failed(v,p,url,"This address can't be opened");
}
void web_view_keep(web_view_t *v,const char *url,const char *name){go(v,url,v->page?v->page->url:NULL,0,-1,0,NULL);if(v->next)v->save=strdup(name?name:"");}
static int same_page(const char *a,const char *b){size_t n=strcspn(a,"#"),m=strcspn(b,"#");return n==m&&!memcmp(a,b,n);}
static void hash_changed(web_view_t *v,const char *url,int moved){
    web_page_t *p=v->page;char *old=p->url;p->url=strdup(url);const char *h=strchr(url,'#');
    if(moved)web_event_named(p,NULL,"popstate",web_view_entry_state(v),NULL,NULL);
    web_page_fragment(p,h?h:"");if(strcmp(old,url)&&strcmp(old+strcspn(old,"#"),url+strcspn(url,"#")))web_event_named(p,NULL,"hashchange",old,url,NULL);
    free(old);v->state_changed=1;
}
void web_view_go(web_view_t *v,const char *url,const char *referrer,int replace,const web_load_request_t *post){
    web_page_t *p=v->page;
    if(p&&!post&&strchr(url,'#')&&same_page(p->url,url)){if(v->next)drop_next(v);web_view_store_scroll(v,p->scroll_x,p->scroll_y);entry(v,url,NULL,replace||!strcmp(url,p->url));hash_changed(v,url,0);return;}
    if(p&&!p->interactive&&!replace&&p->script)replace=1; /* a redirect by a script before the page was there */
    go(v,url,referrer,replace||!p,-1,0,post);
}
static void step(web_view_t *v,int to){
    if(to<0||to>=v->count)return;
    history_t *h=&v->history[to];
    if(v->page&&h->document==v->documents){web_view_store_scroll(v,v->page->scroll_x,v->page->scroll_y);v->at=to;if(v->next)drop_next(v);float x=h->x,y=h->y;hash_changed(v,h->url,1);web_page_scroll(v->page,x,y);return;}
    if(to==v->at&&v->next)return;
    go(v,h->url,NULL,0,to,0,NULL);
}
/* ---- state ---- */
web_page_t *web_view_page(web_view_t *v){return v->page;}
void web_view_next(web_view_t *v,web_page_t *p){v->next=p;v->next_step=-1;}
pthread_t web_view_thread(const web_view_t *v){return v->thread;}
void web_view_changed(web_view_t *v){v->state_changed=1;}
int web_view_visible(const web_view_t *v){return v->visible;}
int web_view_stopping(web_view_t *v){return __atomic_load_n(&v->quit,__ATOMIC_RELAXED)||__atomic_load_n(&v->halt,__ATOMIC_RELAXED);}
const web_screen_t *web_view_screen_of(const web_view_t *v){return &v->screen;}
void web_view_timer(web_view_t *v,double at){if(at<v->timer)v->timer=at;}
static void tell(web_view_t *v){
    web_state_t s={0};web_page_t *p=v->page;
    if(p){web_page_state(p,&s);snprintf(s.url,sizeof(s.url),"%s",p->url);snprintf(s.title,sizeof(s.title),"%s",p->title?p->title:"");s.http_status=p->status;s.secure=web_url_is(p->url,"https");s.script_errors=p->script_errors;s.failed_loads=p->failed_loads;}
    if(v->next)snprintf(s.url,sizeof(s.url),"%s",v->next->url);
    s.loading=v->next||(p&&!p->loaded);s.can_back=v->at>0;s.can_forward=v->at+1<v->count;s.loads=v->documents;if(v->message[0]&&!s.status[0])snprintf(s.status,sizeof(s.status),"%s",v->message);
    pthread_mutex_lock(&v->lock);s.frames=v->frames;int same=!memcmp(&s,&v->state,sizeof(s));if(!same)v->state=s;pthread_mutex_unlock(&v->lock);if(!same)wake(v);
}
static int differ(const uint32_t *a,const uint32_t *b,int n){ /* memcmp() goes byte by byte */
    int i=0;for(;i+16<=n;i+=16){uint32_t d=0;for(int k=0;k<16;k++)d|=a[i+k]^b[i+k];if(d)return 1;}
    for(;i<n;i++)if(a[i]!=b[i])return 1;
    return 0;
}
static void publish(web_view_t *v,const web_surface_t *w,web_clip_t c){ /* c: what was drawn */
    pthread_mutex_lock(&v->lock);
    if(v->front.width!=w->width||v->front.height!=w->height){web_surface_free(&v->front);if(!web_surface_init(&v->front,w->width,w->height)){pthread_mutex_unlock(&v->lock);return;}c=(web_clip_t){0,0,w->width,w->height,NULL,0};}
    int y0=w->height,y1=0;for(int y=c.y0;y<c.y1;y++){uint32_t *a=v->front.px+(size_t)y*(size_t)v->front.stride+c.x0;const uint32_t *b=w->px+(size_t)y*(size_t)w->stride+c.x0;if(differ(a,b,c.x1-c.x0)){memcpy(a,b,(size_t)(c.x1-c.x0)*4);if(y<y0)y0=y;y1=y+1;}}
    if(!v->frames){c.x0=0;c.x1=w->width;y0=0;y1=w->height;}
    if(y0<y1){
        int *d=v->damage;if(d[1]>=d[3]){d[0]=c.x0;d[1]=y0;d[2]=c.x1;d[3]=y1;}else{if(c.x0<d[0])d[0]=c.x0;if(y0<d[1])d[1]=y0;if(c.x1>d[2])d[2]=c.x1;if(y1>d[3])d[3]=y1;}
        v->frames++;
    }
    pthread_mutex_unlock(&v->lock);if(y0<y1)v->state_changed=1;
}
/* ---- the thread ---- */
static void run(web_view_t *v,task_t *t){
    web_page_t *p=v->page;
    switch(t->kind){
    case TASK_CALL:t->fn(t->ctx);break;
    case TASK_ANSWER:((void (*)(void *,int,const char *))(uintptr_t)t->fn)(t->ctx,t->number,t->text);break;
    case TASK_MOUSE:if(p)web_input_mouse(p,&t->e);break;
    case TASK_WHEEL:if(p)web_input_wheel(p,&t->e);break;
    case TASK_KEY:if(p)web_input_key(p,&t->e);break;
    case TASK_TEXT:if(p&&t->text)web_input_text(p,t->text);break;
    case TASK_FOCUS:v->focused=t->number;if(p)web_input_window_focus(p,t->number);break;
    case TASK_DO:if(p)web_input_do(p,t->number);break;
    case TASK_FIND:if(p)web_page_find(p,t->text,t->number?WEB_FIND_BACK:0);break;
    case TASK_SIZE:v->width=(int)t->w;v->height=(int)t->h;v->scale=t->scale;if(p)web_page_size(p,t->w/t->scale,t->h/t->scale,t->scale);break;
    case TASK_SCREEN:v->screen=t->screen;break;
    case TASK_SCRIPTS:v->scripts=t->number;break;
    case TASK_SHOW:v->visible=t->number;if(p){web_page_dirty(p,WEB_DIRTY_PAINT);web_event(p,(web_node_t *)p->document,"visibilitychange",WEB_EVENT_BUBBLES);}break;
    case TASK_GO:if(t->url)web_view_go(v,t->url,NULL,0,NULL);break;
    case TASK_HTML:if(t->url&&t->text){if(v->next)drop_next(v);web_page_t *n=web_page_create(v,NULL,NULL,t->url,NULL);if(n){v->next=n;v->next_step=-1;v->next_replace=0;n->scripts=(uint8_t)v->scripts;web_page_open(n,t->text,t->size,"text/html;charset=utf-8",NULL,200);}}break;
    case TASK_HISTORY:step(v,v->at+t->number);break;
    case TASK_RELOAD:if(v->at>=0)go(v,v->history[v->at].url,p?p->referrer:NULL,0,v->at,t->number?2:1,NULL);break;
    case TASK_STOP:__atomic_store_n(&v->halt,0,__ATOMIC_RELAXED);if(v->next)drop_next(v);else if(p){for(web_fetch_t *f=p->fetches,*n;f;f=n){n=f->next;if(f->load)web_load_cancel(f->load);}}v->state_changed=1;break;
    case TASK_SAVE:if(t->url)web_view_keep(v,t->url,t->text);break;
    case TASK_EVAL:{char *r=p?web_script_eval(p->script,t->text):NULL;if(!r)r=strdup("!no scripts");pthread_mutex_lock(&v->lock);free(v->eval_result);v->eval_result=r;v->eval_done=t->number;pthread_cond_broadcast(&v->told);pthread_mutex_unlock(&v->lock);break;}
    default:break;
    }
    if(v->page&&v->page->script)web_script_jobs(v->page->script);
}
static void frame(web_view_t *v,double now){
    web_page_t *p=v->page;if(!p||v->width<1||v->height<1)return;
    double due=p->script?web_script_next(p->script):INFINITY;if(p->worker){p->dirty=0;if(due==0)web_script_frame(p->script,now);return;}
    if(v->visible&&due==0)web_script_frame(p->script,now);
    if(v->visible)web_anims_tick(p,now);
    if(v->visible)web_moves_tick(p,now);
    web_videos_tick(now+2);if(v->page!=p)return;
    if(!p->dirty&&!(p->script&&due==0)&&p->next_picture>now)return;
    web_page_update(p);web_anims_tell(p);if(v->page!=p)return;
    web_script_observe(p->script);if(v->page!=p)return;
    if(v->visible){
        if(p->work.width!=v->width||p->work.height!=v->height){web_surface_free(&p->work);if(!web_surface_init(&p->work,v->width,v->height))return;p->dirty|=WEB_DIRTY_PAINT;}
        web_clip_t drawn;if(web_page_draw(p,&p->work,&drawn))publish(v,&p->work,drawn);
    }else p->dirty&=~WEB_DIRTY_PICTURE;
}
static void *work(void *arg){
    web_view_t *v=arg;
    for(;;){
        double now=web_clock(),due=v->timer;web_page_t *p=v->page;
        if(p){
            if(p->script){double s=web_script_next(p->script);if(s==0)s=v->visible?v->next_frame:now+1000;if(s<due)due=s;}
            double a=v->visible?fmin(web_anims_next(p),web_moves_next(p)):INFINITY;if(a<v->next_frame||p->dirty)a=v->next_frame;
            if(a<due)due=a;
            if(v->visible&&p->next_picture<due)due=p->next_picture;
            double m=web_videos_next();if(m<v->next_frame)m=v->next_frame;if(m<due)due=m;
        }
        pthread_mutex_lock(&v->lock);
        if(!v->first&&!v->quit&&due>now){
            int idle=p&&p->loaded&&!p->fetches&&!p->dirty&&!v->next&&!web_script_busy(p->script)&&due>now+30;
            if(idle&&!v->idle){v->idle=1;pthread_cond_broadcast(&v->told);}
            if(due==INFINITY)pthread_cond_wait(&v->ready,&v->lock);
            else{
                struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);double ms=due-now;if(ms>3600000)ms=3600000;
                long long ns=t.tv_nsec+(long long)(ms*1e6);t.tv_sec+=ns/1000000000;t.tv_nsec=ns%1000000000;pthread_cond_timedwait(&v->ready,&v->lock,&t);
            }
        }
        task_t *list=v->first;v->first=NULL;v->last=&v->first;int quit=v->quit;if(list)v->idle=0;pthread_mutex_unlock(&v->lock);
        if(quit){ /* what is left may hold memory of others: only calls are still made, after the pages are gone */
            if(v->next){web_page_t *n=v->next;v->next=NULL;web_page_free(n);}
            if(v->page){web_page_t *n=v->page;v->page=NULL;web_page_free(n);}
            for(task_t *t=list,*n;t;t=n){n=t->next;if(t->kind==TASK_CALL)t->fn(t->ctx);task_free(t);}
            return NULL;
        }
        for(task_t *t=list,*n;t;t=n){n=t->next;run(v,t);task_free(t);}
        now=web_clock();if(v->timer<=now)v->timer=INFINITY;
        if(v->page&&v->page->script)web_script_timers(v->page->script);
        if(v->page)web_page_check_load(v->page);
        now=web_clock();if(now>=v->next_frame){double slept=v->next_frame+15.5;frame(v,now);double end=web_clock();v->next_frame=slept>end?slept:end+(end-now>30?4:0.5);if(v->next_frame>end+15.5)v->next_frame=end+15.5;}
        if(v->state_changed){v->state_changed=0;tell(v);}
    }
}
/* ---- the public API ---- */
web_view_t *web_view_create(web_engine_t *e,void (*fn)(void *),void *ctx){
    web_view_t *v=calloc(1,sizeof(*v));if(!v)return NULL;
    v->engine=e;v->wake=fn;v->wake_ctx=ctx;v->last=&v->first;v->at=-1;v->next_step=-1;v->scripts=1;v->visible=1;v->scale=1;v->width=800;v->height=600;v->timer=INFINITY;v->screen=(web_screen_t){0,0,800,600,1024,768,1024,768};
    pthread_mutex_init(&v->lock,NULL);pthread_condattr_t c;pthread_condattr_init(&c);pthread_condattr_setclock(&c,CLOCK_MONOTONIC);pthread_cond_init(&v->ready,&c);pthread_cond_init(&v->told,&c);pthread_condattr_destroy(&c);
    pthread_attr_t a;pthread_attr_init(&a);pthread_attr_setstacksize(&a,4u<<20); /* deep documents and recursive scripts */
    int bad=pthread_create(&v->thread,&a,work,v);pthread_attr_destroy(&a);if(bad){free(v);return NULL;}
    return v;
}
web_engine_t *web_view_engine(web_view_t *v){return v->engine;}
int web_view_loads_left(web_view_t *);
void web_view_destroy(web_view_t *v){
    if(!v)return;
    pthread_mutex_lock(&v->lock);v->quit=1;pthread_cond_broadcast(&v->ready);pthread_cond_broadcast(&v->told);pthread_mutex_unlock(&v->lock);pthread_join(v->thread,NULL);
    /* Loads and pictures of the last page come back through the queue. */
    while(web_view_loads_left(v)){
        pthread_mutex_lock(&v->lock);while(!v->first)pthread_cond_wait(&v->ready,&v->lock);task_t *list=v->first;v->first=NULL;v->last=&v->first;pthread_mutex_unlock(&v->lock);
        for(task_t *t=list,*n;t;t=n){n=t->next;if(t->kind==TASK_CALL)t->fn(t->ctx);task_free(t);}
    }
    for(task_t *t=v->first,*n;t;t=n){n=t->next;task_free(t);}
    for(ask_t *a=v->asks,*n;a;a=n){n=a->next;if(!a->asked)web_request_free(&a->r);free(a->text);free(a);}
    for(int i=0;i<v->count;i++)entry_free(&v->history[i]);
    web_stores_leave(v->engine,v);free(v->history);free(v->save);web_surface_free(&v->front);free(v->eval_result);pthread_mutex_destroy(&v->lock);pthread_cond_destroy(&v->ready);pthread_cond_destroy(&v->told);free(v);
}
void web_view_save(web_view_t *v,const char *url,const char *name){task_t *t=task(TASK_SAVE);if(t){t->url=strdup(url);t->text=dup(name);push(v,t);}}
void web_view_navigate(web_view_t *v,const char *url){task_t *t=task(TASK_GO);if(t){t->url=strdup(url);push(v,t);}}
void web_view_load_html(web_view_t *v,const char *html,size_t n,const char *url){task_t *t=task(TASK_HTML);if(t){t->url=strdup(url);t->text=malloc(n+1);if(t->text){memcpy(t->text,html,n);t->text[n]=0;}t->size=n;push(v,t);}}
static void simple(web_view_t *v,int kind,int number){task_t *t=task(kind);if(t){t->number=number;push(v,t);}}
void web_view_history(web_view_t *v,int d){simple(v,TASK_HISTORY,d);}
void web_view_reload(web_view_t *v,int all){simple(v,TASK_RELOAD,all);}
void web_view_stop(web_view_t *v){__atomic_store_n(&v->halt,1,__ATOMIC_RELAXED);simple(v,TASK_STOP,0);}
void web_view_scripts(web_view_t *v,int on){simple(v,TASK_SCRIPTS,on);}
void web_view_show(web_view_t *v,int on){simple(v,TASK_SHOW,on);}
void web_view_focus(web_view_t *v,int on){simple(v,TASK_FOCUS,on);}
void web_view_do(web_view_t *v,int c){simple(v,TASK_DO,c);}
void web_view_find(web_view_t *v,const char *text,int back){task_t *t=task(TASK_FIND);if(t){t->text=dup(text);t->number=back;push(v,t);}}
void web_view_resize(web_view_t *v,int w,int h,float scale){task_t *t=task(TASK_SIZE);if(t){t->w=(float)(w<1?1:w);t->h=(float)(h<1?1:h);t->scale=scale>0?scale:1;push(v,t);}}
void web_view_screen(web_view_t *v,const web_screen_t *s){task_t *t=task(TASK_SCREEN);if(t){t->screen=*s;push(v,t);}}
void web_view_mouse(web_view_t *v,int type,int x,int y,int button,unsigned mods){task_t *t=task(TASK_MOUSE);if(t){t->e=(web_input_event_t){.type=type,.x=x,.y=y,.button=button,.mods=mods};push(v,t);}}
void web_view_wheel(web_view_t *v,int x,int y,float dx,float dy,unsigned mods){task_t *t=task(TASK_WHEEL);if(t){t->e=(web_input_event_t){.x=x,.y=y,.dx=dx,.dy=dy,.mods=mods};push(v,t);}}
void web_view_key(web_view_t *v,int down,const char *key,const char *code,const char *text,unsigned mods,int repeat){
    task_t *t=task(TASK_KEY);if(!t)return;
    t->e=(web_input_event_t){.down=down,.mods=mods,.repeat=repeat};snprintf(t->e.key,sizeof(t->e.key),"%s",key?key:"");snprintf(t->e.code,sizeof(t->e.code),"%s",code?code:"");snprintf(t->e.text,sizeof(t->e.text),"%s",text?text:"");push(v,t);
}
void web_view_paste(web_view_t *v,const char *text){task_t *t=task(TASK_TEXT);if(t){t->text=strdup(text);push(v,t);}}
void web_view_state(web_view_t *v,web_state_t *o){pthread_mutex_lock(&v->lock);*o=v->state;o->frames=v->frames;v->pending=0;pthread_mutex_unlock(&v->lock);}
const uint32_t *web_view_lock(web_view_t *v,int *w,int *h,int *stride,int damage[4]){
    pthread_mutex_lock(&v->lock);if(!v->front.px){pthread_mutex_unlock(&v->lock);return NULL;}
    *w=v->front.width;*h=v->front.height;*stride=v->front.stride;if(damage){memcpy(damage,v->damage,sizeof(v->damage));memset(v->damage,0,sizeof(v->damage));}return v->front.px;
}
void web_view_unlock(web_view_t *v){pthread_mutex_unlock(&v->lock);}
static int until(web_view_t *v,double end){ /* with the lock */
    double now=web_clock();if(now>=end)return 0;
    struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);long long ns=t.tv_nsec+(long long)((end-now)*1e6);t.tv_sec+=ns/1000000000;t.tv_nsec=ns%1000000000;pthread_cond_timedwait(&v->told,&v->lock,&t);return 1;
}
int web_view_wait(web_view_t *v,int ms){double end=web_clock()+ms;pthread_mutex_lock(&v->lock);int ok;while(!v->idle&&until(v,end))continue;ok=v->idle;pthread_mutex_unlock(&v->lock);return ok;}
char *web_view_eval(web_view_t *v,const char *script,int ms){
    static int serial;int id=__atomic_add_fetch(&serial,1,__ATOMIC_RELAXED);task_t *t=task(TASK_EVAL);if(!t)return NULL;
    t->text=strdup(script);t->number=id;push(v,t);double end=web_clock()+ms;pthread_mutex_lock(&v->lock);while(v->eval_done!=id&&until(v,end))continue;
    char *r=NULL;if(v->eval_done==id){r=v->eval_result;v->eval_result=NULL;}pthread_mutex_unlock(&v->lock);return r?r:strdup("!time is over");
}
char *web_address(const char *typed){
    while(*typed==' ')typed++;
    size_t n=strlen(typed);while(n&&typed[n-1]==' ')n--;
    if(!n)return NULL;
    char *s=strndup(typed,n),*o=NULL;if(!s)return NULL;
    if(*s=='/'){if(asprintf(&o,"file://%s",s)<0)o=NULL;}
    else if(web_url_is(s,"http")||web_url_is(s,"https")||web_url_is(s,"file")||web_url_is(s,"about")||web_url_is(s,"data"))o=web_url_resolve(NULL,s);
    else if(!strchr(s,' ')&&(strchr(s,'.')||!strncmp(s,"localhost",9))){int local=!strncmp(s,"localhost",9)||!strncmp(s,"127.",4)||!strncmp(s,"192.168.",8)||!strncmp(s,"10.",3);char *q;if(asprintf(&q,"%s://%s",local?"http":"https",s)>0){o=web_url_resolve(NULL,q);free(q);}}
    if(o&&web_url_is(o,"file")){char *q=web_url_resolve(NULL,o);free(o);o=q;}
    free(s);return o;
}
