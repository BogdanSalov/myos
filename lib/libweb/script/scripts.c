/* Classic scripts and same-origin ES modules execute in bounded blocking,
 * deferred and async phases. Async transfer-completion ordering is not exact. */
#include "script.h"
#include <lexbor/dom/interfaces/element.h>
#include <lexbor/dom/interfaces/character_data.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>

#define SCRIPT_MAX 32
#define SCRIPT_EXTERNAL_MAX 16
typedef struct { char *source,*url; size_t length; unsigned phase,module; } script_item_t;
static const char *attr(lxb_dom_node_t *n,const char *name,size_t *len) {
    return (const char *)lxb_dom_element_get_attribute(lxb_dom_interface_element(n),(const lxb_char_t *)name,strlen(name),len);
}
static int script_kind(lxb_dom_node_t *n) {
    size_t len=0; const char *t=attr(n,"type",&len);
    if(t && len==6 && !strncasecmp(t,"module",6))return 2;
    return !t || !len || (len==15 && !strncasecmp(t,"text/javascript",15)) ||
           (len==22 && !strncasecmp(t,"application/javascript",22));
}
/* Shared eligibility rules keep the HTML prefetch pass from downloading
 * scripts that the execution pass would reject. Caller owns the URL. */
char *web_script_resource_url(lxb_dom_node_t *n,const char *base) {
    if(!base || n->local_name!=LXB_TAG_SCRIPT || n->ns!=LXB_NS_HTML)return NULL;
    int kind=script_kind(n);
    if(!kind)return NULL;
    lxb_dom_element_t *el=lxb_dom_interface_element(n);
    if(lxb_dom_element_has_attribute(el,(const lxb_char_t *)"integrity",9) ||
       (kind==1 && lxb_dom_element_has_attribute(el,(const lxb_char_t *)"nomodule",8)))return NULL;
    size_t len=0;const char *src=attr(n,"src",&len);
    if(!src || !len || len>WEB_URL_MAX || memchr(src,0,len))return NULL;
    char *raw=strndup(src,len),*url=raw?web_url(base,raw):NULL;
    free(raw);
    if(url && !web_same_origin(base,url)){free(url);return NULL;}
    return url;
}
static void collect(lxb_dom_node_t *n,const char *base,script_item_t *items,unsigned *count,
                    size_t *bytes,unsigned *visited,unsigned depth) {
    if(depth>64) return;
    for(;n && *count<SCRIPT_MAX && *visited<8192;n=n->next) {
        (*visited)++;
        if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT) continue;
        if(n->local_name==LXB_TAG_TEMPLATE || n->local_name==LXB_TAG_IFRAME || n->local_name==LXB_TAG_OBJECT) continue;
        if(n->local_name!=LXB_TAG_SCRIPT) {
            if(n->first_child) collect(n->first_child,base,items,count,bytes,visited,depth+1);
            continue;
        }
        int kind=script_kind(n);
        if(!kind || n->ns!=LXB_NS_HTML) continue;
        unsigned module=kind==2;
        lxb_dom_element_t *el=lxb_dom_interface_element(n);
        /* Keep SRI-protected resources inert until integrity is verified. */
        if(lxb_dom_element_has_attribute(el,(const lxb_char_t *)"integrity",9) ||
           (!module && lxb_dom_element_has_attribute(el,(const lxb_char_t *)"nomodule",8)))continue;
        unsigned phase=lxb_dom_element_has_attribute(el,(const lxb_char_t *)"async",5)?2:
                       module || lxb_dom_element_has_attribute(el,(const lxb_char_t *)"defer",5)?1:0;
        if(lxb_dom_element_has_attribute(el,(const lxb_char_t *)"src",3)) {
            char *url=web_script_resource_url(n,base);
            if(url)items[(*count)++]=(script_item_t){.url=url,.phase=phase,.module=module};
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
        s[at]=0; *bytes+=at; items[(*count)++]=(script_item_t){.source=s,.length=at,.phase=module?phase:0,.module=module};
    }
}
unsigned web_script_run_document(web_script_t *s,const char *base,web_session_t *session,const int *cancel) {
    script_item_t items[SCRIPT_MAX]={0};
    unsigned count=0,visited=0,errors=0; size_t bytes=0;
    collect(lxb_dom_interface_node(s->dom)->first_child,base,items,&count,&bytes,&visited,0);
    web_resource_request_t req[SCRIPT_MAX]; size_t requests=0;
    for(unsigned i=0;i<count;i++) if(items[i].url && requests<SCRIPT_EXTERNAL_MAX)
        req[requests++]=(web_resource_request_t){items[i].url,WEB_RESOURCE_SCRIPT};
    if(session) web_session_prefetch(session,req,requests,cancel);
    unsigned external=0;
    for(unsigned phase=0;phase<3;phase++) {
        if(phase==2 && !(cancel && __atomic_load_n(cancel,__ATOMIC_ACQUIRE)))
            web_script_dispatch(s,lxb_dom_interface_node(s->dom),"DOMContentLoaded");
        for(unsigned i=0;i<count;i++) {
        if(cancel && __atomic_load_n(cancel,__ATOMIC_ACQUIRE)) break;
        if(items[i].phase!=phase)continue;
        if(items[i].source) {
            if(items[i].module) {
                char name[WEB_URL_MAX+1];
                int len=base?snprintf(name,sizeof(name),"%.*s#myos-inline-module-%u",(int)strcspn(base,"#"),base,i):
                             snprintf(name,sizeof(name),"inline-module-%u",i);
                if(len<0 || (size_t)len>=sizeof(name))errors++;
                else errors+=web_script_eval_module(s,items[i].source,items[i].length,cancel,name)!=0;
            } else errors+=web_script_eval(s,items[i].source,items[i].length,cancel)!=0;
        }
        else if(items[i].url) {
            if(!session || external++>=SCRIPT_EXTERNAL_MAX){errors++;continue;}
            web_response_t r;
            if(web_session_resource(session,base,items[i].url,WEB_RESOURCE_SCRIPT,cancel,&r)) {
                errors++;web_script_report(s,"error",items[i].url,strlen(items[i].url));
            } else {
                errors+=(items[i].module?web_script_eval_module(s,r.body,r.size,cancel,items[i].url):
                         web_script_eval_named(s,r.body,r.size,cancel,items[i].url))!=0;
                web_response_free(&r);
            }
        }
    }
    }
    for(unsigned i=0;i<count;i++) { free(items[i].source); free(items[i].url); }
    return errors;
}
