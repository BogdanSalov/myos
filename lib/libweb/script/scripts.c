/* Classic scripts and same-origin ES modules execute in bounded blocking,
 * deferred and async phases. Async transfer-completion ordering is not exact. */
#include "script.h"
#include <lexbor/dom/interfaces/element.h>
#include <lexbor/dom/interfaces/character_data.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>

#define SCRIPT_MAX 64
#define SCRIPT_EXTERNAL_MAX 32
typedef struct { char *source,*url,*integrity; size_t length; unsigned phase,module; lxb_dom_node_t *node; } script_item_t;
static const char *attr(lxb_dom_node_t *n,const char *name,size_t *len) {
    return (const char *)lxb_dom_element_get_attribute(lxb_dom_interface_element(n),(const lxb_char_t *)name,strlen(name),len);
}
static int script_kind(lxb_dom_node_t *n) {
    size_t len=0; const char *t=attr(n,"type",&len);
    if(t && len==6 && !strncasecmp(t,"module",6))return 2;
    return !t || !len || (len==15 && !strncasecmp(t,"text/javascript",15)) ||
           (len==22 && !strncasecmp(t,"application/javascript",22));
}
/* Non-CORS classic scripts may load from HTTPS CDNs. Modules and
 * cross-origin integrity/crossorigin attributes require CORS, not yet implemented. */
static int script_origin(lxb_dom_node_t *n,const char *base,const char *url,int kind){
    if(web_same_origin(base,url))return 1;
    lxb_dom_element_t *el=lxb_dom_interface_element(n);
    return kind==1&&web_resource_allowed(base,url,WEB_RESOURCE_SCRIPT,1)&&
        !lxb_dom_element_has_attribute(el,(const lxb_char_t *)"crossorigin",11)&&
        !lxb_dom_element_has_attribute(el,(const lxb_char_t *)"integrity",9);
}
/* Shared eligibility rules keep the HTML prefetch pass from downloading
 * scripts that the execution pass would reject. Caller owns the URL. */
char *web_script_resource_url(lxb_dom_node_t *n,const char *base,const web_csp_t *csp) {
    if(!base || n->local_name!=LXB_TAG_SCRIPT || n->ns!=LXB_NS_HTML)return NULL;
    int kind=script_kind(n);
    if(!kind)return NULL;
    lxb_dom_element_t *el=lxb_dom_interface_element(n);
    if(kind==1 && lxb_dom_element_has_attribute(el,(const lxb_char_t *)"nomodule",8))return NULL;
    size_t len=0;const char *src=attr(n,"src",&len);
    if(!src || !len || len>WEB_URL_MAX || memchr(src,0,len))return NULL;
    char *raw=strndup(src,len),*url=raw?web_url(base,raw):NULL;
    free(raw);
    size_t nl=0,il=0;const char *nonce=attr(n,"nonce",&nl),*integrity=attr(n,"integrity",&il);
    if(url && (!script_origin(n,base,url,kind)||!web_csp_allow_script_url(csp,base,url,nonce,nl,integrity,il,0))){free(url);return NULL;}
    return url;
}
static void collect(lxb_dom_node_t *n,const char *base,script_item_t *items,unsigned *count,
                    size_t *bytes,unsigned *visited,unsigned depth,web_script_t *state,unsigned *errors) {
    if(depth>64) return;
    for(;n && *count<SCRIPT_MAX && *visited<8192;n=n->next) {
        (*visited)++;
        if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT) continue;
        if(n->local_name==LXB_TAG_TEMPLATE || n->local_name==LXB_TAG_IFRAME || n->local_name==LXB_TAG_OBJECT) continue;
        if(n->local_name!=LXB_TAG_SCRIPT) {
            if(n->first_child) collect(n->first_child,base,items,count,bytes,visited,depth+1,state,errors);
            continue;
        }
        int kind=script_kind(n);
        if(!kind || n->ns!=LXB_NS_HTML) continue;
        unsigned module=kind==2;
        lxb_dom_element_t *el=lxb_dom_interface_element(n);
        if(!module && lxb_dom_element_has_attribute(el,(const lxb_char_t *)"nomodule",8))continue;
        unsigned phase=lxb_dom_element_has_attribute(el,(const lxb_char_t *)"async",5)?2:
                       module || lxb_dom_element_has_attribute(el,(const lxb_char_t *)"defer",5)?1:0;
        if(lxb_dom_element_has_attribute(el,(const lxb_char_t *)"src",3)) {
            char *url=web_script_resource_url(n,base,state->csp);
            if(url){
                size_t il=0;const char *raw=attr(n,"integrity",&il);char *integrity=NULL;
                if(raw && (!il || il>2048 || memchr(raw,0,il) || !(integrity=strndup(raw,il)))){free(url);(*errors)++;continue;}
                items[(*count)++]=(script_item_t){.url=url,.integrity=integrity,.phase=phase,.module=module,.node=n};
            }else{
                (*errors)++;
                size_t len=0;const char *raw=attr(n,"src",&len);
                char message[160];snprintf(message,sizeof(message),"Script blocked by CSP/origin: %.*s",(int)(len>110?110:len),raw?raw:"");
                web_script_report(state,"error",message,strlen(message));
            }
            continue;
        }
        size_t size=0;
        for(lxb_dom_node_t *c=n->first_child;c;c=c->next) if(c->type==LXB_DOM_NODE_TYPE_TEXT) {
            lxb_dom_character_data_t *d=(lxb_dom_character_data_t *)c;
            if(d->data.length>WEB_RESOURCE_BODY_MAX-size) { size=0; break; }
            size+=d->data.length;
        }
        if(!size || size>4u*1024u*1024u-*bytes) continue;
        char *s=malloc(size+1); if(!s) continue;
        size_t at=0;
        for(lxb_dom_node_t *c=n->first_child;c;c=c->next) if(c->type==LXB_DOM_NODE_TYPE_TEXT) {
            lxb_dom_character_data_t *d=(lxb_dom_character_data_t *)c;
            memcpy(s+at,d->data.data,d->data.length); at+=d->data.length;
        }
        s[at]=0;
        size_t nl=0;const char *nonce=attr(n,"nonce",&nl);
        if(!web_csp_allow(state->csp,CSP_SCRIPT,base,NULL,nonce,nl,s,at)){
            free(s);(*errors)++;web_script_report(state,"error","Inline script blocked by CSP",28);continue;
        }
        *bytes+=at; items[(*count)++]=(script_item_t){.source=s,.length=at,.phase=module?phase:0,.module=module,.node=n};
    }
}
unsigned web_script_run_document(web_script_t *s,const char *base,web_session_t *session,const int *cancel) {
    script_item_t items[SCRIPT_MAX]={0};
    unsigned count=0,visited=0,errors=0; size_t bytes=0;
    collect(lxb_dom_interface_node(s->dom)->first_child,base,items,&count,&bytes,&visited,0,s,&errors);
    web_resource_request_t req[SCRIPT_MAX]; size_t requests=0;
    for(unsigned i=0;i<count;i++) if(items[i].url && requests<SCRIPT_EXTERNAL_MAX)
        req[requests++]=(web_resource_request_t){items[i].url,WEB_RESOURCE_SCRIPT};
    if(session) web_session_prefetch(session,req,requests,cancel);
    unsigned external=0;
    s->loading_document=1;
    for(unsigned phase=0;phase<3&&!s->suspended;phase++) {
        if(phase==2 && !(cancel && __atomic_load_n(cancel,__ATOMIC_ACQUIRE)))
            web_script_dispatch(s,lxb_dom_interface_node(s->dom),"DOMContentLoaded");
        for(unsigned i=0;i<count;i++) {
        if(s->suspended||(cancel && __atomic_load_n(cancel,__ATOMIC_ACQUIRE))) break;
        if(items[i].phase!=phase)continue;
        if(items[i].source) {
            if(items[i].module) {
                char name[WEB_URL_MAX+1];
                int len=base?snprintf(name,sizeof(name),"%.*s#myos-inline-module-%u",(int)strcspn(base,"#"),base,i):
                             snprintf(name,sizeof(name),"inline-module-%u",i);
                if(len<0 || (size_t)len>=sizeof(name))errors++;
                else errors+=web_script_eval_module(s,items[i].source,items[i].length,cancel,name)!=0;
            } else {
                s->current_script=items[i].node;
                char name[WEB_URL_MAX+1];
                int len=base?snprintf(name,sizeof(name),"%.*s#inline-script-%u",(int)strcspn(base,"#"),base,i):snprintf(name,sizeof(name),"inline-script-%u.js",i);
                if(len<0||(size_t)len>=sizeof(name))errors++;
                else errors+=web_script_eval_named(s,items[i].source,items[i].length,cancel,name)!=0;
                s->current_script=NULL;
            }
        }
        else if(items[i].url) {
            if(!session || external++>=SCRIPT_EXTERNAL_MAX){errors++;continue;}
            web_response_t r;
            if(web_session_resource(session,base,items[i].url,WEB_RESOURCE_SCRIPT,cancel,&r)) {
                errors++;char msg[160];snprintf(msg,sizeof(msg),"Script: %.70s [%.65s]",r.error[0]?r.error:"resource unavailable",items[i].url);web_script_report(s,"error",msg,strlen(msg));
            } else {
                if(items[i].integrity && !web_sri_verify(items[i].integrity,r.body,r.size)){
                    errors++;web_script_report(s,"error","Script integrity mismatch",25);web_response_free(&r);continue;
                }
                s->current_script=items[i].module?NULL:items[i].node;
                errors+=(items[i].module?web_script_eval_module(s,r.body,r.size,cancel,items[i].url):
                         web_script_eval_named(s,r.body,r.size,cancel,r.url?r.url:items[i].url))!=0;
                s->current_script=NULL;
                web_response_free(&r);
            }
        }
        web_dynamic_pump(s);
    }
    }
    s->loading_document=0;
    for(unsigned i=0;i<count;i++) { free(items[i].source); free(items[i].url);free(items[i].integrity); }
    return errors;
}

/* Programmatic classic scripts are tracked at createElement, never by scanning
 * arbitrary HTML fragments. A started script cannot run again on re-insertion.
 * Network workers own response buffers only; QuickJS runs on the document thread. */
enum { D_NEW,D_INLINE,D_QUEUED,D_FETCHING,D_ERROR,D_FINISHED };
void web_dynamic_register(web_script_t *s,lxb_dom_node_t *node){
    if(!s||!node||node->ns!=LXB_NS_HTML||node->local_name!=LXB_TAG_SCRIPT)return;
    if(s->dynamic_count>=WEB_JS_DYNAMIC_SCRIPTS)return;
    s->dynamic[s->dynamic_count++]=(web_dynamic_script_t){.node=node,.base=s->base,.csp=s->csp};
}
static int connected(web_script_t *s,lxb_dom_node_t *n){
    for(unsigned i=0;n&&i<32768;i++,n=n->parent)
        if(n==lxb_dom_interface_node(s->dom))return 1;
    return 0;
}
static void dynamic_error(web_script_t *s,web_dynamic_script_t *d,const char *msg){
    web_script_report(s,"error",msg,strlen(msg));s->callback_errors++;d->stage=D_ERROR;
}
void web_dynamic_scan(web_script_t *s){
    if(!s)return;
    for(unsigned i=0;i<s->dynamic_count;i++){
        web_dynamic_script_t *d=&s->dynamic[i];lxb_dom_node_t *n=d->node;
        if(d->stage!=D_NEW||!connected(s,n))continue;
        int kind=script_kind(n);
        if(kind!=1)continue; /* modules have a separate, initial-load-only graph */
        size_t nl=0,sl=0;const char *nonce=attr(n,"nonce",&nl),*src=attr(n,"src",&sl);
        if(src){
            d->external=1;
            char *raw=NULL;
            if(sl&&sl<=WEB_URL_MAX&&!memchr(src,0,sl))raw=strndup(src,sl);
            d->url=raw&&s->base?web_url(s->base,raw):NULL;free(raw);
            size_t il=0;const char *integrity=attr(n,"integrity",&il);
            if(!d->url||!script_origin(n,s->base,d->url,kind)||
               !web_csp_allow_script_url(s->csp,s->base,d->url,nonce,nl,integrity,il,1)){
                dynamic_error(s,d,"Dynamic script blocked by CSP or origin policy");continue;
            }
            if(integrity&&(!il||il>2048||memchr(integrity,0,il)||!(d->integrity=strndup(integrity,il)))){
                dynamic_error(s,d,"Invalid script integrity metadata");continue;
            }
            d->stage=D_QUEUED;continue;
        }
        size_t len=0; lxb_char_t *text=lxb_dom_node_text_content(n,&len);
        if(!text)continue;
        if(!len){lxb_dom_document_destroy_text(n->owner_document,text);continue;}
        if(len>WEB_RESOURCE_BODY_MAX||len>8u*1024u*1024u-s->dynamic_bytes||
           !web_csp_allow(s->csp,CSP_SCRIPT,s->base,NULL,nonce,nl,(const char *)text,len)){
            lxb_dom_document_destroy_text(n->owner_document,text);
            dynamic_error(s,d,"Dynamic inline script blocked by CSP or budget");continue;
        }
        d->source=malloc(len+1);
        if(d->source){memcpy(d->source,text,len);d->source[len]=0;d->length=len;s->dynamic_bytes+=len;d->stage=D_INLINE;}
        else dynamic_error(s,d,"Dynamic script allocation failed");
        lxb_dom_document_destroy_text(n->owner_document,text);
    }
}
static void *dynamic_download(void *arg){
    web_dynamic_script_t *d=arg;
    d->ok=!web_fetch_classic_resource(d->base,d->url,d->csp,&d->cancel,&d->response);
    __atomic_store_n(&d->done,1,__ATOMIC_RELEASE);return NULL;
}
static int js_mime(const char *mime){
    if(!mime)return 0;
    const char *types[]={"text/javascript","application/javascript","text/ecmascript","application/ecmascript","application/x-javascript","text/jscript","text/livescript","text/x-javascript","text/x-ecmascript","application/x-ecmascript","text/javascript1.0","text/javascript1.1","text/javascript1.2","text/javascript1.3","text/javascript1.4","text/javascript1.5"};
    for(unsigned i=0;i<sizeof(types)/sizeof(types[0]);i++){
        size_t n=strlen(types[i]);
        if(!strncasecmp(mime,types[i],n)&&(!mime[n]||mime[n]==';'||mime[n]==' '))return 1;
    }
    return 0;
}
static void dynamic_free(web_dynamic_script_t *d){
    free(d->url);free(d->source);free(d->integrity);web_response_free(&d->response);
    d->url=d->source=d->integrity=NULL;d->stage=D_FINISHED;
}
int web_dynamic_pending(web_script_t *s){
    for(unsigned i=0;i<s->dynamic_count;i++){
        int stage=s->dynamic[i].stage;
        if(stage==D_INLINE||stage==D_QUEUED||stage==D_FETCHING||stage==D_ERROR)return 1;
    }
    return 0;
}
void web_dynamic_pump(web_script_t *s){
    if(s->suspended||(s->cancel&&__atomic_load_n(s->cancel,__ATOMIC_ACQUIRE))||(s->ui_turn&&web_script_budget_expired(s)))return;
    unsigned active=0;
    for(unsigned i=0;i<s->dynamic_count;i++)if(s->dynamic[i].stage==D_FETCHING)active++;
    for(unsigned i=0;i<s->dynamic_count&&active<4;i++){
        web_dynamic_script_t *d=&s->dynamic[i];
        if(d->stage!=D_QUEUED)continue;
        if(pthread_create(&d->thread,NULL,dynamic_download,d))dynamic_error(s,d,"Dynamic script worker failed");
        else{d->stage=D_FETCHING;active++;}
    }
    /* A bounded number of completions per turn prevents long UI stalls. */
    unsigned handled=0;
    for(unsigned i=0;i<s->dynamic_count&&handled<(s->ui_turn?1u:2u);i++){
        if(s->suspended||(s->cancel&&__atomic_load_n(s->cancel,__ATOMIC_ACQUIRE))||(s->ui_turn&&web_script_budget_expired(s)))break;
        web_dynamic_script_t *d=&s->dynamic[i];int external=d->external,ok=0;
        if(d->stage==D_FETCHING){
            if(!__atomic_load_n(&d->done,__ATOMIC_ACQUIRE))continue;
            pthread_join(d->thread,NULL);
            const char *why=!d->ok?(d->response.error[0]?d->response.error:"network error"):
                !js_mime(d->response.mime)?"unsupported JavaScript MIME":
                d->response.size>8u*1024u*1024u-s->dynamic_bytes?"script byte budget":
                d->integrity&&!web_sri_verify(d->integrity,d->response.body,d->response.size)?"SRI mismatch":NULL;
            if(why){
                char msg[160];snprintf(msg,sizeof(msg),"Dynamic script: %.70s [%.65s]",why,d->url?d->url:"");
                dynamic_error(s,d,msg);
            }else{
                s->dynamic_bytes+=d->response.size;
                s->current_script=d->node;
                ok=!web_script_eval_named(s,d->response.body,d->response.size,NULL,d->response.url?d->response.url:d->url);
                s->current_script=NULL;
                if(!ok)s->callback_errors++;
            }
        }else if(d->stage==D_INLINE){
            s->current_script=d->node;
            ok=!web_script_eval_named(s,d->source,d->length,NULL,"dynamic-inline.js");
            s->current_script=NULL;
            if(!ok)s->callback_errors++;
        }else if(d->stage!=D_ERROR)continue;
        handled++;
        lxb_dom_node_t *node=d->node;
        dynamic_free(d);
        if(external)web_script_dispatch(s,node,ok?"load":"error");
    }
}
void web_dynamic_destroy(web_script_t *s){
    for(unsigned i=0;i<s->dynamic_count;i++)if(s->dynamic[i].stage==D_FETCHING)
        __atomic_store_n(&s->dynamic[i].cancel,1,__ATOMIC_RELEASE);
    for(unsigned i=0;i<s->dynamic_count;i++){
        web_dynamic_script_t *d=&s->dynamic[i];
        if(d->stage==D_FETCHING)pthread_join(d->thread,NULL);
        dynamic_free(d);
    }
}
