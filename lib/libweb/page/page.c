/* A page from its text to its picture: the document and what comes with its
 * elements, when style and layout are made again, scrolling, drawing.
 * Interface: page.h. */
#include "page.h"
#include "../gl/gl.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---- nodes ---- */
css_media_t web_page_media(const web_page_t *p){return (css_media_t){.width=p->width,.height=p->height,.dppx=p->scale,.scripting=web_page_talks(p),.print=p->printing==2};}
web_extra_t *web_extra(web_node_t *n){
    if(n->user)return n->user;
    web_page_t *p=n->type==LXB_DOM_NODE_TYPE_DOCUMENT?((lxb_dom_document_t *)n)->user:n->owner_document->user;if(WEB_GROW(p->extras,p->extra_capacity,p->extra_count+1))return NULL;
    web_extra_t *e=calloc(1,sizeof(*e));if(e)p->extras[p->extra_count++]=e;
    return n->user=e;
}
static void edits_free(web_edit_t *e){while(e){web_edit_t *n=e->next;free(e->text);free(e);e=n;}}
static void web_extra_free(web_extra_t *e){ /* the wrapper went with its script */
    if(e->field){web_field_t *f=e->field;free(f->value);free(f->at_focus);free(f->files);free(f->custom_error);free(f->parts);edits_free(f->undo);edits_free(f->redo);free(f);}
    if(e->canvas){web_surface_free(e->canvas);free(e->canvas);}
    web_gl_free(e->gl);
    if(e->shown.half){web_image_free(e->shown.half);free(e->shown.half);}
    free(e->picture_url);free(e->adopted);free(e);
}
web_node_t *web_page_root(web_page_t *p){return p->document?lxb_dom_document_root(&p->document->dom_document):NULL;}
web_node_t *web_page_body(web_page_t *p){web_node_t *r=web_page_root(p);if(r)for(web_node_t *n=r->first_child;n;n=n->next)if(web_is(n,LXB_TAG_BODY)||web_is(n,LXB_TAG_FRAMESET))return n;return NULL;}
web_node_t *web_next(const web_node_t *n,const web_node_t *root){return n->first_child?n->first_child:web_next_out(n,root);}
web_node_t *web_next_out(const web_node_t *n,const web_node_t *root){for(;n&&n!=root;n=n->parent)if(n->next)return n->next;return NULL;}
int web_connected(const web_page_t *p,const web_node_t *n){
    for(;n;n=n->parent){
        if(n==(const web_node_t *)p->document)return 1;
        const web_extra_t *e=web_extra_of(n);if(e&&e->host){if(!n->parent)return web_connected(p,e->host);}
    }
    return 0;
}
char *web_attr(const web_node_t *n,const char *name){size_t k;const char *v=css_attr(n,name,&k);return v?strndup(v,k):NULL;}
int web_attr_is(const web_node_t *n,const char *name,const char *value){size_t k;const char *v=css_attr(n,name,&k);return v&&k==strlen(value)&&!strncasecmp(v,value,k);}
char *web_text(const web_node_t *n,size_t *out){
    size_t used=0,cap=0;char *o=NULL;const web_node_t *root=n;
    for(;n;n=web_next(n,root)){
        if(n->type!=LXB_DOM_NODE_TYPE_TEXT&&n->type!=LXB_DOM_NODE_TYPE_CDATA_SECTION&&!(n==root&&(n->type==LXB_DOM_NODE_TYPE_COMMENT||n->type==LXB_DOM_NODE_TYPE_PROCESSING_INSTRUCTION)))continue;
        const lexbor_str_t *s=&((const lxb_dom_character_data_t *)n)->data;if(WEB_GROW(o,cap,used+s->length+1)){free(o);return NULL;}
        memcpy(o+used,s->data,s->length);used+=s->length;
    }
    if(!o&&!(o=malloc(1)))return NULL;
    o[used]=0;if(out)*out=used;
    return o;
}
web_node_t *web_by_id(web_page_t *p,const char *id,size_t n){
    if(!n||!p->document)return NULL;
    uint32_t h=web_hash(id,n);struct web_known *k=&p->known[h%(sizeof(p->known)/sizeof(*p->known))];
    if(k->hash==h&&k->node){size_t m;const char *v=css_attr(k->node,"id",&m);if(v&&m==n&&!memcmp(v,id,n)&&web_connected(p,k->node))return k->node;}
    if(k->hash==h&&!k->node&&k->version==p->version)return NULL;
    web_node_t *root=(web_node_t *)p->document,*found=NULL;
    for(web_node_t *e=root;e;e=web_next(e,root)){
        if(e->type!=LXB_DOM_NODE_TYPE_ELEMENT)continue;
        const lxb_dom_attr_t *a=((lxb_dom_element_t *)e)->attr_id;if(!a||!a->value||a->value->length!=n||memcmp(a->value->data,id,n))continue;
        found=e;break;
    }
    *k=(struct web_known){h,p->version,found};return found;
}
void web_page_log(web_page_t *p,const char *level,const char *format,...){
    char b[2048];va_list a;va_start(a,format);vsnprintf(b,sizeof(b),format,a);va_end(a);if(!strcmp(level,"error"))p->script_errors++;
    if(p->engine->log)p->engine->log(level,b);
}
/* ---- what an element starts ---- */
static void read_base(web_page_t *p){
    char *base=NULL;web_node_t *r=web_page_root(p);
    for(web_node_t *n=r;n;n=web_next(n,r))if(web_is(n,LXB_TAG_BASE)){char *h=web_attr(n,"href");if(h){base=web_url_resolve(p->url,h);web_csp_ask_t a={.url=base};if(base&&(web_url_is(base,"data")||!web_csp_allow(&p->csp,CSP_BASE,p->url,&a))){free(base);base=NULL;}free(h);break;}}
    free(p->base);p->base=base?base:strdup(p->up&&web_url_is(p->url,"about")?p->up->base:p->url);
}
void web_page_title(web_page_t *p){
    web_node_t *r=web_page_root(p),*t=NULL;for(web_node_t *n=r;n&&!t;n=web_next(n,r))if(web_is(n,LXB_TAG_TITLE))t=n;
    char *s=t?web_text(t,NULL):NULL;if(s){char *o=s;int space=1;for(const char *c=s;*c;c++){if((unsigned char)*c<=' '){if(!space)*o++=' ';space=1;}else{*o++=*c;space=0;}}if(o>s&&o[-1]==' ')o--;*o=0;}
    free(p->title);p->title=s;web_view_changed(p->view);
}
static void meta(web_page_t *p,web_node_t *n){
    char *how=web_attr(n,"http-equiv"),*c=web_attr(n,"content");
    if(how&&c){
        if(!strcasecmp(how,"content-security-policy")){web_csp_add(&p->csp,c,strlen(c));web_script_policy(p->script);}
        else if(!strcasecmp(how,"refresh")){char *e;double s=strtod(c,&e);while(*e==' '||*e==';'||*e==',')e++;if(!strncasecmp(e,"url",3)){e+=3;while(*e==' '||*e=='=')e++;if(*e=='"'||*e=='\''){char q=*e++,*z=strchr(e,q);if(z)*z=0;}}free(p->refresh);p->refresh=*e?web_url_resolve(p->base,e):strdup(p->url);p->refresh_at=web_clock()+(s>0?s:0)*1000;web_view_timer(p->view,p->refresh_at);}
    }
    free(how);free(c);
}
static void link_hint(web_page_t *p,web_node_t *n){ /* preload and modulepreload: the copy waits in the cache */
    char *rel=web_attr(n,"rel"),*href=web_attr(n,"href"),*as=web_attr(n,"as");(void)p;
    if(rel&&href&&p->scripts&&(!strcasecmp(rel,"modulepreload")||(!strcasecmp(rel,"preload")&&as&&!strcasecmp(as,"script")))){char *u=web_url_resolve(p->base,href);if(u){web_load_request_t r={.url=u};if(web_page_may(p,WEB_FOR_SCRIPT,u,n))web_page_fetch(p,&r,WEB_FOR_SCRIPT,NULL,NULL);free(u);}}
    free(rel);free(href);free(as);
}
static void frame_start(web_page_t *p,web_node_t *n){
    web_extra_t *e=web_extra(n);if(!e)return;
    int depth=0;for(web_page_t *u=p;u;u=u->up)depth++;
    char *doc=web_attr(n,"srcdoc"),*src=doc?NULL:web_attr(n,"src"),*url=src&&*src?web_url_resolve(p->base,src):NULL;
    if(depth<6)web_frame_load(p,n,url?url:"about:blank",doc);
    free(doc);free(src);free(url);
}
static void arrive(web_page_t *p,web_node_t *n){
    if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT)return;
    web_extra_t *e;
    switch(n->local_name){
    case LXB_TAG_STYLE:web_sheet_reload(p,n);break;
    case LXB_TAG_LINK:web_sheet_reload(p,n);link_hint(p,n);break;
    case LXB_TAG_SCRIPT:if(!(web_extra_of(n)&&web_extra_of(n)->parsed))web_script_prepare(p,n,0);break;
    case LXB_TAG_IMG:e=web_extra(n);if(e&&(!e->picture||web_is(n->parent,LXB_TAG_PICTURE)))web_img_start(p,n);break;
    case LXB_TAG_INPUT:if(web_attr_is(n,"type","image"))web_img_start(p,n);break;
    case LXB_TAG_VIDEO:if(web_has(n,"poster"))web_img_start(p,n);__attribute__((fallthrough));case LXB_TAG_AUDIO:web_event(p,n,"-media-arrived",0);break;
    case LXB_TAG_SOURCE:case LXB_TAG_TRACK:if(web_is(n->parent,LXB_TAG_VIDEO)||web_is(n->parent,LXB_TAG_AUDIO))web_event(p,n->parent,"-media-arrived",0);break;
    case LXB_TAG_IFRAME:if(n->ns==LXB_NS_HTML)frame_start(p,n);break;
    case LXB_TAG_BASE:read_base(p);break;
    case LXB_TAG_TEMPLATE:if(p->parser&&web_has(n,"shadowrootmode")&&!WEB_GROW(p->templates,p->template_capacity,p->template_count+1))p->templates[p->template_count++]=n;break;
    case LXB_TAG_META:meta(p,n);break;
    case LXB_TAG_TITLE:if(n->ns==LXB_NS_HTML)web_page_title(p);break;
    default:break;
    }
    if(web_page_talks(p))for(const lxb_dom_attr_t *a=((lxb_dom_element_t *)n)->first_attr;a;a=a->next){
        size_t k;const char *name=(const char *)lxb_dom_attr_local_name((lxb_dom_attr_t *)(uintptr_t)a,&k);if(k>2&&name[0]=='o'&&name[1]=='n')web_script_inline(p->script,n,name);
        else if(k==9&&!memcmp(name,"autofocus",9)&&!p->focus)p->autofocus=n;
    }
    if(web_script_watches(p))web_script_element(p,n,0,NULL,NULL,NULL);
}
void web_node_arrived(web_page_t *p,web_node_t *root){
    if(!root)return;
    /* A script among them may change everything: the list is made first. */
    web_node_t **list=NULL;size_t count=0,cap=0;
    for(web_node_t *n=root;n;n=web_next(n,root)){
        if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT)continue;
        if(WEB_GROW(list,cap,count+1))break;
        list[count++]=n;
    }
    for(size_t i=0;i<count;i++)if(count==1||web_connected(p,list[i])){
        arrive(p,list[i]);web_extra_t *e=web_extra_of(list[i]);
        if(e&&e->shadow){web_shadow_arrived(p,e->shadow);web_page_dirty(p,WEB_DIRTY_SCOPES);}
    }
    free(list);
}
void web_shadow_arrived(web_page_t *p,web_node_t *root){for(web_node_t *c=root->first_child,*n;c;c=n){n=c->next;web_node_arrived(p,c);}}
void web_node_left(web_page_t *p,web_node_t *root,web_node_t *parent){
    (void)parent;
    for(web_node_t *n=root;n;n=web_next(n,root)){
        if(n==p->focus){p->focus=NULL;web_view_changed(p->view);}
        if(n==p->hover)p->hover=NULL;
        if(n==p->active)p->active=NULL;
        if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT)continue;
        if(n->local_name==LXB_TAG_STYLE||n->local_name==LXB_TAG_LINK)web_sheet_reload(p,n);
        else if(n->local_name==LXB_TAG_IFRAME)web_frame_drop(p,n);
        else if(web_is(n,LXB_TAG_VIDEO)||web_is(n,LXB_TAG_AUDIO))web_event(p,n,"-media-left",0);
        web_extra_t *e=web_extra_of(n);if(n==p->fullscreen)web_fullscreen(p,NULL);if(e&&e->top)web_top_set(p,n,WEB_TOP_NO);
        if(e&&e->shadow)for(web_node_t *s=e->shadow->first_child;s;s=s->next)web_node_left(p,s,NULL);
        if(web_script_watches(p))web_script_element(p,n,1,NULL,NULL,NULL);
    }
}
void web_page_dirty(web_page_t *p,unsigned what){p->dirty|=what;for(web_page_t *u=p->up;u;u=u->up)u->dirty|=WEB_DIRTY_PAINT;}
void web_page_changed(web_page_t *p,web_node_t *n,int what){
    if(what!=2)p->version++;
    if(!web_connected(p,n))return;
    web_page_dirty(p,WEB_DIRTY_TREE);if(what==1)return;
    web_node_t *e=n->type==LXB_DOM_NODE_TYPE_ELEMENT?n:n->parent;if(!e||e->type!=LXB_DOM_NODE_TYPE_ELEMENT)return;
    if(e->local_name==LXB_TAG_STYLE)web_sheet_reload_text(p,e);
    else if(web_is(e,LXB_TAG_TITLE))web_page_title(p);
    else if(web_is(e,LXB_TAG_SCRIPT))web_script_prepare(p,e,0);
}
void web_element_changed(web_page_t *p,web_node_t *n,const char *a){
    int in=web_connected(p,n);
    switch(n->local_name){
    case LXB_TAG_IMG:if(!strcmp(a,"src")||!strcmp(a,"srcset")||!strcmp(a,"sizes"))web_img_start(p,n);else if(!strcmp(a,"loading"))web_img_near(p,n);break;
    case LXB_TAG_SOURCE:if(web_is(n->parent,LXB_TAG_PICTURE))for(web_node_t *k=n->parent->first_child;k;k=k->next)if(web_is(k,LXB_TAG_IMG))web_img_start(p,k);break;
    case LXB_TAG_INPUT:if(!strcmp(a,"src")&&web_attr_is(n,"type","image"))web_img_start(p,n);break;
    case LXB_TAG_VIDEO:if(!strcmp(a,"poster"))web_img_start(p,n);__attribute__((fallthrough));case LXB_TAG_AUDIO:if(!strcmp(a,"src"))web_event(p,n,"-media-src",0);else if(!strcmp(a,"controls")||!strcmp(a,"autoplay")||!strcmp(a,"muted"))web_event(p,n,"-media-arrived",0);break;
    case LXB_TAG_LINK:if(in&&(!strcmp(a,"href")||!strcmp(a,"rel")||!strcmp(a,"media")||!strcmp(a,"disabled")))web_sheet_reload(p,n);break;
    case LXB_TAG_STYLE:if(in&&!strcmp(a,"media"))web_sheet_reload(p,n);break;
    case LXB_TAG_SCRIPT:if(in&&!strcmp(a,"src"))web_script_prepare(p,n,0);break;
    case LXB_TAG_IFRAME:if(in&&(!strcmp(a,"src")||!strcmp(a,"srcdoc")))frame_start(p,n);break;
    case LXB_TAG_CANVAS:{
        web_extra_t *e=web_extra_of(n);if(!e||!e->canvas||(strcmp(a,"width")&&strcmp(a,"height")))break;
        char *w=web_attr(n,"width"),*h=web_attr(n,"height");int x=w?atoi(w):300,y=h?atoi(h):150;free(w);free(h);if(x<1||x>16384)x=x<1?1:16384;if(y<1||y>16384)y=y<1?1:16384;
        web_surface_free(e->canvas);if(!web_surface_init(e->canvas,x,y))memset(e->canvas,0,sizeof(*e->canvas));e->canvas_reset=1;break;}
    case LXB_TAG_BASE:if(in)read_base(p);break;
    default:break;
    }
    if(a[0]=='o'&&a[1]=='n'&&web_page_talks(p))web_script_inline(p->script,n,a);
}
void web_attr_set(web_page_t *p,web_node_t *n,const char *name,const char *value,size_t k){
    lxb_dom_element_t *e=lxb_dom_interface_element(n);int watched=web_script_watches(p);char *old=watched?web_attr(n,name):NULL,*now=watched&&value?strndup(value,k):NULL;
    if(value)lxb_dom_element_set_attribute(e,(const lxb_char_t *)name,strlen(name),(const lxb_char_t *)value,k);
    else lxb_dom_element_remove_attribute(e,(const lxb_char_t *)name,strlen(name));
    web_page_changed(p,n,1);web_element_changed(p,n,name);
    if(watched){web_script_changed(p,n,1,name,old,NULL,NULL,NULL,NULL);web_script_element(p,n,2,name,old,now);}
    free(old);free(now);
}
void web_insert(web_page_t *p,web_node_t *parent,web_node_t *n,web_node_t *before){
    if(before)lxb_dom_node_insert_before_wo_events(before,n);else lxb_dom_node_insert_child_wo_events(parent,n);
    web_page_changed(p,parent,0);if(web_script_watches(p))web_script_changed(p,parent,0,NULL,NULL,n,NULL,n->prev,n->next);
    if(n->type==LXB_DOM_NODE_TYPE_ELEMENT&&web_connected(p,n))web_node_arrived(p,n);
}
void web_remove(web_page_t *p,web_node_t *n){
    web_node_t *parent=n->parent,*prev=n->prev,*next=n->next;if(!parent)return;
    int in=web_connected(p,n);web_page_changed(p,parent,0);lxb_dom_node_remove_wo_events(n);
    if(web_script_watches(p))web_script_changed(p,parent,0,NULL,NULL,NULL,n,prev,next);
    if(in)web_node_left(p,n,parent);
}
web_node_t *web_fragment(web_page_t *p,web_node_t *context,const char *html,size_t n){
    if(!p->fragments){p->fragments=lxb_html_parser_create();if(!p->fragments||lxb_html_parser_init(p->fragments))return NULL;}
    lxb_html_parser_scripting_set(p->fragments,web_page_talks(p));
    lxb_tag_id_t tag=context&&context->type==LXB_DOM_NODE_TYPE_ELEMENT?context->local_name:LXB_TAG_BODY;lxb_ns_id_t ns=context&&context->type==LXB_DOM_NODE_TYPE_ELEMENT?context->ns:LXB_NS_HTML;
    return lxb_html_parse_fragment_by_tag_id(p->fragments,p->document,tag,ns,(const lxb_char_t *)html,n);
}
/* ---- the document ---- */
static lxb_dom_interface_t *made(lxb_dom_document_t *d,lxb_tag_id_t tag,lxb_ns_id_t ns){ /* the nodes of the parser are remembered until they stand in the document */
    web_page_t *p=d->user;lxb_dom_interface_t *n=p->create(d,tag,ns);
    if(n&&p->collecting&&tag>LXB_TAG__DOCUMENT&&!WEB_GROW(p->fresh,p->fresh_capacity,p->fresh_count+1))p->fresh[p->fresh_count++]=n;
    return n;
}
void web_page_take(web_page_t *p){
    size_t count=p->fresh_count;web_node_t **list=p->fresh;p->fresh=NULL;p->fresh_count=p->fresh_capacity=0;
    for(size_t i=0;i<count;i++){web_node_t *n=list[i];if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT)continue;if(n->local_name==LXB_TAG_SCRIPT){web_extra_t *e=web_extra(n);if(e)e->parsed=1;}else if(n->local_name==LXB_TAG_LINK){web_extra_t *e=web_extra(n);if(e)e->parsed=1;}if(web_connected(p,n))arrive(p,n);}
    free(list);p->version++;web_shadow_templates(p);
}
static __thread web_page_t *pages; /* all of this thread */
web_page_t *web_page_create(web_view_t *v,web_page_t *up,web_node_t *frame,const char *url,const char *referrer){
    web_page_t *p=calloc(1,sizeof(*p));if(!p)return NULL;
    p->view=v;p->engine=web_view_engine(v);p->up=up;p->frame_node=frame;p->url=strdup(url);p->base=strdup(up&&web_url_is(url,"about")?up->base:url);p->referrer=referrer?strdup(referrer):NULL;p->width=800;p->height=600;p->scale=1;p->next_picture=p->refresh_at=INFINITY;p->scripts=1;p->local=web_url_is(url,"file");p->started=web_now();
    static uint32_t serial;p->serial=__atomic_add_fetch(&serial,1,__ATOMIC_RELAXED);p->next_alive=pages;pages=p;p->input=web_input_create();
    if(up){p->scripts=up->scripts;p->local=up->local;}
    return p;
}
web_page_t *web_page_by_serial(uint32_t id){for(web_page_t *k=pages;k;k=k->next_alive)if(k->serial==id)return k;return NULL;}
int web_page_alive(const web_page_t *p){for(web_page_t *k=pages;k;k=k->next_alive)if(k==p)return 1;return 0;}
static float width_of(void *x,const css_style_t *s,const char *t,size_t n){return web_font_width(((web_page_t *)x)->fonts,s,t,n);}
static void letters_of(void *x,const css_style_t *s,float *a,float *w){web_font_letters(((web_page_t *)x)->fonts,s,a,w);}
static void metrics_of(void *x,const css_style_t *s,float *a,float *d,float *l,float *h){web_font_metrics(((web_page_t *)x)->fonts,s,a,d,l,h);}
static int size_of(web_picture_t *k,float *w,float *h,float *ratio){
    *ratio=0;if(!k||k->state!=1)return 0;
    if(k->svg){web_svg_size(k->svg,w,h,ratio);return 1;}
    *w=(float)k->image->width;*h=(float)k->image->height;if(*h>0)*ratio=*w/ *h;
    return 1;
}
static int natural_node(void *x,const web_node_t *n,const char *url,float *w,float *h){
    web_page_t *p=x;float r;web_extra_t *e=web_extra_of(n);*w=*h=0;
    if(url){int k=size_of(web_page_picture(p,url,NULL),w,h,&r);if(k&&r>0){if(!*w&&!*h){*w=300;*h=300/r;}else if(!*w)*w=*h*r;else if(!*h)*h=*w/r;}return k;}
    if(!n)return 0;
    if(n->local_name==LXB_TAG_CANVAS){if(!e||!e->canvas)return 0;*w=(float)e->canvas->width;*h=(float)e->canvas->height;return 1;}
    if(n->local_name==LXB_TAG_IFRAME){*w=300;*h=150;return 1;}
    if(n->local_name==LXB_TAG_VIDEO&&e&&e->video&&web_video_size(e->video,w,h))return 1;
    if(!e||!e->picture_url)return 0;
    web_picture_t *k=p->pictures;while(k&&strcmp(k->url,e->picture_url))k=k->next;
    int ok=size_of(k,w,h,&r);if(ok&&r>0){if(!*w&&!*h){*w=300;*h=300/r;}else if(!*w)*w=*h*r;else if(!*h)*h=*w/r;}
    return ok;
}
static int natural_url(void *x,const char *url,float *w,float *h,float *r){*w=*h=0;return size_of(web_page_picture(x,url,NULL),w,h,r);}
static const web_svg_t *drawing_of(void *x,const char *url){ /* only files of the same origin */
    web_page_t *p=x;char *u=web_url_resolve(p->base,url);web_picture_t *k=u&&web_page_same_origin(p,u)?web_page_picture(p,u,NULL):NULL;free(u);return k&&k->state==1?k->svg:NULL;
}
static web_image_t *surface_image(web_image_t *i,const web_surface_t *s){if(i->half){web_image_free(i->half);free(i->half);i->half=NULL;}i->width=s->width;i->height=s->height;i->px=s->px;return s->stride==s->width?i:NULL;}
static web_image_t *image_of(void *x,const web_node_t *n,const char *url,int w,int h){
    web_page_t *p=x;web_picture_t *k=NULL;web_extra_t *e=web_extra_of(n);
    if(url)k=web_page_picture(p,url,NULL);
    else if(e&&n->local_name==LXB_TAG_CANVAS){if(!e->canvas||!e->canvas->px)return NULL;if(e->gl&&e->gl->drawn)web_gl_show(e->gl,e->canvas->px,e->canvas->width,e->canvas->height,e->canvas->stride,1);return surface_image(&e->shown,e->canvas);}
    else if(e&&n->local_name==LXB_TAG_IFRAME){
        web_page_t *f=e->frame;if(!f||w<1||h<1)return NULL;
        web_page_size(f,(float)w/p->scale,(float)h/p->scale,p->scale);web_page_update(f);
        if(f->work.width!=w||f->work.height!=h){web_surface_free(&f->work);if(!web_surface_init(&f->work,w,h))return NULL;f->dirty|=WEB_DIRTY_PAINT;}
        web_page_draw(f,&f->work);return surface_image(&e->shown,&f->work);
    }else if(e&&n->local_name==LXB_TAG_VIDEO&&e->video&&!(e->poster&&e->picture_url)){web_surface_t *s=web_video_frame(e->video,w,h);if(s)return surface_image(&e->shown,s);}
    if(!url&&e&&e->picture_url){web_img_near(p,(web_node_t *)(uintptr_t)n);k=p->pictures;while(k&&strcmp(k->url,e->picture_url))k=k->next;}
    if(!k||k->state!=1)return NULL;
    if(k->image){if(k->moves)web_moves_seen(k->moves,url?NULL:n);return k->image;}
    if(w<1||h<1)return NULL;
    if(w>4096)w=4096;
    if(h>4096)h=4096;
    if(!k->drawn||k->drawn_w!=w||k->drawn_h!=h){if(k->drawn){web_image_free(k->drawn);free(k->drawn);}k->drawn=web_svg_render(k->svg,p->fonts,w,h);k->drawn_w=w;k->drawn_h=h;}
    return k->drawn;
}
static void scroll_of(void *x,const web_node_t *n,float *sx,float *sy){(void)x;const web_extra_t *e=web_extra_of(n);if(e){*sx=e->scroll_x;*sy=e->scroll_y;}}
void web_page_open(web_page_t *p,const char *data,size_t n,const char *type,const char *headers,int status){
    p->status=status;free(p->base);p->base=strdup(p->url);p->type=type?strndup(type,strcspn(type,"; ")):NULL;
    if(headers){web_load_t l={.headers=(char *)(uintptr_t)headers};char *c=web_load_header(&l,"content-security-policy");if(c){web_csp_add(&p->csp,c,strlen(c));free(c);}}
    if(p->up&&web_url_is(p->url,"about")){free(p->base);p->base=strdup(p->up->base);if(p->up->csp.text)web_csp_add(&p->csp,p->up->csp.text,p->up->csp.length);}
    if(!p->up)web_view_committed(p->view,p);
    p->fonts=web_fonts_create();for(size_t i=0;i<p->engine->font_count;i++)web_fonts_install(p->fonts,p->engine->fonts[i].data,p->engine->fonts[i].size);
    p->host=(web_host_t){.ctx=p,.width=width_of,.metrics=metrics_of,.letters=letters_of,.natural=natural_node,.drawing=drawing_of,.control_text=web_field_shown,.top=web_top_place};p->painter=(web_painter_t){.ctx=p,.fonts=p->fonts,.image=image_of,.natural=natural_url,.scroll=scroll_of,.control=web_field_control};
    p->document=lxb_html_document_create();if(!p->document)return;
    p->document->dom_document.user=p;p->create=p->document->dom_document.create_interface;p->document->dom_document.create_interface=made;
    char *text=NULL;size_t size=0;const char *t=p->type?p->type:"";
    if(!strncasecmp(t,"image/",6)&&strncasecmp(t,"image/svg",9)){if(asprintf(&text,"<!DOCTYPE html><meta name=viewport content=width=device-width><style>body{margin:0;background:#0e0e0e;min-height:100vh;display:flex;align-items:center;justify-content:center}img{max-width:100%%}</style><img src=\"%s\">",p->url)<0)text=NULL;size=text?strlen(text):0;}
    else if(!strncasecmp(t,"video/",6)||!strncasecmp(t,"audio/",6)){if(asprintf(&text,"<!DOCTYPE html><style>body{margin:0;background:#0e0e0e;height:100vh;display:flex;align-items:center;justify-content:center}video{max-width:100%%;max-height:100%%}</style><%.5s controls autoplay src=\"%s\"></%.5s>",t,p->url,t)<0)text=NULL;size=text?strlen(text):0;}
    else if(*t&&strncasecmp(t,"text/html",9)&&strncasecmp(t,"application/xhtml",17)&&strncasecmp(t,"image/svg",9)){
        size_t k=0;char *plain=web_decode_text(data,n,type,NULL,&k);FILE *f=plain?open_memstream(&text,&size):NULL;
        if(f){fputs("<!DOCTYPE html><style>pre{white-space:pre-wrap;overflow-wrap:anywhere}</style><pre>\n",f);for(size_t i=0;i<k;i++)if(plain[i]=='<')fputs("&lt;",f);else if(plain[i]=='&')fputs("&amp;",f);else fputc(plain[i],f);fclose(f);}
        free(plain);
    }else text=web_decode_text(data,n,type,"<meta>",&size);
    if(!text)return;
    /* A frame that may not run scripts still has a window and a document for the page around it. */
    p->muted=!p->scripts||web_csp_sandboxed(&p->csp,"allow-scripts");if(!p->muted||(p->up&&p->up->script&&!p->opaque))p->script=web_script_create(p);
    web_page_dirty(p,WEB_DIRTY_SHEETS|WEB_DIRTY_TREE|WEB_DIRTY_PAINT);if(web_parser_start(p,text,size))web_parser_go(p);
}
void web_page_reopen(web_page_t *p){
    web_node_t *d=(web_node_t *)p->document;while(d->first_child)web_remove(p,d->first_child);
    p->document->ready_state=LXB_HTML_DOCUMENT_READY_STATE_LOADING;p->document->dom_document.element=NULL;p->document->head=NULL;p->document->body=NULL;p->interactive=p->loaded=0;
    char *none=calloc(1,1);if(none)web_parser_restart(p,none);
}
/* The page around hears of a loaded frame. While its parser waits for a script it is told later: the onload of a frame
 * often calls a function of the script below it, and other browsers are rarely that fast. */
static void tell(web_page_t *p){
    web_page_t *u=p->up;p->told=0;if(!u)return;
    if(web_parser_stopped(u)){p->told=1;return;}
    if(u->waiting_other>0)u->waiting_other--;
    if(p->frame_node)web_event(u,p->frame_node,"load",0);
    web_page_check_load(u);
}
void web_frames_tell(web_page_t *u){for(web_page_t *f=u->frames;f;f=f->next_frame)if(f->told){tell(f);f=u->frames;if(!f)return;}}
static void event_load(web_page_t *p){
    p->loaded=1;web_event(p,(web_node_t *)p->document,"-complete",0);web_event(p,NULL,"load",0);web_event(p,NULL,"pageshow",0);web_page_print_later(p);web_view_changed(p->view);
    if(p->autofocus&&!p->focus&&web_connected(p,p->autofocus)){web_page_update(p);web_page_focus(p,p->autofocus,1);}
    if(p->up)tell(p);
}
void web_page_check_load(web_page_t *p){
    if(p->refresh&&web_clock()>=p->refresh_at){char *u=p->refresh;p->refresh=NULL;p->refresh_at=INFINITY;web_page_navigate(p,u,NULL,1,NULL);free(u);return;}
    if(p->refresh)web_view_timer(p->view,p->refresh_at);
    if(p->loaded||!p->document||!p->parser||!p->interactive||p->waiting_sheets>0||p->waiting_other>0||web_parser_waits(p)||p->checking)return;
    p->checking=1;event_load(p);p->checking=0;
}
void web_page_free(web_page_t *p){
    if(!p)return;
    p->closing=1;if(p->document&&p->script){if(p->loaded)web_event(p,NULL,"pagehide",0);web_event(p,NULL,"unload",0);}
    while(p->frames){web_page_t *f=p->frames;p->frames=f->next_frame;web_page_free(f);}
    web_videos_leave(p);web_parser_free(p);web_page_loads_free(p);web_script_free(p->script);p->script=NULL;web_page_loads_free(p);web_anims_free(p);
    web_scene_free(p->scene);web_tree_free(p->tree);css_styler_destroy(p->styler);web_page_faces_free(p);web_fonts_free(p->fonts);
    web_scopes_free(p);free(p->roots);free(p->tops);free(p->templates);
    for(size_t i=0;i<p->extra_count;i++)web_extra_free(p->extras[i]);
    free(p->extras);if(p->fragments)lxb_html_parser_destroy(p->fragments);
    if(p->document)lxb_html_document_destroy(p->document);
    web_page_t **at=&pages;while(*at&&*at!=p)at=&(*at)->next_alive;if(*at)*at=p->next_alive;
    web_worker_scope_free(p->worker);web_surface_free(&p->work);web_csp_free(&p->csp);web_input_free(p->input);free(p->fresh);free(p->refresh);free(p->url);free(p->base);free(p->referrer);free(p->type);free(p->charset);free(p->title);free(p);
}
/* ---- frames ---- */
static void frame_arrived(void *ctx,web_fetch_t *f,int event){
    (void)ctx;web_page_t *p=f->page;if(event!=WEB_LOAD_DONE)return;
    char *type=web_fetch_header(f,"content-type"),*how=web_fetch_header(f,"x-frame-options");int no=0;
    if(how){no=!strcasecmp(how,"deny")||(!strcasecmp(how,"sameorigin")&&!web_url_same_origin(f->url,p->up->url));free(how);}
    if(f->status&&!no){free(p->url);p->url=strdup(f->url);web_page_open(p,f->body,f->size,type,f->headers,f->status);}
    else web_page_open(p,"",0,"text/html",NULL,0);
    free(type);
}
void web_frame_drop(web_page_t *p,web_node_t *n){
    web_extra_t *e=web_extra_of(n);web_page_t *f=e?e->frame:NULL;if(!f)return;
    e->frame=NULL;if(e->shown.half){web_image_free(e->shown.half);free(e->shown.half);}memset(&e->shown,0,sizeof(e->shown));
    web_page_t **at=&p->frames;while(*at&&*at!=f)at=&(*at)->next_frame;if(*at)*at=f->next_frame;
    if(!f->loaded&&p->waiting_other>0)p->waiting_other--;
    f->next_frame=NULL;f->frame_node=NULL;f->up=NULL;
    /* A script of the frame may have removed it itself: the page goes away when nothing runs any more. */
    web_view_post(p->view,(void (*)(void *))(uintptr_t)web_page_free_later,f);
}
void web_page_free_later(void *p){if(web_page_alive(p))web_page_free(p);}
void web_frame_load(web_page_t *p,web_node_t *n,const char *url,const char *doc){
    web_frame_drop(p,n);web_extra_t *e=web_extra(n);web_page_t *f=e?web_page_create(p->view,p,n,url,p->url):NULL;if(!f)return;
    char *box=web_attr(n,"sandbox");if(box&&!strcasestr(box,"allow-scripts"))f->scripts=0;
    if(box&&!strcasestr(box,"allow-same-origin"))f->opaque=1;
    free(box);e->frame=f;f->next_frame=p->frames;p->frames=f;if(!p->loaded)p->waiting_other++;else f->late=1;
    f->width=300;f->height=150;f->scale=p->scale;web_page_dirty(p,WEB_DIRTY_TREE);
    if(doc){free(f->url);f->url=strdup("about:srcdoc");web_page_open(f,doc,strlen(doc),"text/html;charset=utf-8",NULL,200);return;}
    web_csp_ask_t a={.url=url};
    if(web_url_is(url,"about")){web_page_open(f,"",0,"text/html;charset=utf-8",NULL,200);return;}
    web_load_request_t r={.url=url,.referrer=p->url};
    if(web_url_is(url,"javascript")||!web_csp_allow(&p->csp,CSP_FRAME,p->url,&a)||!web_page_fetch(f,&r,WEB_FOR_PAGE,frame_arrived,NULL))web_page_open(f,"",0,"text/html",NULL,0);
}
/* ---- style and layout ---- */
void web_page_size(web_page_t *p,float w,float h,float scale){
    if(p->width==w&&p->height==h&&p->scale==scale)return;
    p->width=w;p->height=h;p->scale=scale;web_page_dirty(p,WEB_DIRTY_MEDIA|WEB_DIRTY_TREE|WEB_DIRTY_PAINT);
    if(p->interactive)web_event(p,NULL,"resize",0);
}
static const css_cond_t *chain(web_sheet_t *s,const css_cond_t *up){if(!s->cond)return up;s->cond->up=up;return s->cond;}
static void add_sheet(css_styler_t *y,web_sheet_t *s,const css_cond_t *up,const char *layer){
    if(s->disabled)return;
    const css_cond_t *c=chain(s,up);char full[300];const char *l=layer;
    if(s->layer){snprintf(full,sizeof(full),"%s%s%s",layer?layer:"",layer?".":"",s->layer);l=full;}
    for(web_sheet_t *k=s->imports;k;k=k->next)add_sheet(y,k,c,l);
    if(s->sheet)css_styler_add(y,s->sheet,c,l);
}
static void add_scoped(css_styler_t *y,web_sheet_t *s){add_sheet(y,s,NULL,NULL);}
static void rescope(web_page_t *p){if(p->root_count){web_scopes_hooks(p,css_styler_context(p->styler));web_scopes_make(p,p->styler,add_scoped);}}
static void restyle(web_page_t *p){
    css_context_t c={.quirks=web_page_quirks(p),.media=web_page_media(p),.base=p->base,.container=web_tree_container,.animate=web_anims_style,.animate_ctx=p};
    web_sheets_fresh(p);c.state.control=web_field_state;c.state.control_ctx=p;css_styler_destroy(p->styler);p->styler=css_styler_create(&c);if(!p->styler)return;
    for(web_sheet_t *s=p->sheets;s;s=s->next)if(!web_sheet_inside(s))add_sheet(p->styler,s,NULL,NULL);
    css_styler_finish(p->styler);web_scopes_free(p);rescope(p);web_page_declare_fonts(p);
}
static void limit(web_page_t *p){
    float w=0,h=0;if(p->scene)web_scene_extent(p->scene,&w,&h);
    p->extent_w=max_f(w,p->width);p->extent_h=max_f(h,p->height);
    if(p->scroll_x>p->extent_w-p->width)p->scroll_x=p->extent_w-p->width;
    if(p->scroll_y>p->extent_h-p->height)p->scroll_y=p->extent_h-p->height;
    if(p->scroll_x<0)p->scroll_x=0;
    if(p->scroll_y<0)p->scroll_y=0;
}
int web_page_update(web_page_t *p){
    if(!(p->dirty&~(unsigned)(WEB_DIRTY_PAINT|WEB_DIRTY_VIDEO))||!p->document||!p->fonts||p->updating){if(p->animations)web_anims_flush(p);return 0;}
    web_node_t *root=web_page_root(p);if(!root)return 0;
    web_anims_begin(p);p->updating=1;web_scene_free(p->scene);p->scene=NULL;
    web_tree_t *old=p->tree;p->tree=NULL;
    if(!p->styler||(p->dirty&(WEB_DIRTY_SHEETS|WEB_DIRTY_MEDIA)))restyle(p);
    else if(p->dirty&WEB_DIRTY_SCOPES){web_sheets_fresh(p);rescope(p);}
    p->dirty=(p->dirty&WEB_DIRTY_PAINT)|WEB_DIRTY_PAINT;
    if(p->styler){
        css_context_t *c=css_styler_context(p->styler);c->state.hover=p->hover;c->state.active=p->active;c->state.focus=p->focus;c->state.target=p->target;c->state.focus_visible=p->focus_visible;
        for(int pass=0;pass<2;pass++){
            c->container_ctx=old;p->restarted=(uint8_t)(!pass&&css_styler_containers(p->styler)); /* the first of two: only for the sizes */
            web_tree_t *t=web_tree_build(p->styler,root,&p->host,p->width,p->height);if(!t)break;
            web_tree_layout(t);if(pass||!css_styler_containers(p->styler)){p->tree=t;break;}
            web_tree_free(old);old=t;
        }
        c->container_ctx=p->tree;p->restarted=0;web_anims_end(p);p->hover_rules=css_styler_states(p->styler)!=0;
    }
    web_tree_free(old);for(struct web_trash *t=p->trash,*n;t;t=n){n=t->next;css_sheet_free(t->sheet);free(t);}
    p->trash=NULL;p->ticks++;
    if(p->tree)p->scene=web_scene_create(p->tree,&p->painter);
    limit(p);web_page_want_fonts(p);p->updating=0;if(p->scene)web_input_layout(p);
    return 1;
}
web_look_t web_page_look(web_page_t *p){return (web_look_t){.zoom=p->scale,.scroll_x=p->scroll_x,.scroll_y=p->scroll_y,.canvas=p->up?0:0xffffffffu};}
int web_page_draw(web_page_t *p,web_surface_t *to){
    if(!(p->dirty&(WEB_DIRTY_PAINT|WEB_DIRTY_VIDEO))||!p->scene)return 0;
    if(!(p->dirty&WEB_DIRTY_PAINT)){ /* only a film went on */
        p->dirty&=~(unsigned)WEB_DIRTY_VIDEO;web_rect_t r={0};if(!p->painted||!web_moves_area(p,&r,web_videos_area(p,&r)))return 0;
        float s=p->scale;web_clip_t c={(int)floorf(r.x*s),(int)floorf(r.y*s),(int)ceilf((r.x+r.w)*s),(int)ceilf((r.y+r.h)*s),NULL,0};if(c.x1<=0||c.y1<=0||c.x0>=to->width||c.y0>=to->height)return 0;
        web_look_t look=web_page_look(p);web_input_selection(p,&look);web_scene_draw(p->scene,to,&c,&look);web_input_bars(p,to);return 1;
    }
    /* A page whose first style sheets are still on the way would only flash. */
    if(!p->painted&&!p->interactive&&(p->waiting_sheets>0||!web_page_body(p))&&web_now()-p->started<3000)return 0;
    p->dirty&=~(unsigned)(WEB_DIRTY_PAINT|WEB_DIRTY_VIDEO);web_look_t look=web_page_look(p);web_input_selection(p,&look);
    web_scene_draw(p->scene,to,NULL,&look);web_input_bars(p,to);web_page_want_fonts(p);p->painted=1;return 1;
}
/* ---- places and scrolling ---- */
int web_page_svg(web_page_t *p,const web_node_t *n,web_matrix_t *m,float box[4]){
    if(!p->scene||!p->tree||n->type!=LXB_DOM_NODE_TYPE_ELEMENT||n->ns!=LXB_NS_SVG)return 0;
    const web_node_t *top=n;const web_box_t *b=NULL;while(top&&top->ns==LXB_NS_SVG&&!(b=web_tree_box(p->tree,top)))top=top->parent;
    web_rect_t r;if(!b||!b->svg||!web_page_rect(p,top,&r))return 0;
    float w=b->w-box_hpad(b),h=b->h-box_vpad(b);if(!web_svg_bounds(b->svg,p->fonts,n==top?NULL:n,w,h,m,box))return 0;
    double sx=b->w>0?r.w/b->w:1,sy=b->h>0?r.h/b->h:1;*m=web_matrix_mul((web_matrix_t){sx,0,0,sy,r.x+(b->border[3]+b->padding[3])*sx,r.y+(b->border[0]+b->padding[0])*sy},*m);return 1;
}
int web_page_rect(web_page_t *p,const web_node_t *n,web_rect_t *o){
    if(!p->scene)return 0;
    if(n->ns==LXB_NS_SVG&&!web_tree_box(p->tree,n)){
        web_matrix_t m;float b[4];if(!web_page_svg(p,n,&m,b))return 0;
        web_path_t q={0};web_path_rect(&q,b[0],b[1],b[2]-b[0],b[3]-b[1]);float d[4]={0};web_path_bounds(&q,&m,d);web_path_free(&q);if(b[2]<=b[0]&&b[3]<=b[1]){double x,y;web_matrix_point(&m,b[0],b[1],&x,&y);d[0]=d[2]=(float)x;d[1]=d[3]=(float)y;}
        *o=(web_rect_t){d[0],d[1],d[2]-d[0],d[3]-d[1]};return 1;
    }
    web_look_t look=web_page_look(p);float x0=INFINITY,y0=INFINITY,x1=-INFINITY,y1=-INFINITY;int any=0;
    for(const web_box_t *b=web_tree_box(p->tree,n);b;b=b->same){web_rect_t r;if(!web_scene_rect(p->scene,&look,b,&r))continue;any=1;x0=min_f(x0,r.x);y0=min_f(y0,r.y);x1=max_f(x1,r.x+r.w);y1=max_f(y1,r.y+r.h);}
    if(any)*o=(web_rect_t){x0,y0,x1-x0,y1-y0};
    return any;
}
void web_page_scroll(web_page_t *p,float x,float y){
    web_page_update(p);float ox=p->scroll_x,oy=p->scroll_y;p->scroll_x=x;p->scroll_y=y;limit(p);p->scroll_x=roundf(p->scroll_x*p->scale)/p->scale;p->scroll_y=roundf(p->scroll_y*p->scale)/p->scale;
    if(p->scroll_x!=ox||p->scroll_y!=oy){web_page_dirty(p,WEB_DIRTY_PAINT);web_input_layout(p);web_event(p,(web_node_t *)p->document,"scroll",WEB_EVENT_BUBBLES);}
}
int web_page_scroll_box(web_page_t *p,const web_box_t *b,float x,float y){
    if(!b||!b->node)return 0;
    web_extra_t *e=web_extra((web_node_t *)(uintptr_t)b->node);if(!e)return 0;
    float mx=max_f(b->scroll_w-(b->w-b->border[1]-b->border[3]),0),my=max_f(b->scroll_h-(b->h-b->border[0]-b->border[2]),0);
    x=max_f(0,min_f(x,mx));y=max_f(0,min_f(y,my));if(x==e->scroll_x&&y==e->scroll_y)return 0;
    e->scroll_x=x;e->scroll_y=y;web_page_dirty(p,WEB_DIRTY_PAINT);web_input_layout(p);web_event(p,(web_node_t *)(uintptr_t)b->node,"scroll",0);return 1;
}
static float into(float at,float size,float room,int how){ /* how far to move so that [at, at+size] is seen */
    if(how==1)return at;
    if(how==2)return at-(room-size)/2;
    if(how==3)return at+size-room;
    if(at<0&&at+size>room)return 0;
    if(at<0||size>room)return at;
    return at+size>room?at+size-room:0;
}
void web_page_reveal(web_page_t *p,const web_node_t *n,int how){
    web_page_update(p);web_rect_t r,o;if(!web_page_rect(p,n,&r))return;
    float m[4]={0},e4[4]={0};if(p->script){web_snap_edges(p,n,0,0,0,m);}
    #define WIDER(r) (r.x-=m[3],r.y-=m[0],r.w+=m[1]+m[3],r.h+=m[0]+m[2])
    WIDER(r);
    for(const web_node_t *up=n->parent;up;up=up->parent){
        const web_box_t *b=web_tree_box(p->tree,up);if(!b||(!web_box_scrolls(b,0)&&!web_box_scrolls(b,1))||!web_page_rect(p,up,&o))continue;
        web_extra_t *e=web_extra((web_node_t *)(uintptr_t)up);if(!e)continue;
        float vw=b->w-b->border[1]-b->border[3],vh=b->h-b->border[0]-b->border[2];if(p->script)web_snap_edges(p,up,1,vw,vh,e4);
        float x=e->scroll_x+into(r.x-o.x-b->border[3]-e4[3],r.w,vw-e4[1]-e4[3],0),y=e->scroll_y+into(r.y-o.y-b->border[0]-e4[0],r.h,vh-e4[0]-e4[2],how);
        web_page_scroll_box(p,b,x,y);if(!web_page_rect(p,n,&r))return;
        WIDER(r);
    }
    #undef WIDER
    memset(e4,0,sizeof(e4));if(p->script&&web_page_root(p))web_snap_edges(p,web_page_root(p),1,p->width,p->height,e4);
    web_page_scroll(p,p->scroll_x+into(r.x-e4[3],r.w,p->width-e4[1]-e4[3],0),p->scroll_y+into(r.y-e4[0],r.h,p->height-e4[0]-e4[2],how));
}
int web_page_fragment(web_page_t *p,const char *hash){
    if(*hash=='#')hash++;
    web_node_t *old=p->target;p->target=NULL;int ok=0;
    if(!*hash||!strcasecmp(hash,"top")){if(!*hash||!web_by_id(p,hash,strlen(hash)))web_page_scroll(p,p->scroll_x,0);ok=1;}
    web_node_t *n=web_by_id(p,hash,strlen(hash));
    if(!n&&*hash){char *s=strdup(hash);if(s){char *o=s;for(const char *c=hash;*c;c++){unsigned v;if(*c=='%'&&c[1]&&c[2]&&sscanf(c+1,"%2x",&v)==1){*o++=(char)v;c+=2;}else *o++=*c;}*o=0;n=web_by_id(p,s,strlen(s));
        if(!n){web_node_t *r=web_page_root(p);for(web_node_t *k=r;k&&!n;k=web_next(k,r))if(web_is(k,LXB_TAG_A)&&web_attr_is(k,"name",s))n=k;}free(s);}}
    if(n){p->target=n;ok=1;web_page_reveal(p,n,1);}
    if(old!=p->target)web_page_dirty(p,WEB_DIRTY_TREE);
    return ok;
}
void web_page_navigate(web_page_t *p,const char *url,const char *target,int replace,const web_load_request_t *post){
    if(web_url_is(url,"javascript")){
        if(!web_page_talks(p))return;
        char *s=strdup(url+11);if(!s)return;
        char *o=s;for(const char *c=url+11;*c;c++){unsigned v;if(*c=='%'&&c[1]&&c[2]&&sscanf(c+1,"%2x",&v)==1){*o++=(char)v;c+=2;}else *o++=*c;}
        *o=0;web_csp_ask_t a={.source=s,.length=strlen(s)};if(web_csp_allow(&p->csp,CSP_SCRIPT,p->url,&a))web_script_run(p->script,NULL,s,strlen(s),p->url);free(s);return;
    }
    web_page_t *to=p;
    if(target&&*target&&strcasecmp(target,"_self")){
        if(!strcasecmp(target,"_parent"))to=p->up?p->up:p;
        else if(!strcasecmp(target,"_top"))while(to->up)to=to->up;
        else{
            web_page_t *top=p,*found=NULL;while(top->up)top=top->up;
            web_page_t *queue[64];int count=1;queue[0]=top;
            for(int i=0;i<count&&!found;i++)for(web_page_t *f=queue[i]->frames;f;f=f->next_frame){if(f->frame_node&&web_attr_is(f->frame_node,"name",target)&&strcasecmp(target,"_blank"))found=f;if(count<64)queue[count++]=f;}
            if(!found){web_request_t r={.kind=WEB_ASK_OPEN,.url=(char *)(uintptr_t)url};web_view_ask(p->view,&r,NULL,NULL);return;}
            to=found;
        }
    }
    if(web_url_is(url,"file")&&!p->local)return;
    if(to->up){
        size_t n=strcspn(url,"#");if(!post&&url[n]&&n==strcspn(to->url,"#")&&!memcmp(url,to->url,n)){char *old=to->url;to->url=strdup(url);web_page_fragment(to,url+n);web_event_named(to,NULL,"hashchange",old,url,NULL);free(old);return;}
        web_page_t *u=to->up;web_node_t *f=to->frame_node;web_frame_load(u,f,url,NULL);return;
    }
    web_view_go(p->view,url,web_url_is(p->url,"http")||web_url_is(p->url,"https")?p->url:NULL,replace,post);
}
