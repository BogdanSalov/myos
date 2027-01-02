/* What the page itself gives to its scripts: addresses, history, timers,
 * forms, frames, bytes and text, random numbers and digests, blobs.
 * Interface: core.h; the Web API over it is in js/. */
#include "core.h"
#include <mbedtls/aes.h>
#include <mbedtls/gcm.h>
#include <mbedtls/hkdf.h>
#include <mbedtls/md.h>
#include <mbedtls/pkcs5.h>
#include <lexbor/encoding/encoding.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

#define FN(name) static WEB_FN(name)
#define PUSH(v) JS_SetPropertyUint32(c,r,u++,(v))
#define BOOL(x) JS_NewBool(c,(x)!=0)
#define NUM(x) JS_NewFloat64(c,(double)(x))
#define TEXT(i,name) char *name=web_js_dup(c,ARG(i));if(!name)return JS_EXCEPTION
static int32_t whole(JSContext *c,JSValueConst v){int32_t i=0;if(JS_ToInt32(c,&i,v))JS_FreeValue(c,JS_GetException(c));return i;}
/* ---- time ---- */
FN(now){WEB_SCRIPT(c);return NUM(floor((web_clock()-(double)p->started)*10)/10);}
FN(timer){ /* (function or text, ms, arguments or undefined, repeat) -> id */
    WEB_SCRIPT(c);double ms=web_num(c,ARG(1),0);if(ms<0)ms=0;if(ms>2147483647)ms=0;
    if(s->nesting>5&&ms<4)ms=4;
    if(WEB_GROW(s->timers,s->timer_capacity,s->timer_count+1))return JS_ThrowOutOfMemory(c);
    s->timers[s->timer_count++]=(web_timer_t){.id=++s->timer_id,.nesting=s->nesting,.due=web_clock()+ms,.every=JS_ToBool(c,ARG(3))>0?ms:-1,.fn=JS_DupValue(c,ARG(0)),.args=JS_DupValue(c,ARG(2))};return JS_NewUint32(c,s->timer_id);
}
FN(clear){WEB_SCRIPT(c);uint32_t id=(uint32_t)whole(c,ARG(0));for(size_t i=0;i<s->timer_count;i++)if(s->timers[i].id==id){web_timer_t t=s->timers[i];s->timers[i]=s->timers[--s->timer_count];JS_FreeValue(c,t.fn);JS_FreeValue(c,t.args);break;}return JS_UNDEFINED;}
/* ---- what has to run after the script that runs now ---- */
typedef struct web_after { struct web_after *next; web_script_t *s; JSValue fn,args; } after_t; /* s NULL: the page is gone */
static void after(void *x){
    after_t *o=x;web_script_t *s=o->s;if(!s){free(o);return;}
    JSContext *c=s->ctx;JSValue fn=o->fn,args=o->args,v[16];uint32_t k=0;for(after_t **at=&s->afters;*at;at=&(*at)->next)if(*at==o){*at=o->next;break;}
    free(o);JSValue l=JS_GetPropertyStr(c,args,"length");JS_ToUint32(c,&k,l);if(k>16)k=16;
    for(uint32_t i=0;i<k;i++)v[i]=JS_GetPropertyUint32(c,args,i);
    web_script_enter(s);JSValue r=JS_Call(c,fn,JS_UNDEFINED,(int)k,v);if(JS_IsException(r))web_report(s);
    JS_FreeValue(c,r);for(uint32_t i=0;i<k;i++)JS_FreeValue(c,v[i]);
    JS_FreeValue(c,fn);JS_FreeValue(c,args);web_reactions(s);web_script_leave(s);
}
void web_afters_free(web_script_t *s){for(after_t *o=s->afters,*n;o;o=n){n=o->next;o->s=NULL;JS_FreeValue(s->ctx,o->fn);JS_FreeValue(s->ctx,o->args);}s->afters=NULL;}
FN(task){ /* (function, [arguments]) */
    WEB_SCRIPT(c);if(p->closing)return JS_UNDEFINED;
    after_t *o=malloc(sizeof(*o));if(!o)return JS_ThrowOutOfMemory(c);
    *o=(after_t){s->afters,s,JS_DupValue(c,ARG(0)),JS_DupValue(c,ARG(1))};s->afters=o;web_view_post(p->view,after,o);return JS_UNDEFINED;
}
FN(want_frame){WEB_SCRIPT(c);s->wants_frame=1;return JS_UNDEFINED;}
FN(want_observe){WEB_SCRIPT(c);if(n){s->observes=JS_ToBool(c,a[0])>0;if(!s->observes)return JS_UNDEFINED;}s->wants_observe=1;return JS_UNDEFINED;}
FN(console){WEB_SCRIPT(c);TEXT(0,level);TEXT(1,t);if(p->engine->log)p->engine->log(level,t);if(!strcmp(level,"error"))p->script_errors++;free(level);free(t);return JS_UNDEFINED;}
/* ---- the page and its address ---- */
FN(info){
    WEB_SCRIPT(c);const char *k=JS_ToCString(c,ARG(0));if(!k)return JS_EXCEPTION;
    JSValue r=JS_UNDEFINED;
#define IS(t) !strcmp(k,t)
    if(IS("url"))r=web_js_str(c,p->url);else if(IS("base"))r=web_js_str(c,p->base);else if(IS("referrer"))r=JS_NewString(c,p->referrer?p->referrer:"");else if(IS("origin"))r=web_take_str(c,web_page_origin(p));
    else if(IS("type"))r=JS_NewString(c,p->type&&*p->type?p->type:"text/html");else if(IS("charset"))r=JS_NewString(c,p->charset?p->charset:"UTF-8");else if(IS("quirks"))r=BOOL(p->document->dom_document.compat_mode==LXB_DOM_DOCUMENT_CMODE_QUIRKS);
    else if(IS("ready"))r=JS_NewString(c,p->loaded?"complete":p->interactive||(p->document&&!p->parser)?"interactive":"loading");else if(IS("visible"))r=BOOL(web_view_visible(p->view));else if(IS("focused"))r=BOOL(p->window_focus);
    else if(IS("agent"))r=JS_NewString(c,p->engine->agent);else if(IS("languages"))r=JS_NewString(c,p->engine->languages);else if(IS("current"))r=JS_DupValue(c,s->current);
    else if(IS("width"))r=NUM(p->width);else if(IS("height"))r=NUM(p->height);else if(IS("scale"))r=NUM(p->scale);else if(IS("scrollX"))r=NUM(p->scroll_x);else if(IS("scrollY"))r=NUM(p->scroll_y);
    else if(IS("started"))r=NUM((double)time(NULL)*1000-(web_clock()-(double)p->started));else if(IS("history"))r=JS_NewInt32(c,web_view_length(p->view));else if(IS("state"))r=web_js_str(c,p->up?NULL:web_view_entry_state(p->view));
    else if(IS("module"))r=BOOL(p->worker&&p->worker->module);else if(IS("status"))r=JS_NewInt32(c,p->status);else if(IS("opaque"))r=BOOL(p->opaque);else if(IS("secure")){char *o=web_page_origin(p);r=BOOL(p->local||(o&&(!strncmp(o,"https:",6)||!strncmp(o,"http://localhost",16)||!strncmp(o,"http://127.0.0.1",16))));free(o);}
    else if(IS("document"))r=web_wrap(c,(web_node_t *)p->document);else if(IS("frame"))r=p->up&&p->up->script?web_wrap(c,p->frame_node):JS_NULL;else if(IS("fullscreen"))r=web_wrap(c,p->fullscreen);
    else if(IS("activated")){const web_page_t *k=p;while(k->up)k=k->up;r=BOOL(k->activated||p->activated);}
    else if(IS("painted"))r=BOOL(p->painted);else if(IS("processors"))r=JS_NewInt32(c,(int)sysconf(_SC_NPROCESSORS_ONLN));else if(IS("memory")){double g=(double)sysconf(_SC_PHYS_PAGES)*(double)sysconf(_SC_PAGESIZE)/1073741824,m=0.25;while(m<8&&m*1.5<g)m*=2;r=NUM(m);}
    else if(IS("zone")){const char *z=getenv("TZ");r=web_js_str(c,z&&*z?z:NULL);}
    else if(IS("screen")){const web_screen_t *w=web_view_screen_of(p->view);r=JS_NewArray(c);uint32_t u=0;PUSH(JS_NewInt32(c,w->x));PUSH(JS_NewInt32(c,w->y));PUSH(JS_NewInt32(c,w->width));PUSH(JS_NewInt32(c,w->height));PUSH(JS_NewInt32(c,w->screen_width));PUSH(JS_NewInt32(c,w->screen_height));PUSH(JS_NewInt32(c,w->available_width));PUSH(JS_NewInt32(c,w->available_height));}
    JS_FreeCString(c,k);return r;
}
FN(resolve){WEB_SCRIPT(c);char *b=JS_IsString(ARG(0))?web_js_dup(c,a[0]):strdup(p->base?p->base:"about:blank");char *t=web_js_dup(c,ARG(1));if(!t){free(b);return JS_EXCEPTION;}char *o=web_url_resolve(b,t);free(b);free(t);return web_take_str(c,o);} /* null: not valid */
FN(split){ /* [href, protocol, username, password, host, hostname, port, pathname, search, hash, origin] */
    TEXT(0,t);web_url_parts_t u;int bad=web_url_split(t,&u);free(t);if(bad)return JS_NULL;
    JSValue r=JS_NewArray(c);char *const *v=(char *const *)&u;for(uint32_t i=0;i<11;i++)JS_SetPropertyUint32(c,r,i,JS_NewString(c,v[i]?v[i]:""));web_url_parts_free(&u);return r;
}
FN(cookie){WEB_SCRIPT(c);return p->opaque?JS_NewString(c,""):web_take_str(c,web_loader_cookies(p->engine->loader,p->url));}
FN(set_cookie){WEB_SCRIPT(c);TEXT(0,t);if(!p->opaque)web_loader_set_cookie(p->engine->loader,p->url,t);free(t);return JS_UNDEFINED;}
typedef struct { web_page_t *p; char *url,*target; int replace; } going_t;
static void go(void *x){going_t *g=x;if(web_page_alive(g->p)&&!g->p->closing)web_page_navigate(g->p,g->url,g->target,g->replace,NULL);free(g->url);free(g->target);free(g);}
FN(navigate){ /* (address, target or null, replace): after the script; a fragment of this page at once */
    WEB_SCRIPT(c);TEXT(0,t);char *url=web_url_resolve(p->base,t);free(t);if(!url)return web_dom_error(c,"SyntaxError","The address is not valid");
    char *target=JS_IsString(ARG(1))?web_js_dup(c,a[1]):NULL;size_t k=strcspn(p->url,"#");int here=!target&&url[k]=='#'&&!strncmp(url,p->url,k);
    if(here){web_page_navigate(p,url,NULL,JS_ToBool(c,ARG(2))>0,NULL);free(url);return JS_UNDEFINED;}
    going_t *g=calloc(1,sizeof(*g));if(!g){free(url);free(target);return JS_ThrowOutOfMemory(c);}
    *g=(going_t){p,url,target,JS_ToBool(c,ARG(2))>0};web_view_post(p->view,go,g);return JS_UNDEFINED;
}
FN(reload){WEB_SCRIPT(c);if(p->up)return JS_UNDEFINED;web_view_reload(p->view,0);return JS_UNDEFINED;}
FN(step){WEB_SCRIPT(c);int d=whole(c,ARG(0));if(d)web_view_step(p->view,d);else web_view_reload(p->view,0);return JS_UNDEFINED;}
FN(push_state){ /* (state as text, address or null, replace) */
    WEB_SCRIPT(c);char *state=JS_IsString(ARG(0))?web_js_dup(c,a[0]):NULL,*url=NULL;
    if(!JS_IsNull(ARG(1))&&!JS_IsUndefined(ARG(1))){char *t=web_js_dup(c,a[1]);url=t?web_url_resolve(p->base,t):NULL;free(t);if(!url||(!web_url_same_origin(url,p->url)&&strcmp(url,p->url)&&!(web_url_is(p->url,"file")&&!strncmp(url,p->url,strcspn(p->url,"?#"))))){free(url);free(state);return web_dom_error(c,"SecurityError","The address belongs to another origin");}}
    if(!p->up)web_view_entry(p->view,url?url:p->url,state,JS_ToBool(c,ARG(2))>0);
    if(url){free(p->url);p->url=url;free(p->base);p->base=strdup(url);web_node_t *r=web_page_root(p);for(web_node_t *q=r;q;q=web_next(q,r))if(web_is(q,LXB_TAG_BASE)){char *h=web_attr(q,"href"),*b=h?web_url_resolve(url,h):NULL;if(b){free(p->base);p->base=b;}free(h);break;}}
    free(state);return JS_UNDEFINED;
}
FN(write_text){WEB_SCRIPT(c);size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;web_parser_write(p,t,k);JS_FreeCString(c,t);web_reactions(s);return JS_UNDEFINED;}
FN(reopen){WEB_SCRIPT(c);if(p->interactive)web_page_reopen(p);return JS_UNDEFINED;}
/* ---- asking the person ---- */
FN(dialog){ /* (0 alert, 1 confirm, 2 prompt, text, default) */
    WEB_SCRIPT(c);static const int kinds[]={WEB_ASK_ALERT,WEB_ASK_CONFIRM,WEB_ASK_PROMPT};int k=whole(c,ARG(0));char *t=web_js_dup(c,ARG(1)),*v=JS_IsString(ARG(2))?web_js_dup(c,a[2]):NULL;if(k<0||k>2||!t){free(t);free(v);return JS_EXCEPTION;}
    web_page_update(p);web_request_t r={.kind=kinds[k],.text=t,.value=v};int ok;double began=web_clock();char *o=web_view_ask_wait(p->view,&r,&ok);s->heap->deadline+=web_clock()-began;free(t);free(v);
    JSValue q=k==0?JS_UNDEFINED:k==1?BOOL(ok):ok?JS_NewString(c,o?o:""):JS_NULL;free(o);return q;
}
FN(copy){WEB_SCRIPT(c);TEXT(0,t);web_request_t r={.kind=WEB_ASK_COPY,.text=t};web_view_ask(p->view,&r,NULL,NULL);free(t);return JS_UNDEFINED;}
FN(open_tab){WEB_SCRIPT(c);TEXT(0,t);char *u=web_url_resolve(p->base,t);free(t);if(u){web_request_t r={.kind=WEB_ASK_OPEN,.url=u};web_view_ask(p->view,&r,NULL,NULL);}free(u);return JS_UNDEFINED;}
FN(print_page){WEB_SCRIPT(c);web_page_print(p);return JS_UNDEFINED;}
FN(close_tab){WEB_SCRIPT(c);web_request_t r={.kind=WEB_ASK_CLOSE};web_view_ask(p->view,&r,NULL,NULL);return JS_UNDEFINED;}
/* ---- forms ---- */
#define NODE(i,name) web_node_t *name=web_node_of(ARG(i));if(!name)return JS_ThrowTypeError(c,"The argument is not a node");WEB_SCRIPT(c);p=name->owner_document->user
FN(value){NODE(0,k);return web_take_str(c,web_field_value(k));}
FN(set_value){NODE(0,k);TEXT(1,t);web_field_set(p,k,t);free(t);return JS_UNDEFINED;}
FN(checked){NODE(0,k);return BOOL(web_field_checked(k));}
FN(check){NODE(0,k);web_field_check(p,k,JS_ToBool(c,ARG(1))>0);return JS_UNDEFINED;}
FN(mixed){NODE(0,k);web_field_t *f=web_field(k);if(!f)return JS_FALSE;if(n>1){f->mixed=JS_ToBool(c,a[1])>0;web_page_dirty(p,WEB_DIRTY_CONTROLS|WEB_DIRTY_PAINT);}return BOOL(f->mixed);}
FN(option_on){NODE(0,k);return BOOL(web_option_on(k));}
FN(choose){NODE(0,k);web_select_choose(p,k,web_node_of(ARG(1)),JS_ToBool(c,ARG(2))>0);return JS_UNDEFINED;}
FN(chosen){NODE(0,k);return web_wrap(c,web_select_option(k));}
FN(form_of){NODE(0,k);return web_wrap(c,web_form_of(p,k));}
FN(submit){NODE(0,k);web_form_submit(p,k,web_node_of(ARG(1)),JS_ToBool(c,ARG(2))>0);return JS_UNDEFINED;}
FN(reset){NODE(0,k);web_form_reset(p,k);return JS_UNDEFINED;}
FN(problem){NODE(0,k);char b[200]="";const char *q=web_field_problem(p,k,b,sizeof(b));if(!q)return JS_NULL;JSValue r=JS_NewArray(c);uint32_t u=0;PUSH(JS_NewString(c,q));PUSH(JS_NewString(c,b));return r;}
FN(custom_error){NODE(0,k);web_field_t *f=web_field(k);char *t=web_js_dup(c,ARG(1));if(f){free(f->custom_error);f->custom_error=t&&*t?t:NULL;if(!f->custom_error)free(t);}else free(t);web_page_dirty(p,WEB_DIRTY_CONTROLS|WEB_DIRTY_PAINT);return JS_UNDEFINED;}
FN(disabled){NODE(0,k);return BOOL(web_field_disabled(k));}
static uint32_t to_bytes(const char *t,int32_t units){const char *q=t;while(*q&&units>0){unsigned char x=(unsigned char)*q;int k=x<0x80?1:x<0xe0?2:x<0xf0?3:4;units-=k==4?2:1;while(k--&&*q)q++;}return (uint32_t)(q-t);}
static int32_t to_units(const char *t,uint32_t bytes){int32_t u=0;for(uint32_t i=0;t[i]&&i<bytes;){unsigned char x=(unsigned char)t[i];int k=x<0x80?1:x<0xe0?2:x<0xf0?3:4;u+=k==4?2:1;i+=(uint32_t)k;}return u;}
FN(field_range){ /* (field) -> [start, end, backwards]; (field, start, end, backwards) */
    NODE(0,k);web_field_t *f=web_field(k);char *v=web_field_value(k);if(!f||!v){free(v);return JS_NULL;}
    if(n>1){f->anchor=to_bytes(v,whole(c,a[1]));f->caret=to_bytes(v,whole(c,ARG(2)));if(JS_ToBool(c,ARG(3))>0){uint32_t t=f->anchor;f->anchor=f->caret;f->caret=t;}free(v);web_page_dirty(p,WEB_DIRTY_PAINT);return JS_UNDEFINED;}
    int32_t x=to_units(v,f->anchor),y=to_units(v,f->caret);free(v);JSValue r=JS_NewArray(c);uint32_t u=0;PUSH(JS_NewInt32(c,x<y?x:y));PUSH(JS_NewInt32(c,x<y?y:x));PUSH(BOOL(y<x));return r;
}
FN(form_data){ /* (form, button or null) -> [name, value, file name or null, path or bytes, type, ...] */
    NODE(0,k);size_t count;web_entry_t *e=web_form_data(p,k,web_node_of(ARG(1)),&count);JSValue r=JS_NewArray(c);uint32_t u=0;
    for(size_t i=0;i<count;i++){PUSH(JS_NewString(c,e[i].name));PUSH(web_js_str(c,e[i].value));PUSH(web_js_str(c,e[i].file));PUSH(web_js_str(c,e[i].type));}
    web_entries_free(e,count);return r;
}
FN(files){NODE(0,k);web_field_t *f=web_field(k);(void)p;return f?web_js_str(c,f->files):JS_NULL;}
FN(read_file){ /* a file the person chose: [bytes, time] */
    WEB_SCRIPT(c);TEXT(0,t);int ok=0;for(size_t i=0;i<p->extra_count&&!ok;i++){web_field_t *f=p->extras[i]->field;const char *q=f&&f->files?strstr(f->files,t):NULL;size_t z=strlen(t);if(q&&(q==f->files||q[-1]=='\n')&&(!q[z]||q[z]=='\n'))ok=1;}
    FILE *f=ok?fopen(t,"rb"):NULL;free(t);if(!f)return JS_NULL;
    char *b=NULL;size_t used=0,cap=0;for(;;){if(WEB_GROW(b,cap,used+65536))break;size_t z=fread(b+used,1,65536,f);used+=z;if(z<65536)break;}
    fclose(f);JSValue r=web_buffer(c,b,used);free(b);return r;
}
FN(picture){ /* (img) -> [address, state: 0 on the way 1 there 2 failed, width, height] */
    NODE(0,k);web_extra_t *e=web_extra_of(k);const char *url=web_img_url(p,k);float w=0,h=0;int state=e&&url?e->loaded:url?0:1;web_picture_t *q=p->pictures;while(q&&url&&strcmp(q->url,url))q=q->next;
    if(q&&url&&q->state==1){if(q->svg){float r;web_svg_size(q->svg,&w,&h,&r);if(r>0&&!w&&!h){w=300;h=300/r;}}else{w=(float)q->image->width;h=(float)q->image->height;}state=1;}else if(q&&url&&q->state==2)state=2;
    JSValue r=JS_NewArray(c);uint32_t u=0;PUSH(JS_NewString(c,url?url:""));PUSH(JS_NewInt32(c,state));PUSH(NUM(w));PUSH(NUM(h));return r;
}
FN(parsed){NODE(0,k);(void)p;web_extra_t *e=web_extra_of(k);return BOOL(e&&e->parsed);}
FN(opened){NODE(0,k);(void)p;web_extra_t *e=web_extra(k);if(e){if(n>1)e->opened=JS_ToBool(c,a[1])>0;return BOOL(e->opened);}return JS_FALSE;} /* script.async=false */
/* ---- frames ---- */
static web_page_t *page_number(web_page_t *p,uint32_t id){return web_page_by_serial(id)&&web_page_by_serial(id)->view==p->view?web_page_by_serial(id):NULL;}
static int friends(const web_page_t *x,const web_page_t *y){if(x==y)return 1;char *m=web_page_origin(x),*o=web_page_origin(y);int same=m&&o&&!strcmp(m,o)&&(strcmp(m,"null")||(x->local&&y->local&&!x->opaque&&!y->opaque));free(m);free(o);return same;}
FN(window_id){ /* 0 this, 1 parent, 2 top, (3, number) the parent of that one, or the element of a frame -> number, 0: none */
    WEB_SCRIPT(c);web_node_t *k=web_node_of(ARG(0));web_page_t *o=NULL;
    if(k){web_extra_t *e=web_extra_of(k);o=e?e->frame:NULL;}else{int w=whole(c,ARG(0));o=p;if(w==1&&p->up)o=p->up;if(w==2)while(o->up)o=o->up;if(w==3){o=page_number(p,(uint32_t)whole(c,ARG(1)));if(o&&o->up)o=o->up;}}
    return JS_NewUint32(c,o?o->serial:0);
}
FN(window_of){WEB_SCRIPT(c);web_page_t *o=page_number(p,(uint32_t)whole(c,ARG(0)));return o&&o->script&&friends(p,o)?JS_GetGlobalObject(o->script->ctx):JS_NULL;} /* the global object when this page may touch it */
FN(frame_numbers){ /* (number, name): the frames of a page, or only those with this name */
    WEB_SCRIPT(c);char *want=n>1?web_js_dup(c,a[1]):NULL;web_page_t *o=n?page_number(p,(uint32_t)whole(c,a[0])):p;JSValue r=JS_NewArray(c);uint32_t u=0,count=0;web_page_t *list[256];
    for(web_page_t *f=o?o->frames:NULL;f&&count<256;f=f->next_frame)if(!want||(f->frame_node&&web_attr_is(f->frame_node,"name",want)))list[count++]=f;
    while(count--)PUSH(JS_NewUint32(c,list[count]->serial));
    free(want);return r;
}
FN(caller){WEB_SCRIPT(c);web_heap_t *h=s->heap;web_script_t *k=h->depth>0&&h->depth<=64?h->entered[h->depth-1]:s;return JS_NewUint32(c,k->page->serial);} /* the page whose script runs, not the one whose function this is */
FN(target_of){ /* the name of a frame -> number, 0: there is none */
    WEB_SCRIPT(c);TEXT(0,t);web_page_t *o=p,*stack[64];int k=0;while(o->up)o=o->up;stack[k++]=o;o=NULL;
    if(!strcasecmp(t,"_self"))o=p;else if(!strcasecmp(t,"_parent"))o=p->up?p->up:p;else if(!strcasecmp(t,"_top"))o=stack[0];
    else while(k&&!o){web_page_t *q=stack[--k];if(q->frame_node&&web_attr_is(q->frame_node,"name",t))o=q;for(web_page_t *f=q->frames;f&&k<64;f=f->next_frame)stack[k++]=f;}
    free(t);return JS_NewUint32(c,o?o->serial:0);
}
FN(frame_element){WEB_SCRIPT(c);return p->up&&p->frame_node&&friends(p,p->up)?web_wrap(c,p->frame_node):JS_NULL;}
FN(window_name){ /* of a frame its attribute, of a tab what scripts gave it */
    WEB_SCRIPT(c);
    if(n){if(!p->up){TEXT(0,t);web_store_set(p,1,"\1name",t);free(t);}return JS_UNDEFINED;}
    char *t=p->up?web_attr(p->frame_node,"name"):web_store_get(p,1,"\1name");JSValue r=JS_NewString(c,t?t:"");free(t);return r;
}
FN(post){ /* (number, data, origin, number of the sender): into the realm of the other page; 0: it is gone */
    WEB_SCRIPT(c);web_page_t *o=page_number(p,(uint32_t)whole(c,ARG(0))),*from=page_number(p,(uint32_t)whole(c,ARG(3)));if(!o||!o->script)return JS_FALSE;
    if(!from)from=p;
    char *want=web_js_dup(c,ARG(2)),*is=web_page_origin(o);int ok=want&&is&&(!strcmp(want,"*")||!strcmp(want,is)||(!strcmp(want,"/")&&friends(from,o)));free(want);free(is);if(!ok)return JS_FALSE;
    JSContext *q=o->script->ctx;JSValue v[3]={JS_DupValue(c,ARG(1)),web_take_str(q,web_page_origin(from)),JS_NewUint32(q,from->serial)};JS_FreeValue(q,web_call_hook(o->script,HOOK_message,3,v));return JS_TRUE;
}
/* ---- code ---- */
FN(compile){ /* (text, name, parameter, element): an onclick="" as a function that sees the element, its form and the document */
    WEB_SCRIPT(c);web_node_t *k=web_node_of(ARG(3));TEXT(0,t);char *name=web_js_dup(c,ARG(1)),*param=web_js_dup(c,ARG(2)),*o=NULL;size_t z=0;
    web_csp_ask_t q={.source=t,.length=strlen(t)};if(!web_csp_allow(&p->csp,CSP_SCRIPT_ATTR,p->url,&q)){web_page_log(p,"error","The policy of the page blocks an on%s attribute",name?name:"");free(t);free(name);free(param);return JS_NULL;}
    FILE *f=open_memstream(&o,&z);if(f){fprintf(f,"(function(e,f,d){with(d){with(f){with(e){return function on%s(%s){%s\n}}}}})",name?name:"",param?param:"event",t);fclose(f);}
    free(t);free(name);free(param);if(!o)return JS_ThrowOutOfMemory(c);
    JSValue m=JS_Eval(c,o,z,p->url,JS_EVAL_TYPE_GLOBAL);free(o);if(JS_IsException(m))return m;
    JSValue none=JS_NewObject(c),v[3]={k?web_wrap(c,k):JS_DupValue(c,none),JS_DupValue(c,none),web_wrap(c,(web_node_t *)p->document)};web_node_t *form=k?web_form_of(p,k):NULL;if(form&&form!=k){JS_FreeValue(c,v[1]);v[1]=web_wrap(c,form);}
    JSValue r=JS_Call(c,m,JS_UNDEFINED,3,v);for(int i=0;i<3;i++)JS_FreeValue(c,v[i]);JS_FreeValue(c,none);JS_FreeValue(c,m);return r;
}
/* ---- text and bytes ---- */
FN(encode){(void)self;size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;JSValue r=web_buffer(c,t,k);JS_FreeCString(c,t);return r;} /* to UTF-8 */
FN(decode){ /* (bytes, encoding, fatal) -> text; null when it is fatal */
    (void)self;size_t k;uint8_t *b=web_bytes(c,ARG(0),&k);char *e=web_js_dup(c,ARG(1)),*type=NULL;if(!e)return JS_EXCEPTION;
    if(JS_ToBool(c,ARG(2))>0&&!strcasecmp(e,"utf-8"))for(size_t i=0;i<k;){unsigned char x=b[i];size_t z=x<0x80?1:x>=0xc2&&x<0xe0?2:x>=0xe0&&x<0xf0?3:x>=0xf0&&x<0xf5?4:0;int ok=z&&i+z<=k;for(size_t q=1;ok&&q<z;q++)if((b[i+q]&0xc0)!=0x80)ok=0;if(!ok){free(e);return JS_NULL;}i+=z;}
    size_t z=0;char *o=asprintf(&type,"charset=%s",e)>0?web_decode_text(b?(const char *)b:"",b?k:0,type,NULL,&z):NULL;free(type);free(e);if(!o)return JS_ThrowOutOfMemory(c);
    JSValue r=JS_NewStringLen(c,o,z);free(o);return r;
}
FN(encoding_name){TEXT(0,t);const lxb_encoding_data_t *e=lxb_encoding_data_by_pre_name((const lxb_char_t *)t,strlen(t));free(t);if(!e)return JS_NULL;char low[40];size_t i=0;for(const char *q=(const char *)e->name;q[i]&&i<sizeof(low)-1;i++)low[i]=(char)(q[i]>='A'&&q[i]<='Z'?q[i]+32:q[i]);low[i]=0;return JS_NewString(c,low);}
static JSValue latin(JSContext *c,const uint8_t *b,size_t k){char *o=malloc(k*2+1);size_t u=0;if(!o)return JS_ThrowOutOfMemory(c);for(size_t i=0;i<k;i++){if(b[i]<0x80)o[u++]=(char)b[i];else{o[u++]=(char)(0xc0|b[i]>>6);o[u++]=(char)(0x80|(b[i]&63));}}JSValue r=JS_NewStringLen(c,o,u);free(o);return r;}
FN(latin_text){(void)self;size_t k;uint8_t *b=web_bytes(c,ARG(0),&k);return b?latin(c,b,k):JS_NULL;} /* bytes -> a character for each */
FN(latin_bytes){ /* back; null when a character is above 255 */
    (void)self;size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;
    uint8_t *o=malloc(k+1);size_t u=0;int ok=o!=NULL;for(size_t i=0;ok&&i<k;){unsigned char x=(unsigned char)t[i];if(x<0x80){o[u++]=x;i++;}else if(x<0xc4&&i+1<k){o[u++]=(uint8_t)(x<<6|((unsigned char)t[i+1]&63));i+=2;}else ok=0;}
    JS_FreeCString(c,t);JSValue r=ok?web_buffer(c,o,u):JS_NULL;free(o);return r;
}
static const char letters[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
FN(to_base64){
    (void)self;size_t k;uint8_t *b=web_bytes(c,ARG(0),&k);if(!b)return JS_NULL;
    char *o=malloc(k/3*4+8);if(!o)return JS_ThrowOutOfMemory(c);
    size_t u=0;for(size_t i=0;i<k;i+=3){uint32_t v=(uint32_t)b[i]<<16|(i+1<k?(uint32_t)b[i+1]<<8:0)|(i+2<k?b[i+2]:0);o[u++]=letters[v>>18];o[u++]=letters[v>>12&63];o[u++]=i+1<k?letters[v>>6&63]:'=';o[u++]=i+2<k?letters[v&63]:'=';}
    JSValue r=JS_NewStringLen(c,o,u);free(o);return r;
}
FN(from_base64){ /* strict, for atob(); null: not valid */
    (void)self;size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;
    char *q=malloc(k+1);size_t z=0;if(!q){JS_FreeCString(c,t);return JS_ThrowOutOfMemory(c);}for(size_t i=0;i<k;i++)if(!strchr(" \t\n\f\r",t[i]))q[z++]=t[i];
    JS_FreeCString(c,t);if(z%4==0)for(int i=0;i<2;i++)if(z&&q[z-1]=='=')z--;
    int ok=z%4!=1;for(size_t i=0;i<z&&ok;i++)if(!strchr(letters,q[i])||!q[i])ok=0;
    size_t u=0;uint8_t *o=ok?web_decode_base64(q,z,&u):NULL;free(q);JSValue r=o?web_buffer(c,o,u):JS_NULL;free(o);return r;
}
FN(random_bytes){(void)self;size_t k;uint8_t *b=web_bytes(c,ARG(0),&k);for(size_t i=0;b&&i<k;){ssize_t z=getrandom(b+i,k-i>256?256:k-i,0);if(z<=0)break;i+=(size_t)z;}return JS_DupValue(c,ARG(0));}
/* ---- crypto.subtle ---- */
static const mbedtls_md_info_t *hash_named(JSContext *c,JSValueConst v){const char *t=JS_ToCString(c,v);if(!t)return NULL;const mbedtls_md_info_t *m=mbedtls_md_info_from_type(!strcmp(t,"SHA-1")?MBEDTLS_MD_SHA1:!strcmp(t,"SHA-256")?MBEDTLS_MD_SHA256:!strcmp(t,"SHA-384")?MBEDTLS_MD_SHA384:!strcmp(t,"SHA-512")?MBEDTLS_MD_SHA512:MBEDTLS_MD_NONE);JS_FreeCString(c,t);return m;}
FN(digest){(void)self;const mbedtls_md_info_t *m=hash_named(c,ARG(0));size_t k;uint8_t *b=web_bytes(c,ARG(1),&k),o[64];if(!m||!b||mbedtls_md(m,b,k,o))return JS_NULL;return web_buffer(c,o,mbedtls_md_get_size(m));}
FN(hmac){(void)self;const mbedtls_md_info_t *m=hash_named(c,ARG(0));size_t k,z;uint8_t *b=web_bytes(c,ARG(1),&k),*d=web_bytes(c,ARG(2),&z),o[64];if(!m||!b||!d||mbedtls_md_hmac(m,b,k,d,z,o))return JS_NULL;return web_buffer(c,o,mbedtls_md_get_size(m));}
FN(derive){ /* ("pbkdf2", hash, password, salt, iterations, bytes) or ("hkdf", hash, key, salt, info, bytes) */
    (void)self;const char *t=JS_ToCString(c,ARG(0));if(!t)return JS_EXCEPTION;int pb=!strcmp(t,"pbkdf2");JS_FreeCString(c,t);
    const mbedtls_md_info_t *m=hash_named(c,ARG(1));size_t k,z,y=0;uint8_t *b=web_bytes(c,ARG(2),&k),*d=web_bytes(c,ARG(3),&z),*i=pb?NULL:web_bytes(c,ARG(4),&y);int32_t len=whole(c,ARG(5));if(!m||!b||!d||len<0||len>16320)return JS_NULL;
    uint8_t *o=malloc((size_t)len+1);int bad=!o||(pb?mbedtls_pkcs5_pbkdf2_hmac_ext(mbedtls_md_get_type(m),b,k,d,z,(unsigned)whole(c,ARG(4)),(uint32_t)len,o):mbedtls_hkdf(m,d,z,b,k,i,y,o,(size_t)len));JSValue r=bad?JS_NULL:web_buffer(c,o,(size_t)len);free(o);return r;
}
FN(aes){ /* ("gcm" "cbc" "ctr", encrypt, key, iv, data, extra data, tag bytes or counter bits) */
    (void)self;const char *t=JS_ToCString(c,ARG(0));if(!t)return JS_EXCEPTION;char mode=*t=='g'?'g':t[1]=='b'?'b':'t';JS_FreeCString(c,t);
    int on=JS_ToBool(c,ARG(1))>0;size_t k,v,z,x=0;uint8_t *key=web_bytes(c,ARG(2),&k),*iv=web_bytes(c,ARG(3),&v),*d=web_bytes(c,ARG(4),&z),*ad=web_bytes(c,ARG(5),&x);size_t tag=(size_t)whole(c,ARG(6));if(!key||!iv||!d||(k!=16&&k!=24&&k!=32))return JS_NULL;
    uint8_t *o=malloc(z+48);size_t u=0;int bad=!o;
    if(!bad&&mode=='g'){
        mbedtls_gcm_context g;mbedtls_gcm_init(&g);bad=mbedtls_gcm_setkey(&g,MBEDTLS_CIPHER_ID_AES,key,(unsigned)k*8)||tag>16||(!on&&z<tag);
        if(!bad){if(on){bad=mbedtls_gcm_crypt_and_tag(&g,MBEDTLS_GCM_ENCRYPT,z,iv,v,ad,x,d,o,tag,o+z);u=z+tag;}else{bad=mbedtls_gcm_auth_decrypt(&g,z-tag,iv,v,ad,x,d+z-tag,tag,d,o);u=z-tag;}}
        mbedtls_gcm_free(&g);
    }else if(!bad){
        mbedtls_aes_context e;mbedtls_aes_init(&e);uint8_t q[16];if(v!=16)bad=1;else memcpy(q,iv,16);
        if(!bad&&mode=='b'){
            if(on){uint8_t *in=malloc(z+16);size_t pad=16-z%16;bad=!in||mbedtls_aes_setkey_enc(&e,key,(unsigned)k*8);if(!bad){memcpy(in,d,z);memset(in+z,(int)pad,pad);u=z+pad;bad=mbedtls_aes_crypt_cbc(&e,MBEDTLS_AES_ENCRYPT,u,q,in,o);}free(in);}
            else{bad=!z||z%16||mbedtls_aes_setkey_dec(&e,key,(unsigned)k*8)||mbedtls_aes_crypt_cbc(&e,MBEDTLS_AES_DECRYPT,z,q,d,o);if(!bad){size_t pad=o[z-1];bad=!pad||pad>16;u=bad?0:z-pad;}}
        }else if(!bad){size_t off=0;uint8_t st[16];bad=mbedtls_aes_setkey_enc(&e,key,(unsigned)k*8)||mbedtls_aes_crypt_ctr(&e,z,&off,q,st,d,o);u=z;}
        mbedtls_aes_free(&e);
    }
    JSValue r=bad?JS_NULL:web_buffer(c,o,u);free(o);return r;
}
FN(squeeze){ /* (bytes, "gzip" "deflate" "deflate-raw", decompress) */
    (void)self;size_t k;uint8_t *b=web_bytes(c,ARG(0),&k);const char *t=JS_ToCString(c,ARG(1));if(!b||!t){JS_FreeCString(c,t);return JS_NULL;}
    int bits=!strcmp(t,"gzip")?31:!strcmp(t,"deflate")?15:-15,back=JS_ToBool(c,ARG(2))>0;JS_FreeCString(c,t);z_stream z={.next_in=b,.avail_in=(uInt)k};if(back?inflateInit2(&z,bits):deflateInit2(&z,6,Z_DEFLATED,bits,8,0))return JS_NULL;
    char *o=NULL;size_t cap=0,used=0;int st;
    do{if(used>(256u<<20)||WEB_GROW(o,cap,used+65536)){st=Z_MEM_ERROR;break;}z.next_out=(Bytef *)o+used;z.avail_out=(uInt)(cap-used>(1u<<30)?1u<<30:cap-used);uInt had=z.avail_out;st=back?inflate(&z,Z_NO_FLUSH):deflate(&z,Z_FINISH);used+=had-z.avail_out;}while(st==Z_OK||(st==Z_BUF_ERROR&&!back));
    if(back)inflateEnd(&z);else deflateEnd(&z);
    JSValue r=st==Z_STREAM_END?web_buffer(c,o,used):JS_NULL;free(o);return r;
}
/* ---- blob: addresses ---- */
struct web_blob { struct web_blob *next; web_script_t *owner; char *url,*type; uint8_t *data; size_t size; }; /* in the engine: workers and frames share them; they go with the page that made them */
FN(blob_put){WEB_SCRIPT(c);size_t k;uint8_t *b=web_bytes(c,ARG(1),&k);struct web_blob *o=calloc(1,sizeof(*o));if(!b||!o||!(o->data=malloc(k+1))){free(o);return JS_ThrowOutOfMemory(c);}memcpy(o->data,b,k);o->data[k]=0;o->size=k;o->url=web_js_dup(c,ARG(0));o->type=web_js_dup(c,ARG(2));o->owner=s;pthread_mutex_lock(&p->engine->port_lock);o->next=p->engine->blobs;p->engine->blobs=o;pthread_mutex_unlock(&p->engine->port_lock);return JS_UNDEFINED;}
static void blob_free(struct web_blob *b){free(b->url);free(b->type);free(b->data);free(b);}
FN(blob_drop){WEB_SCRIPT(c);web_engine_t *e=p->engine;TEXT(0,t);pthread_mutex_lock(&e->port_lock);for(struct web_blob **at=&e->blobs;*at;at=&(*at)->next)if((*at)->url&&!strcmp((*at)->url,t)){struct web_blob *b=*at;*at=b->next;blob_free(b);break;}pthread_mutex_unlock(&e->port_lock);free(t);return JS_UNDEFINED;}
char *web_script_blob(web_page_t *p,const char *url,size_t *n,char **type){
    size_t k=strcspn(url,"#");char *o=NULL,*mine=web_page_origin(p);size_t m=mine?strlen(mine):0;if(!m||strncmp(url+5,mine,m)||url[5+m]!='/'){free(mine);return NULL;}
    free(mine);pthread_mutex_lock(&p->engine->port_lock);
    for(struct web_blob *b=p->engine->blobs;b;b=b->next)if(b->url&&strlen(b->url)==k&&!memcmp(b->url,url,k)){if((o=malloc(b->size+1))){memcpy(o,b->data,b->size+1);*n=b->size;*type=b->type?strdup(b->type):NULL;}break;}
    pthread_mutex_unlock(&p->engine->port_lock);return o;
}
void web_blobs_free(web_script_t *s){web_engine_t *e=s->page->engine;pthread_mutex_lock(&e->port_lock);for(struct web_blob **at=&e->blobs;*at;)if((*at)->owner==s){struct web_blob *b=*at;*at=b->next;blob_free(b);}else at=&(*at)->next;pthread_mutex_unlock(&e->port_lock);}
/* ---- the storage ---- */
FN(store_get){WEB_SCRIPT(c);TEXT(1,k);char *v=web_store_get(p,whole(c,ARG(0)),k);free(k);return web_take_str(c,v);}
FN(store_set){WEB_SCRIPT(c);TEXT(1,k);char *v=JS_IsNull(ARG(2))?NULL:web_js_dup(c,ARG(2));int ok=web_store_set(p,whole(c,ARG(0)),k,v);free(k);free(v);return BOOL(ok);}
FN(store_key){WEB_SCRIPT(c);return web_take_str(c,web_store_key(p,whole(c,ARG(0)),whole(c,ARG(1))));}
FN(store_length){WEB_SCRIPT(c);return JS_NewInt32(c,web_store_count(p,whole(c,ARG(0))));}
FN(store_clear){WEB_SCRIPT(c);web_store_clear(p,whole(c,ARG(0)));return JS_UNDEFINED;}
FN(fullscreen){WEB_SCRIPT(c);web_fullscreen(p,web_node_of(ARG(0)));return JS_UNDEFINED;}
FN(detach){(void)self;JS_DetachArrayBuffer(c,ARG(0));return JS_UNDEFINED;}
FN(collect){(void)self;JS_RunGC(JS_GetRuntime(c));return JS_UNDEFINED;}
static const JSCFunctionListEntry own[]={
    JS_CFUNC_DEF("now",0,now),JS_CFUNC_DEF("task",2,task),JS_CFUNC_DEF("caller",0,caller),JS_CFUNC_DEF("targetOf",1,target_of),JS_CFUNC_DEF("frameElement",0,frame_element),JS_CFUNC_DEF("windowName",1,window_name),JS_CFUNC_DEF("timer",4,timer),JS_CFUNC_DEF("clear",1,clear),JS_CFUNC_DEF("wantFrame",0,want_frame),JS_CFUNC_DEF("wantObserve",0,want_observe),JS_CFUNC_DEF("log",2,console),JS_CFUNC_DEF("info",1,info),
    JS_CFUNC_DEF("resolve",2,resolve),JS_CFUNC_DEF("split",1,split),JS_CFUNC_DEF("cookie",0,cookie),JS_CFUNC_DEF("setCookie",1,set_cookie),JS_CFUNC_DEF("navigate",3,navigate),JS_CFUNC_DEF("reload",0,reload),JS_CFUNC_DEF("step",1,step),JS_CFUNC_DEF("pushState",3,push_state),JS_CFUNC_DEF("write",1,write_text),JS_CFUNC_DEF("reopen",0,reopen),
    JS_CFUNC_DEF("dialog",3,dialog),JS_CFUNC_DEF("copy",1,copy),JS_CFUNC_DEF("openTab",1,open_tab),JS_CFUNC_DEF("closeTab",0,close_tab),JS_CFUNC_DEF("print",0,print_page),
    JS_CFUNC_DEF("value",1,value),JS_CFUNC_DEF("setValue",2,set_value),JS_CFUNC_DEF("checked",1,checked),JS_CFUNC_DEF("check",2,check),JS_CFUNC_DEF("mixed",1,mixed),JS_CFUNC_DEF("optionOn",1,option_on),JS_CFUNC_DEF("choose",3,choose),JS_CFUNC_DEF("chosen",1,chosen),JS_CFUNC_DEF("formOf",1,form_of),JS_CFUNC_DEF("submit",3,submit),JS_CFUNC_DEF("reset",1,reset),
    JS_CFUNC_DEF("problem",1,problem),JS_CFUNC_DEF("customError",2,custom_error),JS_CFUNC_DEF("disabled",1,disabled),JS_CFUNC_DEF("fieldRange",1,field_range),JS_CFUNC_DEF("formData",2,form_data),JS_CFUNC_DEF("files",1,files),JS_CFUNC_DEF("readFile",1,read_file),JS_CFUNC_DEF("picture",1,picture),JS_CFUNC_DEF("parsed",1,parsed),JS_CFUNC_DEF("opened",1,opened),
    JS_CFUNC_DEF("windowId",1,window_id),JS_CFUNC_DEF("windowOf",1,window_of),JS_CFUNC_DEF("frameIds",2,frame_numbers),JS_CFUNC_DEF("post",3,post),JS_CFUNC_DEF("compile",4,compile),
    JS_CFUNC_DEF("encode",1,encode),JS_CFUNC_DEF("decode",3,decode),JS_CFUNC_DEF("encodingName",1,encoding_name),JS_CFUNC_DEF("latinText",1,latin_text),JS_CFUNC_DEF("latinBytes",1,latin_bytes),JS_CFUNC_DEF("toBase64",1,to_base64),JS_CFUNC_DEF("fromBase64",1,from_base64),
    JS_CFUNC_DEF("random",1,random_bytes),JS_CFUNC_DEF("digest",2,digest),JS_CFUNC_DEF("hmac",3,hmac),JS_CFUNC_DEF("derive",6,derive),JS_CFUNC_DEF("aes",7,aes),JS_CFUNC_DEF("squeeze",3,squeeze),
    JS_CFUNC_DEF("blobPut",3,blob_put),JS_CFUNC_DEF("blobDrop",1,blob_drop),JS_CFUNC_DEF("storeGet",2,store_get),JS_CFUNC_DEF("storeSet",3,store_set),JS_CFUNC_DEF("storeKey",2,store_key),JS_CFUNC_DEF("storeLength",1,store_length),JS_CFUNC_DEF("storeClear",1,store_clear),
    JS_CFUNC_DEF("setFullscreen",1,fullscreen),JS_CFUNC_DEF("detach",1,detach),JS_CFUNC_DEF("collect",0,collect)};
void web_add_native(JSContext *c,JSValue to){WEB_LIST(c,to,own);}
