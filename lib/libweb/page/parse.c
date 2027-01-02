/* Turning the text of a page into its document: scripts run where they
 * stand, the parser waits for those that are not there yet, document.write()
 * puts text in front of the rest. Interface: page.h. */
#include "page.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* A script that can't run at once. */
enum { ORDER_BLOCKING, ORDER_DEFER, ORDER_ASYNC, ORDER_QUEUE }; /* QUEUE: put in by a script with async=false */
typedef struct item { struct item *next; web_page_t *page; web_node_t *node; char *text,*url; size_t size; uint8_t order,ready,failed,module,running; web_module_t *graph; web_fetch_t *fetch; } item_t;
struct web_parser { char *text; size_t size,at; uint8_t open,busy,ended,again; item_t *items; int depth; };

static void parser_later(void *ctx){web_page_t *p=ctx;if(web_page_alive(p)&&p->parser){p->parser->again=0;web_parser_go(p);}}
static void later(web_page_t *p){if(!p->parser->again){p->parser->again=1;web_view_post(p->view,parser_later,p);}}
static item_t **items_of(web_page_t *p){return &p->parser->items;}
static void item_free(item_t *i){if(i->fetch)web_fetch_cancel(i->fetch);free(i->text);free(i->url);free(i);}
static void item_remove(web_page_t *p,item_t *i){for(item_t **q=items_of(p);*q;q=&(*q)->next)if(*q==i){*q=i->next;break;}}
int web_page_eval_ready(web_page_t *p){return p->waiting_sheets<=0;}

/* ---- running ---- */
static void module_done(void *ctx,int ok){item_t *i=ctx;web_page_t *p=i->page;web_node_t *n=i->node;int src=web_has(n,"src");item_remove(p,i);item_free(i);if(src)web_event(p,n,ok?"load":"error",0);if(p->parser)later(p);}
static void run(web_page_t *p,item_t *i){ /* frees it */
    if(i->module&&!i->failed){i->running=1;web_module_run(p->script,i->graph,module_done,i);return;}
    item_remove(p,i);int src=i->url!=NULL;web_node_t *n=i->node;
    web_script_run(p->script,n,i->text,i->size,i->url?i->url:p->url);
    item_free(i);if(src)web_event(p,n,"load",0);
}
static void fail(web_page_t *p,item_t *i){web_node_t *n=i->node;item_remove(p,i);item_free(i);web_event(p,n,"error",0);}
static void finish(web_page_t *p){ /* the text is over: deferred scripts in their order, then DOMContentLoaded */
    struct web_parser *q=p->parser;
    if(!p->interactive&&!q->ended){q->ended=1;web_event(p,(web_node_t *)p->document,"-interactive",0);}
    if(!p->interactive){
        for(;;){
            item_t *i=q->items;while(i&&i->order!=ORDER_DEFER)i=i->next;
            if(!i)break;
            if(i->running||!i->ready||!web_page_eval_ready(p))return;
            if(i->failed)fail(p,i);else run(p,i);
            if(p->parser!=q)return;
        }
        p->interactive=1;web_event(p,(web_node_t *)p->document,"-content",0);
        const char *h=strchr(p->url,'#');if(h)web_page_fragment(p,h);
    }
    web_page_check_load(p);
}
static void async_ready(web_page_t *p){
    struct web_parser *q=p->parser;
    for(item_t *i=q->items,*n;i;i=n){
        n=i->next;if(i->running||!i->ready||(i->order!=ORDER_ASYNC&&i->order!=ORDER_QUEUE))continue;
        if(i->order==ORDER_QUEUE){item_t *k=q->items;while(k->order!=ORDER_QUEUE)k=k->next;if(k!=i)continue;}
        if(i->failed)fail(p,i);else run(p,i);
        if(p->parser!=q)return;
        n=q->items; /* the list may be another one now */
    }
}
static void feed(web_page_t *p,const char *t,size_t n){p->collecting=1;lxb_html_document_parse_chunk(p->document,(const lxb_char_t *)t,n);p->collecting=0;}
void web_parser_go(web_page_t *p){
    struct web_parser *q=p->parser;if(!q)return;
    if(q->busy){later(p);return;}
    q->busy=1;double began=web_clock();
    for(;;){
        item_t *b=q->items;while(b&&b->order!=ORDER_BLOCKING)b=b->next;
        if(b){
            if(!b->ready||!web_page_eval_ready(p))break;
            if(b->failed)fail(p,b);else run(p,b);
            if(web_clock()-began>25&&!p->closing){later(p);break;}
            continue;
        }
        async_ready(p);if(p->parser==q)web_frames_tell(p);
        if(p->parser!=q)return;
        if(q->at>=q->size&&q->open){p->collecting=1;lxb_html_document_parse_chunk_end(p->document);p->collecting=0;q->open=0;web_page_take(p);web_page_dirty(p,WEB_DIRTY_BOXES);continue;}
        if(!q->open){q->busy=0;finish(p);return;}
        /* Up to the end of the next script. */
        size_t end=q->size;
        if(p->script)for(size_t i=q->at;i+8<q->size;){
            const char *s=memchr(q->text+i,'<',q->size-i-8);if(!s)break;
            if(s[1]=='/'&&!strncasecmp(s+2,"script",6)){const char *e=memchr(s,'>',q->size-(size_t)(s-q->text));end=e?(size_t)(e-q->text)+1:q->size;break;}
            i=(size_t)(s-q->text)+1;
        }
        size_t from=q->at;q->at=end;feed(p,q->text+from,end-from);
        web_parser_took(p);web_page_dirty(p,WEB_DIRTY_BOXES);
        if(web_clock()-began>25){later(p);break;}
    }
    q->busy=0;
}
/* A script whose end tag has just been read. */
void web_parser_took(web_page_t *p){
    lxb_html_tree_t *t=lxb_html_parser_tree(p->document->dom_document.parser);web_node_t *n=t->open_elements->length?t->open_elements->list[t->open_elements->length-1]:NULL;
    if(!n)return;
    web_node_t *s=n->last_child;
    web_page_take(p);
    if(!s||s->type!=LXB_DOM_NODE_TYPE_ELEMENT||s->local_name!=LXB_TAG_SCRIPT||!web_connected(p,s))return;
    web_script_prepare(p,s,1);
}
void web_parser_write(web_page_t *p,const char *text,size_t n){
    struct web_parser *q=p->parser;if(!q)return;
    if(!q->open){ /* document.open(): everything starts again */
        if(!p->interactive)return;
        web_page_reopen(p);q=p->parser;if(!q)return;
    }
    char *s=malloc(n+(q->size-q->at)+1);if(!s)return;
    memcpy(s,text,n);memcpy(s+n,q->text+q->at,q->size-q->at);size_t rest=q->size-q->at;
    free(q->text);q->text=s;q->at=0;q->size=n+rest;q->text[q->size]=0;if(q->depth>20)return;
    /* What was written is there at once, unless a script in it has to be waited for. */
    q->depth++;
    while(q->size-q->at>rest){
        item_t *b=q->items;while(b&&(b->order!=ORDER_BLOCKING||b->running))b=b->next;
        if(b)break;
        size_t stop=q->size-rest,end=stop;
        for(size_t i=q->at;i+8<stop;i++)if(q->text[i]=='<'&&q->text[i+1]=='/'&&!strncasecmp(q->text+i+2,"script",6)){const char *e=memchr(q->text+i,'>',stop-i);if(e)end=(size_t)(e-q->text)+1;break;}
        size_t from=q->at;q->at=end;feed(p,q->text+from,end-from);web_parser_took(p);web_page_dirty(p,WEB_DIRTY_BOXES);
        rest=rest<q->size-q->at?rest:q->size-q->at;
    }
    q->depth--;
}

/* ---- scripts ---- */
static void text_ready(void *ctx,web_fetch_t *f,int event){
    item_t *i=ctx;web_page_t *p=f->page;if(event!=WEB_LOAD_DONE)return;
    i->fetch=NULL;i->ready=1;char *type=web_fetch_header(f,"content-type"),*sri=web_attr(i->node,"integrity"),*charset=web_attr(i->node,"charset");
    int ok=f->status>=200&&f->status<300&&!(type&&(!strncasecmp(type,"image/",6)||!strncasecmp(type,"audio/",6)||!strncasecmp(type,"video/",6)||!strncasecmp(type,"text/csv",8)))&&web_page_cors_of(p,i->node,f)&&web_sri_verify(sri,f->body,f->size);
    if(ok)i->text=web_decode_text(f->body,f->size,type,charset&&*charset?charset:p->charset,&i->size);
    if(!i->text){i->failed=1;if(f->status)p->failed_loads++;web_page_log(p,"error","Cannot load the script %.300s (%d %s)",f->url,f->status,f->error);}
    free(type);free(sri);free(charset);web_parser_go(p);
}
static void graph_ready(void *ctx,int ok){item_t *i=ctx;i->ready=1;i->failed=!ok;if(i->page->parser)later(i->page);}
static int is_script(const char *t){
    static const char *const js[]={"text/javascript","application/javascript","text/ecmascript","application/ecmascript","application/x-javascript","text/x-javascript","text/jscript","text/javascript1.5","text/livescript"};
    if(!t||!*t)return 1;
    size_t n=strcspn(t,"; ");for(size_t i=0;i<sizeof(js)/sizeof(*js);i++)if(strlen(js[i])==n&&!strncasecmp(t,js[i],n))return 1;
    return 0;
}
int web_script_prepare(web_page_t *p,web_node_t *n,int parsing){
    web_extra_t *e=web_extra(n);if(!e||e->started||!web_page_talks(p)||!p->parser)return 0;
    char *type=web_attr(n,"type"),*src=web_attr(n,"src");size_t size=0;char *text=NULL,*nonce=NULL;int module=type&&!strcasecmp(type,"module"),map=type&&!strcasecmp(type,"importmap"),wait=0;
    if(!type){char *l=web_attr(n,"language");if(l&&*l){char b[60];snprintf(b,sizeof(b),"text/%s",l);if(!is_script(b)){free(l);goto out;}}free(l);}
    if(!module&&!map&&!is_script(type))goto out;
    if(!src){text=web_text(n,&size);if(!text||!size)goto out;}
    if(!web_connected(p,n))goto out;
    e->started=1;if(!parsing)e->parsed=0;
    if(!module&&!map&&web_has(n,"nomodule"))goto out;
    nonce=web_attr(n,"nonce");
    if(!src){web_csp_ask_t a={.nonce=nonce,.source=text,.length=size,.dynamic=!parsing};if(!web_csp_allow(&p->csp,CSP_SCRIPT,p->url,&a)){web_page_log(p,"error","The policy of the page blocks a script in it");goto out;}}
    if(map){if(text)web_script_import_map(p->script,text,size);goto out;}
    if(!src&&!module&&(!parsing||web_page_eval_ready(p))){web_script_run(p->script,n,text,size,p->url);goto out;}
    item_t *i=calloc(1,sizeof(*i));if(!i)goto out;
    i->page=p;i->node=n;i->module=(uint8_t)module;item_t **end=items_of(p);while(*end)end=&(*end)->next;
    if(src){
        i->url=*src?web_url_resolve(p->base,src):NULL;
        if(!i->url||!web_page_may(p,WEB_FOR_SCRIPT,i->url,n)){item_free(i);web_event(p,n,"error",0);goto out;}
    }
    int async=web_has(n,"async")||(!parsing&&!e->opened); /* opened: async=false was set on an element of a script */
    i->order=(uint8_t)(async?ORDER_ASYNC:!parsing?ORDER_QUEUE:module||(src&&web_has(n,"defer"))?ORDER_DEFER:ORDER_BLOCKING);*end=i;
    if(module)i->graph=web_module_load(p->script,n,i->url?i->url:p->url,i->url?NULL:text,size,graph_ready,i);
    else if(src){i->fetch=web_page_fetch_of(p,n,i->url,WEB_FOR_SCRIPT,text_ready,i);if(!i->fetch){i->ready=i->failed=1;}}
    else{i->text=text;i->size=size;text=NULL;i->ready=1;}
    wait=i->order==ORDER_BLOCKING;
out:
    free(type);free(src);free(text);free(nonce);return wait;
}
/* ---- */
int web_parser_stopped(const web_page_t *p){for(const item_t *i=p->parser?p->parser->items:NULL;i;i=i->next)if(i->order==ORDER_BLOCKING)return 1;return 0;} /* at a script that is not there yet */
int web_parser_waits(web_page_t *p){ /* for the load event */
    struct web_parser *q=p->parser;if(!q)return 0;
    if(q->open||!p->interactive)return 1;
    return q->items!=NULL;
}
int web_parser_start(web_page_t *p,char *text,size_t n){
    struct web_parser *q=calloc(1,sizeof(*q));if(!q){free(text);return 0;}
    web_parser_free(p);p->parser=q;q->text=text;q->size=n;
    if(lxb_html_document_parse_chunk_begin(p->document))return 0;
    q->open=1;lxb_html_parser_scripting_set(p->document->dom_document.parser,web_page_talks(p));p->document->dom_document.scripting=web_page_talks(p);return 1;
}
void web_parser_restart(web_page_t *p,char *text){
    struct web_parser *q=p->parser;if(!q){free(text);return;}
    free(q->text);q->text=text;q->size=q->at=0;q->ended=0;if(!lxb_html_document_parse_chunk_begin(p->document))q->open=1;
}
void web_parser_free(web_page_t *p){
    struct web_parser *q=p->parser;if(!q)return;
    p->parser=NULL;for(item_t *i=q->items,*n;i;i=n){n=i->next;item_free(i);}
    free(q->text);free(q);
}
