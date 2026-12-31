/* Classic scripts execute in bounded blocking, defer and async phases.
 * True concurrent async scheduling and modules remain unsupported. */
#include "script.h"
#include <lexbor/dom/interfaces/element.h>
#include <lexbor/dom/interfaces/character_data.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define SCRIPT_MAX 32
#define SCRIPT_EXTERNAL_MAX 16
typedef struct { char *source,*url; size_t length; unsigned phase; } script_item_t;
static const char *attr(lxb_dom_node_t *n,const char *name,size_t *len) {
    return (const char *)lxb_dom_element_get_attribute(lxb_dom_interface_element(n),(const lxb_char_t *)name,strlen(name),len);
}
static int classic(lxb_dom_node_t *n) {
    size_t len=0; const char *t=attr(n,"type",&len);
    return !t || !len || (len==15 && !strncasecmp(t,"text/javascript",15)) ||
           (len==22 && !strncasecmp(t,"application/javascript",22));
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
        if(!classic(n) || n->ns!=LXB_NS_HTML) continue;
        lxb_dom_element_t *el=lxb_dom_interface_element(n);
        /* Keep SRI-protected resources inert until integrity is verified. */
        if(lxb_dom_element_has_attribute(el,(const lxb_char_t *)"integrity",9)) continue;
        unsigned phase=lxb_dom_element_has_attribute(el,(const lxb_char_t *)"async",5)?2:
                       lxb_dom_element_has_attribute(el,(const lxb_char_t *)"defer",5)?1:0;
        size_t len=0; const char *src=attr(n,"src",&len);
        if(lxb_dom_element_has_attribute(el,(const lxb_char_t *)"src",3)) {
            if(!base || !src || !len || len>WEB_URL_MAX || memchr(src,0,len)) continue;
            char *raw=strndup(src,len),*url=raw?web_url(base,raw):NULL;
            free(raw);
            if(url && web_same_origin(base,url)) items[(*count)++]=(script_item_t){.url=url,.phase=phase};
            else free(url);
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
        s[at]=0; *bytes+=at; items[(*count)++]=(script_item_t){.source=s,.length=at};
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
    for(unsigned phase=0;phase<3;phase++)for(unsigned i=0;i<count;i++) {
        if(cancel && __atomic_load_n(cancel,__ATOMIC_ACQUIRE)) break;
        if(items[i].phase!=phase)continue;
        if(items[i].source) errors+=web_script_eval(s,items[i].source,items[i].length,cancel)!=0;
        else if(items[i].url) {
            if(!session || external++>=SCRIPT_EXTERNAL_MAX){errors++;continue;}
            web_response_t r;
            if(web_session_resource(session,base,items[i].url,WEB_RESOURCE_SCRIPT,cancel,&r)) {
                errors++;web_script_report(s,"error",items[i].url,strlen(items[i].url));
            } else {
                errors+=web_script_eval_named(s,r.body,r.size,cancel,items[i].url)!=0;
                web_response_free(&r);
            }
        }
    }
    for(unsigned i=0;i<count;i++) { free(items[i].source); free(items[i].url); }
    return errors;
}
