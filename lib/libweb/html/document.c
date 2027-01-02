#include <web.h>
#include "../style/cascade.h"
#include "document.h"
#include "../image/svg.h"
#include <lexbor/html/serialize.h>
#include <lexbor/dom/interfaces/character_data.h>
#include <lexbor/dom/interfaces/element.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <limits.h>
#include <lexbor/dom/interfaces/document.h>

typedef struct {
    web_page_t *page;
    const char *base;
    web_resource_loader_t load;
    void *ctx;
    web_session_t *session;
    const int *cancel;
    web_cascade_t cascade;
    char text[4096];
    size_t n,pixels;
    web_style_t style;
    int failed,pending_break,space,cache_only,defer_images;
    unsigned requests,visited,css_visited;
    const web_csp_t *csp;
} parser_t;

static void document_free(web_document_t *d) {
    if(!d) return;
    web_forms_free(d);
    web_script_destroy(d->script);
    if(d->dom) lxb_html_document_destroy(d->dom);
    free(d->base); free(d);
}
void web_page_free(web_page_t *p) {
    if(!p) return;
    for(size_t i=0;i<p->count;i++) {
        free(p->blocks[i].text); free(p->blocks[i].href); free(p->blocks[i].src); free(p->blocks[i].anchor);
        gd_rgba_free(&p->blocks[i].pixels);
    }
    for(unsigned i=0;i<p->font_count;i++){free(p->fonts[i].url);free(p->fonts[i].data);}
    free(p->blocks); free(p->title); gd_rgba_free(&p->image); document_free(p->document); memset(p,0,sizeof(*p));
}
static int mime(const char *s,const char *name) {
    size_t n=strlen(name);
    return s && !strncasecmp(s,name,n) && (!s[n] || s[n]==';' || s[n]==' ');
}
static const char *attr(lxb_dom_node_t *n,const char *name,size_t *len) {
    return (const char *)lxb_dom_element_get_attribute(lxb_dom_interface_element(n),
                                     (const lxb_char_t *)name,strlen(name),len);
}
static char *url_attr(parser_t *p,lxb_dom_node_t *n,const char *name) {
    size_t len=0;
    const char *raw=attr(n,name,&len);
    if(!raw || !len || len>WEB_URL_MAX || memchr(raw,0,len)) return NULL;
    char *s=strndup(raw,len),*url=s?web_url(p->base,s):NULL;
    free(s); return url;
}
/* Cross-origin CSS with integrity/crossorigin requires CORS. Do not
 * prefetch it before that check, and always verify same-origin SRI. */
static int rel_contains(const char *s,size_t n,const char *word){
    size_t len=strlen(word);
    for(size_t i=0;s&&i<n;){
        while(i<n&&(s[i]==' '||s[i]=='\t'||s[i]=='\n'||s[i]=='\r'||s[i]=='\f'))i++;
        size_t start=i;
        while(i<n&&s[i]!=' '&&s[i]!='\t'&&s[i]!='\n'&&s[i]!='\r'&&s[i]!='\f')i++;
        if(i-start==len&&!strncasecmp(s+start,word,len))return 1;
    }
    return 0;
}
static int stylesheet_rel(const char *s,size_t len){
    return rel_contains(s,len,"stylesheet")&&!rel_contains(s,len,"alternate");
}
/* The only place where CSP authorizes a linked sheet: its nonce is known here. */
static char *stylesheet_url(parser_t *p,lxb_dom_node_t *n){
    char *url=url_attr(p,n,"href");
    size_t nl=0;const char *nonce=attr(n,"nonce",&nl);
    if(url&&!web_csp_allow(p->csp,CSP_STYLE,p->base,url,nonce,nl,NULL,0)){p->page->resources_failed++;free(url);return NULL;}
    if(url&&!web_same_origin(p->base,url)){
        lxb_dom_element_t *el=lxb_dom_interface_element(n);
        if(lxb_dom_element_has_attribute(el,(const lxb_char_t *)"integrity",9)||
           lxb_dom_element_has_attribute(el,(const lxb_char_t *)"crossorigin",11)){free(url);return NULL;}
    }
    return url;
}
static int resource(parser_t *p,const char *url,web_resource_kind_t kind,web_response_t *r) {
    memset(r,0,sizeof(*r));
    if((!p->load && !p->session) || !url || p->requests>=WEB_RESOURCE_MAX ||
       (!p->session && !web_same_origin(p->base,url))) return -1;
    if(kind!=WEB_RESOURCE_SCRIPT&&kind!=WEB_RESOURCE_STYLE&&!web_csp_allow(p->csp,kind==WEB_RESOURCE_FONT?CSP_FONT:CSP_IMAGE,p->base,url,NULL,0,NULL,0)){p->page->resources_failed++;return -1;}
    p->requests++;
    int rc=p->session?(p->cache_only?web_session_cached(p->session,p->base,url,kind,r):web_session_resource(p->session,p->base,url,kind,p->cancel,r)):p->load(p->base,url,p->ctx,r);
    if(rc || !r->body || !r->url ||
       r->status<200 || r->status>=300 || r->size>WEB_RESOURCE_BODY_MAX ||
       !web_same_origin(url,r->url)) {
        web_response_free(r); p->page->resources_failed++; return -1;
    }
    return 0;
}
/* Reserve critical slots independently of images. Discover all resource
 * kinds in one pass, then start a single prioritized parallel batch. */
#define PREFETCH_STYLES 24
#define PREFETCH_SCRIPTS 32
#define PREFETCH_IMAGES 48
typedef struct {
    web_resource_request_t styles[PREFETCH_STYLES],scripts[PREFETCH_SCRIPTS],images[PREFETCH_IMAGES];
    size_t ns,nj,ni;
    unsigned visited;
    int csp,scripted,viewport;
} discovery_t;
static void discovered(web_resource_request_t *list,size_t *count,size_t cap,char *url,web_resource_kind_t kind) {
    if(!url)return;
    for(size_t i=0;i<*count;i++)if(!strcmp(list[i].url,url)){free(url);return;}
    if(*count==cap){free(url);return;}
    list[(*count)++]=(web_resource_request_t){url,kind};
}
/* The renderer parses the whole document before executing scripts. Apply
 * all encountered meta policies early (more restrictive than streaming HTML).
 * Policies inside inert subtrees are not active. */
static void collect_meta(lxb_dom_node_t *n,unsigned depth,unsigned *visited,web_csp_t *p){
    if(depth>64){p->state=2;return;}
    for(;n;n=n->next){
        if(++*visited>16384){p->state=2;return;}
        if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT)continue;
        if(n->local_name==LXB_TAG_TEMPLATE||n->local_name==LXB_TAG_IFRAME||n->local_name==LXB_TAG_OBJECT||n->local_name==LXB_TAG_SCRIPT)continue;
        if(n->local_name==LXB_TAG_META){
            size_t len=0;const char *v=attr(n,"http-equiv",&len);
            if(v&&len==23&&!strncasecmp(v,"content-security-policy",23)){
                v=attr(n,"content",&len);
                if(v)web_csp_append(p->text,&p->state,v,len);
            }
        }
        if(n->first_child)collect_meta(n->first_child,depth+1,visited,p);
    }
}
static void discover(parser_t *p,lxb_dom_node_t *n,unsigned depth,discovery_t *d) {
    if(depth>64){d->csp=1;return;}
    for(;n && d->visited<16384;n=n->next) {
        d->visited++;
        if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT)continue;
        uintptr_t tag=n->local_name;
        if(tag==LXB_TAG_TEMPLATE || tag==LXB_TAG_IFRAME || tag==LXB_TAG_OBJECT)continue;
        size_t len=0;
        if(tag==LXB_TAG_SCRIPT) {
            if(d->scripted && !d->csp && d->nj<PREFETCH_SCRIPTS)
                discovered(d->scripts,&d->nj,PREFETCH_SCRIPTS,web_script_resource_url(n,p->base,p->csp),WEB_RESOURCE_SCRIPT);
            continue;
        }
        if(tag==LXB_TAG_IMG && !p->defer_images && d->ni<PREFETCH_IMAGES)
            discovered(d->images,&d->ni,PREFETCH_IMAGES,url_attr(p,n,"src"),WEB_RESOURCE_IMAGE);
        else if(tag==LXB_TAG_LINK && d->ns<PREFETCH_STYLES) {
            const char *rel=attr(n,"rel",&len);
            if(stylesheet_rel(rel,len)) {
                const char *media=attr(n,"media",&len);
                if(!len || web_css_media(media,len,d->viewport))
                    discovered(d->styles,&d->ns,PREFETCH_STYLES,stylesheet_url(p,n),WEB_RESOURCE_STYLE);
            }
        }
        if(n->first_child)discover(p,n->first_child,depth+1,d);
    }
}
static void prefetch_discovered(parser_t *p,discovery_t *d) {
    web_resource_request_t req[PREFETCH_STYLES+PREFETCH_SCRIPTS+PREFETCH_IMAGES];
    size_t count=0;
    for(size_t i=0;i<d->ns;i++)req[count++]=d->styles[i];
    if(!d->csp && d->visited<16384)
        for(size_t i=0;i<d->nj;i++)req[count++]=d->scripts[i];
    for(size_t i=0;i<d->ni;i++)req[count++]=d->images[i];
    if(p->session)web_session_prefetch(p->session,req,count,p->cancel);
    for(size_t i=0;i<d->ns;i++)free((void *)d->styles[i].url);
    for(size_t i=0;i<d->nj;i++)free((void *)d->scripts[i].url);
    for(size_t i=0;i<d->ni;i++)free((void *)d->images[i].url);
}
static void sheets(parser_t *p,lxb_dom_node_t *n,unsigned depth) {
    if(depth>64) return;
    for(;n && p->css_visited<16384 && p->cascade.sheet_count<WEB_SHEET_MAX;n=n->next) {
        if(p->cascade.stopped||(p->cascade.stop&&p->cascade.stop(p->cascade.stop_ctx))){p->cascade.stopped=1;return;}
        p->css_visited++;
        if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT) continue;
        uintptr_t tag=n->local_name;
        if(tag==LXB_TAG_TEMPLATE || tag==LXB_TAG_SCRIPT || tag==LXB_TAG_IFRAME) continue;
        size_t len=0;
        const char *media=attr(n,"media",&len);
        int screen=!len || web_css_media(media,len,p->cascade.viewport);
        if(tag==LXB_TAG_STYLE && screen) {
            char *css=malloc(WEB_CSS_BYTES_MAX+1);
            if(!css) continue;
            size_t used=0;
            for(lxb_dom_node_t *ch=n->first_child;ch;ch=ch->next) {
                if(ch->type!=LXB_DOM_NODE_TYPE_TEXT) continue;
                lxb_dom_character_data_t *d=(lxb_dom_character_data_t *)ch;
                if(d->data.length>WEB_CSS_BYTES_MAX-used) { used=0; break; }
                memcpy(css+used,d->data.data,d->data.length); used+=d->data.length;
            }
            size_t nl=0;const char *nonce=attr(n,"nonce",&nl);
            if(web_csp_allow(p->csp,CSP_STYLE,p->base,NULL,nonce,nl,css,used))web_cascade_add(&p->cascade,css,used);
            free(css);
        } else if(tag==LXB_TAG_LINK && screen) {
            const char *rel=attr(n,"rel",&len);
            if(stylesheet_rel(rel,len) &&
               p->requests<PREFETCH_STYLES) {
                char *url=stylesheet_url(p,n);
                web_response_t r;
                if(!resource(p,url,WEB_RESOURCE_STYLE,&r)) {
                    size_t il=0;const char *integrity=attr(n,"integrity",&il);
                    char *copy=integrity&&il&&il<=2048&&!memchr(integrity,0,il)?strndup(integrity,il):NULL;
                    int valid=!integrity||(copy&&web_sri_verify(copy,r.body,r.size));
                    free(copy);
                    if(valid&&mime(r.mime,"text/css")){p->cascade.source_url=r.url;web_cascade_add(&p->cascade,r.body,r.size);p->cascade.source_url=NULL;}
                    else p->page->resources_failed++;
                    web_response_free(&r);
                }
                free(url);
            }
        } else if(n->first_child) sheets(p,n->first_child,depth+1);
    }
}
static int equal(web_style_t a,web_style_t b) {
    return a.color==b.color && a.background==b.background && a.color_alpha==b.color_alpha && a.color_alpha_set==b.color_alpha_set && a.background_alpha==b.background_alpha && a.background_alpha_set==b.background_alpha_set && a.letter_spacing==b.letter_spacing && a.word_spacing==b.word_spacing && a.vertical_align==b.vertical_align && a.line_clamp==b.line_clamp && a.scale==b.scale && a.font_px==b.font_px && a.font_weight==b.font_weight && a.font_italic==b.font_italic && !strcmp(a.font_family,b.font_family) && !strcmp(a.font_local,b.font_local) && a.font_remote==b.font_remote && a.align==b.align && a.whitespace==b.whitespace && a.decoration==b.decoration && a.line_height==b.line_height && a.hidden==b.hidden && a.pointer_none==b.pointer_none && a.transform==b.transform && a.list_style==b.list_style && a.text_indent==b.text_indent && a.decoration_thickness==b.decoration_thickness && a.decoration_color==b.decoration_color && a.decoration_color_set==b.decoration_color_set && a.event_node==b.event_node &&
        ((!a.href && !b.href) || (a.href && b.href && !strcmp(a.href,b.href)));
}
static unsigned load_font(parser_t *p,const char *url){
    if(!url||!p->base||!web_same_origin(p->base,url)||(!p->session&&!p->load))return 0;
    web_page_t *page=p->page;
    for(unsigned i=0;i<page->font_count;i++)if(!strcmp(page->fonts[i].url,url))return page->fonts[i].data?i+1:0;
    if(page->font_count>=WEB_FONT_MAX)return 0;
    char *copy=strdup(url);if(!copy)return 0;
    unsigned id=page->font_count++;web_font_resource_t *font=&page->fonts[id];font->url=copy;
    web_response_t r;if(resource(p,url,WEB_RESOURCE_FONT,&r))return 0;
    /* Reject non-font bodies before handing bytes to the application font parser. */
    int valid=r.size>=12&&r.size<=WEB_FONT_BYTES_MAX&&
        (!memcmp(r.body,"wOFF",4)||!memcmp(r.body,"wOF2",4)||!memcmp(r.body,"OTTO",4)||!memcmp(r.body,"ttcf",4)||
         ((unsigned char)r.body[0]==0&&(unsigned char)r.body[1]==1&&r.body[2]==0&&r.body[3]==0));
    if(valid){font->data=r.body;font->size=r.size;r.body=NULL;}
    else page->resources_failed++;
    web_response_free(&r);return font->data?id+1:0;
}
static web_block_t *append(parser_t *p,const char *text,size_t n,web_style_t style) {
    web_page_t *page=p->page;
    if(p->failed || page->truncated) return NULL;
    if(page->count==WEB_BLOCK_MAX || n>WEB_TEXT_MAX-page->text_size) {
        page->truncated=1; return NULL;
    }
    if(page->count==page->capacity) {
        size_t cap=page->capacity?page->capacity*2:32;
        web_block_t *b=realloc(page->blocks,cap*sizeof(*b));
        if(!b) { p->failed=1; return NULL; }
        page->blocks=b; page->capacity=cap;
    }
    web_block_t b={.text=strndup(text,n),.href=style.href?strdup(style.href):NULL,
        .color=style.color,.color_alpha=style.color_alpha,.color_alpha_set=style.color_alpha_set,.background_alpha=style.background_alpha,.background_alpha_set=style.background_alpha_set,.scale=style.scale,.align=style.align,.background=style.background,.break_before=p->pending_break,.event_node=style.event_node,.whitespace=style.whitespace,.decoration=style.decoration,.line_height=style.line_height,.hidden=style.hidden,.pointer_none=style.pointer_none,.transform=style.transform,.list_style=style.list_style,.letter_spacing=style.letter_spacing,.word_spacing=style.word_spacing,.vertical_align=style.vertical_align,.line_clamp=style.line_clamp,.text_indent=style.text_indent,.decoration_color=style.decoration_color,.decoration_color_set=style.decoration_color_set,.decoration_thickness=style.decoration_thickness};
    memcpy(b.font_family,style.font_family,sizeof(b.font_family));memcpy(b.font_local,style.font_local,sizeof(b.font_local));b.font_weight=style.font_weight;b.font_italic=style.font_italic;b.font_px=style.font_px;
    if(!b.text || (style.href && !b.href)) {
        free(b.text); free(b.href); p->failed=1; return NULL;
    }
    if(n&&style.font_remote&&!style.font_local[0])b.font_resource=load_font(p,style.font_remote);
    page->text_size+=strlen(b.text); p->pending_break=0;
    page->blocks[page->count]=b;
    return &page->blocks[page->count++];
}
static void flush(parser_t *p) {
    if(p->n) append(p,p->text,p->n,p->style);
    p->n=0;
}
static void linebreak(parser_t *p,int gap) {
    flush(p); p->space=0;
    if(p->pending_break<gap) p->pending_break=gap;
}
static void text(parser_t *p,const char *s,size_t n,web_style_t style) {
    if(!s || p->failed || p->page->truncated) return;
    if(!equal(p->style,style)) { flush(p); p->style=style; }
    for(size_t i=0;i<n && !p->failed && !p->page->truncated;) {
        unsigned char c=(unsigned char)s[i];
        if((style.whitespace==WEB_SPACE_PRE||style.whitespace==WEB_SPACE_PRESERVE||style.whitespace==WEB_SPACE_PRE_LINE)&&(c=='\n'||c=='\r')){
            if(c=='\r'&&i+1<n&&s[i+1]=='\n')i++;
            p->space=0;if(p->n+2>=sizeof(p->text))flush(p);
            p->text[p->n++]='\n';i++;continue;
        }
        if((style.whitespace==WEB_SPACE_PRESERVE||style.whitespace==WEB_SPACE_PRE)&&(c==' '||c=='\t'||c=='\f')){
            p->space=0;unsigned count=c=='\t'?4:1;
            if(p->n+count+1>=sizeof(p->text))flush(p);
            while(count--)p->text[p->n++]=' ';i++;continue;
        }
        if(c==' ' || c=='\r' || c=='\n' || c=='\t' || c=='\f') {
            if(p->n || (p->page->count && !p->pending_break)) p->space=1;
            i++; continue;
        }
        if(c<32 || c==127) { i++; continue; }
        size_t k=1;
        while(i+k<n && k<4 && ((unsigned char)s[i+k]&0xc0)==0x80) k++;
        if(p->n+k+1>=sizeof(p->text)) flush(p);
        if(p->space) p->text[p->n++]=' ';
        p->space=0;
        if(k==1&&style.transform){
            int capital=style.transform==3&&(!p->n||p->text[p->n-1]==' '||p->text[p->n-1]=='\n');
            if((style.transform==1||capital)&&c>='a'&&c<='z')c-=32;
            else if(style.transform==2&&c>='A'&&c<='Z')c+=32;
            p->text[p->n++]=(char)c;
        }else{memcpy(p->text+p->n,s+i,k);p->n+=k;}
        i+=k;
    }
}
static int block(uintptr_t t) {
    switch(t) {
    case LXB_TAG_P: case LXB_TAG_H1: case LXB_TAG_H2: case LXB_TAG_H3:
    case LXB_TAG_H4: case LXB_TAG_H5: case LXB_TAG_H6: case LXB_TAG_BLOCKQUOTE:
    case LXB_TAG_PRE: return 2;
    case LXB_TAG_DIV: case LXB_TAG_SECTION: case LXB_TAG_ARTICLE: case LXB_TAG_LI:
    case LXB_TAG_UL: case LXB_TAG_OL: case LXB_TAG_BR: case LXB_TAG_HR:
    case LXB_TAG_TR: case LXB_TAG_HEADER: case LXB_TAG_FOOTER: case LXB_TAG_NAV:
    case LXB_TAG_MAIN: case LXB_TAG_TABLE: case LXB_TAG_FORM:
    case LXB_TAG_FIELDSET: case LXB_TAG_LEGEND:
    case LXB_TAG_ASIDE: case LXB_TAG_FIGURE: case LXB_TAG_FIGCAPTION:
    case LXB_TAG_DETAILS: case LXB_TAG_SUMMARY: case LXB_TAG_ADDRESS: case LXB_TAG_DL: case LXB_TAG_DT: case LXB_TAG_DD:
    case LXB_TAG_THEAD: case LXB_TAG_TBODY: case LXB_TAG_TFOOT: case LXB_TAG_CAPTION: return 1;
    default: return 0;
    }
}
/* HTML image dimensions are presentational hints; author CSS overrides them. */
static int image_dimension(lxb_dom_node_t *node,const char *name) {
    size_t len=0;
    const char *s=attr(node,name,&len);
    if(!s || !len || len>4) return 0;
    int v=0;
    for(size_t i=0;i<len;i++) {
        if(s[i]<'0' || s[i]>'9') return 0;
        v=v*10+s[i]-'0';
    }
    return v<=4096?v:0;
}
static int base64_digit(unsigned char c) {
    if(c>='A' && c<='Z')return c-'A';
    if(c>='a' && c<='z')return c-'a'+26;
    if(c>='0' && c<='9')return c-'0'+52;
    return c=='+'?62:c=='/'?63:-1;
}
/* Embedded raster images never become navigation URLs or network requests. */
static int decode_image(const void *data,size_t n,const char *type,size_t budget,gd_rgba_t *out) {
    return mime(type,"image/svg+xml")?web_svg_decode(data,n,budget,out):gd_rgba_decode_limit(data,n,budget,out);
}
static int data_image(const char *s,size_t len,size_t budget,gd_rgba_t *out) {
    static const char *types[]={"data:image/png;base64,","data:image/jpeg;base64,",
        "data:image/gif;base64,","data:image/webp;base64,","data:image/bmp;base64,","data:image/svg+xml;base64,"};
    size_t start=0;
    for(size_t i=0;i<sizeof(types)/sizeof(*types);i++) {
        size_t n=strlen(types[i]);
        if(len>=n && !strncasecmp(s,types[i],n)){start=n;break;}
    }
    if(!start || !budget)return -1;
    size_t count=len-start;
    if(!count || count%4 || count>(WEB_RESOURCE_BODY_MAX/3)*4)return -1;
    unsigned char *raw=malloc(count/4*3);
    if(!raw)return -1;
    size_t used=0;
    for(size_t i=start;i<len;i+=4) {
        int a=base64_digit(s[i]),b=base64_digit(s[i+1]);
        int c=base64_digit(s[i+2]),d=base64_digit(s[i+3]);
        int last=i+4==len;
        if(a<0 || b<0 || (c<0 && (!last || s[i+2]!='=' || s[i+3]!='=')) ||
           (d<0 && (!last || s[i+3]!='='))) {free(raw);return -1;}
        raw[used++]=(unsigned char)((a<<2)|(b>>4));
        if(c>=0)raw[used++]=(unsigned char)((b<<4)|(c>>2));
        if(c>=0 && d>=0)raw[used++]=(unsigned char)((c<<6)|d);
    }
    int rc=decode_image(raw,used,!strncasecmp(s,"data:image/svg+xml;",19)?"image/svg+xml":NULL,budget,out);
    free(raw);return rc;
}
/* Read intrinsic size only from embedded or already cached image bytes.
 * This API must not start network I/O on the JS/UI thread. */
int web_image_intrinsic(web_script_t *s,lxb_dom_node_t *n,int *w,int *h){
    *w=*h=0;
    if(!n||n->type!=LXB_DOM_NODE_TYPE_ELEMENT||n->local_name!=LXB_TAG_IMG)return 0;
    size_t len=0;const char *raw=attr(n,"src",&len);
    if(!raw||!len)return 1;
    gd_rgba_t pixels={0};int rc=-1,complete=0;
    if(len>=5&&!strncasecmp(raw,"data:",5)){
        if(web_csp_allow(s->csp,CSP_IMAGE,s->base,"data:",NULL,0,NULL,0))
            rc=data_image(raw,len,WEB_IMAGE_PIXELS,&pixels);
        complete=1;
    }else if(s->base&&s->session&&len<=WEB_URL_MAX&&!memchr(raw,0,len)){
        char *copy=strndup(raw,len),*url=copy?web_url(s->base,copy):NULL;free(copy);
        web_response_t r={0};
        if(url&&!web_session_cached(s->session,s->base,url,WEB_RESOURCE_IMAGE,&r)){
            rc=decode_image(r.body,r.size,r.mime,WEB_IMAGE_PIXELS,&pixels);complete=1;
        }
        web_response_free(&r);free(url);
    }
    if(!rc){*w=pixels.width;*h=pixels.height;}
    gd_rgba_free(&pixels);return complete;
}
static void background_image(parser_t *p,web_block_t *b,const char *url){
    if(!url||!*url||!web_csp_allow(p->csp,CSP_IMAGE,p->base,url,NULL,0,NULL,0))return;
    b->src=web_url(p->base,url);
    if(!b->src||p->defer_images||(!p->load&&!p->session)||p->pixels>=WEB_IMAGE_PIXELS)return;
    web_response_t r;
    if(!resource(p,b->src,WEB_RESOURCE_IMAGE,&r)){
        if(!r.mime||strncasecmp(r.mime,"image/",6)||decode_image(r.body,r.size,r.mime,WEB_IMAGE_PIXELS-p->pixels,&b->pixels))p->page->resources_failed++;
        else p->pixels+=(size_t)b->pixels.width*b->pixels.height;
        web_response_free(&r);
    }
}
static void image(parser_t *p,lxb_dom_node_t *n,web_style_t style) {
    flush(p);
    if(p->space && p->page->count && !p->pending_break) append(p," ",1,style);
    p->space=0;
    char *src=url_attr(p,n,"src");
    size_t len=0;
    const char *alt=attr(n,"alt",&len);
    if(!alt || !len) { alt="[Image]"; len=7; }
    if(len>1024) len=1024;
    if(!style.href && src) { style.href=src; style.color=0x1559a1; }
    web_block_t *b=append(p,alt,len,style);
    if(!b) { free(src); return; }
    b->src=src; b->box=style.box;
    size_t raw_len=0;
    const char *raw=attr(n,"src",&raw_len);
    if(raw && raw_len>=5 && !strncasecmp(raw,"data:",5)) {
        if(!web_csp_allow(p->csp,CSP_IMAGE,p->base,"data:",NULL,0,NULL,0)){p->page->resources_failed++;return;}
        if(data_image(raw,raw_len,WEB_IMAGE_PIXELS-p->pixels,&b->pixels))p->page->resources_failed++;
        else p->pixels+=(size_t)b->pixels.width*b->pixels.height;
    } else if(!p->defer_images && (p->load || p->session) && src && p->pixels<WEB_IMAGE_PIXELS) {
        web_response_t r;
        if(!resource(p,src,WEB_RESOURCE_IMAGE,&r)) {
            if(!r.mime || strncasecmp(r.mime,"image/",6) ||
               decode_image(r.body,r.size,r.mime,WEB_IMAGE_PIXELS-p->pixels,&b->pixels))
                p->page->resources_failed++;
            else p->pixels+=(size_t)b->pixels.width*b->pixels.height;
            web_response_free(&r);
        }
    }
    p->space=0;
}
static void anchor(parser_t *p,lxb_dom_node_t *n,web_style_t style) {
    size_t len=0;
    const char *id=attr(n,"id",&len);
    if(!len && n->local_name==LXB_TAG_A)id=attr(n,"name",&len);
    if(!id || !len || len>WEB_URL_MAX || memchr(id,0,len))return;
    flush(p);
    int pending=p->pending_break;
    web_block_t *b=append(p,"",0,style);
    p->pending_break=pending;
    if(!b)return;
    b->anchor=strndup(id,len);
    if(!b->anchor){p->failed=1;return;}
    b->box_kind=3;
    b->break_before=0;
}
typedef struct {char *data;size_t used;} svg_buffer_t;
static lxb_status_t svg_bytes(const lxb_char_t *data,size_t len,void *ctx) {
    svg_buffer_t *b=ctx;
    if(len>131072-b->used)return LXB_STATUS_ERROR;
    memcpy(b->data+b->used,data,len);b->used+=len;return LXB_STATUS_OK;
}
static void inline_svg(parser_t *p,lxb_dom_node_t *n,web_style_t style) {
    flush(p);p->space=0;
    web_block_t *b=append(p,"[SVG]",5,style);
    if(!b)return;
    b->box=style.box;
    svg_buffer_t buffer={.data=malloc(131072)};
    if(!buffer.data){p->page->resources_failed++;return;}
    if(lxb_html_serialize_tree_cb(n,svg_bytes,&buffer)!=LXB_STATUS_OK ||
       web_svg_decode_styled(buffer.data,buffer.used,WEB_IMAGE_PIXELS-p->pixels,&b->pixels,style.color,style.svg_fill,style.svg_stroke))
        p->page->resources_failed++;
    else p->pixels+=(size_t)b->pixels.width*b->pixels.height;
    free(buffer.data);
}
static void generated(parser_t *p,lxb_dom_node_t *n,web_style_t inherited,int after) {
    if(!p->cascade.pseudo_count)return;
    web_style_t style=inherited;style.box=(web_box_style_t){0};style.display=WEB_DISPLAY_DEFAULT;
    char content[256];web_cascade_generated(&p->cascade,n,after,&style,content);
    if(!*content || style.display==WEB_DISPLAY_NONE)return;
    if(style.display==WEB_DISPLAY_BLOCK)linebreak(p,1);
    text(p,content,strlen(content),style);
    if(style.display==WEB_DISPLAY_BLOCK)linebreak(p,1);
}
static void html_defaults(uintptr_t tag,web_style_t *s){
    if(tag==LXB_TAG_B||tag==LXB_TAG_STRONG||tag==LXB_TAG_TH||(tag>=LXB_TAG_H1&&tag<=LXB_TAG_H6))s->font_weight=700;
    if(tag==LXB_TAG_I||tag==LXB_TAG_EM)s->font_italic=1;
    if(tag==LXB_TAG_CODE||tag==LXB_TAG_PRE||tag==LXB_TAG_KBD||tag==LXB_TAG_SAMP)strcpy(s->font_family,"monospace");
    if(tag==LXB_TAG_PRE)s->whitespace=WEB_SPACE_PRE;
    if(tag==LXB_TAG_U||tag==LXB_TAG_INS||tag==LXB_TAG_A)s->decoration|=WEB_DECOR_UNDERLINE;
    if(tag==LXB_TAG_S||tag==LXB_TAG_DEL||tag==LXB_TAG_STRIKE)s->decoration|=WEB_DECOR_STRIKE;
    if(tag==LXB_TAG_HR){s->box.height=1;s->background=0xb0b0b0;}
}
static void list_marker(parser_t *p,lxb_dom_node_t *n,web_style_t style){
    if(style.list_style==1)return;
    if(style.list_style>=2&&style.list_style<=4){const char *mark=style.list_style==2?"• ":style.list_style==3?"◦ ":"▪ ";text(p,mark,strlen(mark),style);return;}
    if(style.list_style==5||(n->parent&&n->parent->local_name==LXB_TAG_OL)){
        int ordinal=1;unsigned visited=0;
        for(lxb_dom_node_t *s=n->prev;s&&visited++<4096;s=s->prev)
            if(s->type==LXB_DOM_NODE_TYPE_ELEMENT&&s->local_name==LXB_TAG_LI)ordinal++;
        char buf[32];int k=snprintf(buf,sizeof(buf),"%d. ",ordinal);if(k>0)text(p,buf,(size_t)k,style);
    }else text(p,"- ",2,style);
}
static void walk(parser_t *p,lxb_dom_node_t *n,web_style_t style,unsigned depth) {
    if(depth>64) { p->page->truncated=1; return; }
    for(;n && !p->failed && !p->page->truncated;n=n->next) {
        if(++p->visited>16384) { p->page->truncated=1; break; }
        if(n->type==LXB_DOM_NODE_TYPE_TEXT) {
            lxb_dom_character_data_t *d=(lxb_dom_character_data_t *)n;
            text(p,(const char *)d->data.data,d->data.length,style); continue;
        }
        if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT) continue;
        uintptr_t tag=n->local_name;
        if(tag==LXB_TAG_SCRIPT || tag==LXB_TAG_STYLE || tag==LXB_TAG_TEMPLATE ||
           tag==LXB_TAG_IFRAME || tag==LXB_TAG_OBJECT || tag==LXB_TAG_HEAD) continue;
        if(lxb_dom_element_has_attribute(lxb_dom_interface_element(n),(const lxb_char_t *)"hidden",6)) continue;
        web_style_t inner=style; inner.parent_display=style.display;inner.display=WEB_DISPLAY_DEFAULT; inner.box=(web_box_style_t){0};inner.background=WEB_TRANSPARENT;inner.background_alpha_set=0;inner.bg_url[0]=0;inner.animation_name[0]=0;inner.vertical_align=0;inner.line_clamp=0;
        if(p->page->document) inner.event_node=n;
        html_defaults(tag,&inner);
        if(tag==LXB_TAG_NOSCRIPT&&p->page->document&&p->page->document->script)continue;
        if(tag==LXB_TAG_H1 || tag==LXB_TAG_H2) {inner.scale=2;inner.font_px=24;}
        if(tag==LXB_TAG_TH) inner.align=WEB_ALIGN_CENTER;
        if(tag==LXB_TAG_TD || tag==LXB_TAG_TH) {
            for(unsigned side=0;side<4;side++)inner.box.padding[side]=2;
            int cols=image_dimension(n,"colspan"),rows=image_dimension(n,"rowspan");
            inner.box.colspan=cols>0 && cols<=64?(unsigned)cols:1;
            inner.box.rowspan=rows>0 && rows<=512?(unsigned)rows:1;
        }
        char *href=NULL;
        if(tag==LXB_TAG_A && (href=url_attr(p,n,"href"))) { inner.href=href; inner.color=0x1559a1; }
        if(tag==LXB_TAG_IMG) {
            inner.box.width=image_dimension(n,"width");
            inner.box.height=image_dimension(n,"height");
        }
        web_cascade_apply(&p->cascade,n,&inner);
        if(inner.display==WEB_DISPLAY_NONE) { free(href); continue; }
        anchor(p,n,inner);
        if(inner.display==WEB_DISPLAY_CONTENTS){if(n->first_child)walk(p,n->first_child,inner,depth+1);if(href){flush(p);p->style=style;}free(href);continue;}
        if(n->ns==LXB_NS_SVG && tag==LXB_TAG_SVG) {inline_svg(p,n,inner);free(href);continue;}
        if(inner.display==WEB_DISPLAY_GRID||inner.display==WEB_DISPLAY_INLINE_GRID) inner.box.mode=WEB_BOX_GRID;
        else if(inner.display==WEB_DISPLAY_FLEX||inner.display==WEB_DISPLAY_INLINE_FLEX) {
            if(inner.box.mode!=WEB_BOX_FLEX_COLUMN) inner.box.mode=WEB_BOX_FLEX_ROW;
        } else if(inner.display==WEB_DISPLAY_DEFAULT && tag==LXB_TAG_TABLE) inner.box.mode=WEB_BOX_TABLE;
        else if(inner.display==WEB_DISPLAY_DEFAULT && tag==LXB_TAG_TR) inner.box.mode=WEB_BOX_TABLE_ROW;
        else if(inner.display==WEB_DISPLAY_DEFAULT && (tag==LXB_TAG_THEAD || tag==LXB_TAG_TBODY || tag==LXB_TAG_TFOOT)) inner.box.mode=WEB_BOX_TABLE_GROUP;
        else if(inner.display==WEB_DISPLAY_DEFAULT && tag==LXB_TAG_CAPTION) inner.box.mode=WEB_BOX_TABLE_CAPTION;
        else inner.box.mode=WEB_BOX_FLOW;
        inner.box.inline_box=inner.display==WEB_DISPLAY_INLINE_BLOCK||inner.display==WEB_DISPLAY_INLINE_FLEX||inner.display==WEB_DISPLAY_INLINE_GRID;
        int gap=inner.box.inline_box?0:block(tag);
        if(inner.display==WEB_DISPLAY_BLOCK && !gap) gap=1;
        if(inner.display==WEB_DISPLAY_INLINE && tag!=LXB_TAG_BR) gap=0;
        if(tag==LXB_TAG_INPUT || tag==LXB_TAG_TEXTAREA || tag==LXB_TAG_BUTTON || tag==LXB_TAG_SELECT) {
            unsigned id=web_form_register(p->page->document,n);
            web_form_info_t info;
            if(id && !web_form_info(p->page,id,&info)) {
                flush(p);
                if(gap) linebreak(p,gap);
                else if(p->space && p->page->count && !p->pending_break) append(p," ",1,style);
                p->space=0;
                web_block_t *b=append(p,"",0,inner);
                if(b) { b->control=id; b->box=inner.box; free(b->href); b->href=NULL; }
                if(gap) linebreak(p,gap);
            }
            free(href);
            continue;
        }
        int boxed=inner.box.opacity_set || inner.box.affine_set || inner.line_clamp || inner.box.inline_box || inner.box.intrinsic_width || inner.bg_url[0] || inner.box.animation_defined || inner.box.transition_ms || inner.box.z_set || inner.box.position || inner.box.overflow_x || inner.box.overflow_y || inner.box.text_ellipsis || inner.box.translate_x || inner.box.translate_y || inner.box.transform_scale || inner.box.radius || inner.box.corner_mask || inner.box.gradient || inner.box.shadow || inner.box.mode || inner.box.width || inner.box.height || inner.box.min_height || inner.box.min_width || inner.box.has_max_height || inner.box.aspect_w || inner.box.order || inner.box.grid_col || inner.box.grid_row || inner.box.grid_span || inner.box.grid_row_span || inner.box.self_align || inner.box.has_max_width || inner.box.auto_margin || inner.box.border || inner.box.border_mask ||
            inner.box.margin[0] || inner.box.margin[1] || inner.box.margin[2] || inner.box.margin[3] ||
            inner.box.padding[0] || inner.box.padding[1] || inner.box.padding[2] || inner.box.padding[3] ||
            (gap && inner.background!=style.background) || style.box.mode;
        size_t opening=SIZE_MAX;
        if(boxed && tag!=LXB_TAG_BR && tag!=LXB_TAG_IMG) {
            if(!inner.box.inline_box)linebreak(p,gap?gap:1);else{flush(p);p->space=0;}
            web_block_t *b=append(p,"",0,inner);
            if(b) { opening=p->page->count-1; b->box_kind=1; b->box=inner.box; background_image(p,b,inner.bg_url); }
        } else if(gap) linebreak(p,gap);
        if(opening!=SIZE_MAX){inner.background=WEB_TRANSPARENT;inner.background_alpha_set=0;}
        if(tag!=LXB_TAG_IMG)generated(p,n,inner,0);
        if(tag==LXB_TAG_LI)list_marker(p,n,inner);
        if(tag==LXB_TAG_IMG) image(p,n,inner);
        else if(tag==LXB_TAG_DETAILS&&!lxb_dom_element_has_attribute(lxb_dom_interface_element(n),(const lxb_char_t *)"open",4)){
            for(lxb_dom_node_t *ch=n->first_child;ch;ch=ch->next)if(ch->type==LXB_DOM_NODE_TYPE_ELEMENT&&ch->local_name==LXB_TAG_SUMMARY){
                if(ch->first_child)walk(p,ch->first_child,inner,depth+1);break;
            }
        }else if(n->first_child) walk(p,n->first_child,inner,depth+1);
        if(tag!=LXB_TAG_IMG)generated(p,n,inner,1);
        if((tag==LXB_TAG_TD || tag==LXB_TAG_TH) && opening==SIZE_MAX) text(p," ",1,inner);
        if(opening!=SIZE_MAX) {
            flush(p); p->space=0;
            web_block_t *end=append(p,"",0,inner);
            if(end) {
                end->box_kind=2; p->page->blocks[opening].box_end=p->page->count-1;
            } else {
                /* An unclosed marker falls back to plain flow. */
                p->page->blocks[opening].box_kind=0;
            }
            p->pending_break=0;
        }
        if(gap) linebreak(p,gap);
        if(href) { flush(p); p->style=style; free(href); }
    }
}
/* Resolve a bounded ancestor chain with the same author cascade used by
 * rendering. Only cached stylesheets are used: JS cannot block on network. */
static int computed_stop(void *opaque){return web_script_budget_expired(opaque);}
void web_document_computed_clear(web_script_t *s) {
    if(!s||!s->computed_cache)return;
    parser_t *p=s->computed_cache;
    web_cascade_free(&p->cascade);
    free(p);s->computed_cache=NULL;
}
/* Reuse parsed author rules across getComputedStyle calls. The ancestor's
 * inline declarations are resolved afresh. Never parse the entire document's
 * stylesheets repeatedly within one JavaScript turn. */
int web_document_computed_script(web_script_t *s,lxb_dom_node_t *node,web_style_t *out) {
    if(!s||!s->document||!node||!out||node->type!=LXB_DOM_NODE_TYPE_ELEMENT||web_script_budget_expired(s))return -1;
    web_document_t *d=s->document;
    int height=d->viewport_height>0?d->viewport_height:768;
    if(s->computed_cache&&(s->computed_width!=s->viewport||s->computed_height!=height||
       (!s->computed_turn&&s->computed_revision!=s->render_revision)))web_document_computed_clear(s);
    parser_t *p=s->computed_cache;
    if(!p){
        p=calloc(1,sizeof(*p));if(!p)return -1;
        if(web_cascade_init(&p->cascade)){free(p);return -1;}
        web_page_t page={0};
        p->page=&page;p->base=s->base;p->session=s->session;p->cache_only=1;p->csp=s->csp;
        p->cascade.viewport=s->viewport;p->cascade.viewport_height=height;
        p->cascade.csp=s->csp;p->cascade.base=s->base;
        p->cascade.stop=computed_stop;p->cascade.stop_ctx=s;
        sheets(p,lxb_dom_interface_node(s->dom)->first_child,0);p->page=NULL;
        if(p->cascade.stopped||web_script_budget_expired(s)){web_cascade_free(&p->cascade);free(p);return -1;}
        s->computed_cache=p;s->computed_revision=s->render_revision;
        s->computed_width=s->viewport;s->computed_height=height;s->computed_turn=1;
    }
    web_cascade_t *c=&p->cascade;
    /* Each query has temporary custom-property scopes and match counters. */
    while(c->allocated_vars){web_css_var_t *v=c->allocated_vars;c->allocated_vars=v->allocated;free(v);}
    c->var_count=0;c->checks=0;c->scans=0;c->inline_count=0;c->root_font_px=16;c->stopped=0;
    c->scan_limit=250000;
    c->hover=d->hover;c->active=d->active;c->focus=d->focus;c->keyboard_focus=d->keyboard_focus;
    lxb_dom_node_t *chain[65];unsigned n=0;
    for(lxb_dom_node_t *cur=node;cur&&cur->type==LXB_DOM_NODE_TYPE_ELEMENT;cur=cur->parent){
        if(n==65)return -1;
        chain[n++]=cur;
    }
    web_style_t style={.color=0x20242b,.background=WEB_TRANSPARENT,.scale=1,.font_px=16};
    while(n){
        if(web_script_budget_expired(s))return -1;
        lxb_dom_node_t *cur=chain[--n];uintptr_t tag=cur->local_name;
        style.parent_display=style.display;style.display=WEB_DISPLAY_DEFAULT;style.box=(web_box_style_t){0};style.bg_url[0]=0;style.animation_name[0]=0;
        html_defaults(tag,&style);
        if(tag==LXB_TAG_H1||tag==LXB_TAG_H2){style.scale=2;style.font_px=24;}
        if(tag==LXB_TAG_TH)style.align=WEB_ALIGN_CENTER;
        if(tag==LXB_TAG_A)style.color=0x1559a1;
        web_cascade_apply(c,cur,&style);
        if(c->stopped||c->scans>=c->scan_limit)return -1;
        if(lxb_dom_element_has_attribute(lxb_dom_interface_element(cur),(const lxb_char_t *)"hidden",6))style.display=WEB_DISPLAY_NONE;
        if(style.display==WEB_DISPLAY_DEFAULT)style.display=block(tag)||tag==LXB_TAG_HTML||tag==LXB_TAG_BODY?WEB_DISPLAY_BLOCK:WEB_DISPLAY_INLINE;
    }
    *out=style;return 0;
}
static size_t root_open(parser_t *p,web_style_t *s){
    if(s->display==WEB_DISPLAY_GRID)s->box.mode=WEB_BOX_GRID;
    else if(s->display==WEB_DISPLAY_FLEX&&s->box.mode!=WEB_BOX_FLEX_COLUMN)s->box.mode=WEB_BOX_FLEX_ROW;
    if(s->display==WEB_DISPLAY_CONTENTS)return SIZE_MAX;
    web_box_style_t zero={0};
    if(!s->bg_url[0]&&!(s->background_alpha_set&&s->background!=WEB_TRANSPARENT&&s->background_alpha<255)&&!memcmp(&s->box,&zero,sizeof(zero)))return SIZE_MAX;
    web_block_t *b=append(p,"",0,*s);if(!b)return SIZE_MAX;
    size_t index=p->page->count-1;b->box_kind=1;b->box=s->box;background_image(p,b,s->bg_url);return index;
}
static void root_close(parser_t *p,size_t opening,web_style_t s){
    if(opening==SIZE_MAX)return;
    flush(p);p->space=0;web_block_t *b=append(p,"",0,s);
    if(b){b->box_kind=2;p->page->blocks[opening].box_end=p->page->count-1;}
    else p->page->blocks[opening].box_kind=0;
}
static void render_html(parser_t *p,lxb_html_document_t *doc,web_style_t normal) {
    size_t len=0;
    const lxb_char_t *title=lxb_html_document_title(doc,&len);
    if(title && len) p->page->title=strndup((const char *)title,len>255?255:len);
    if(!web_cascade_init(&p->cascade)) {
        p->cascade.csp=p->csp;p->cascade.base=p->base;
        if(p->page->document && p->page->document->viewport>0)p->cascade.viewport=p->page->document->viewport;
        if(p->page->document&&p->page->document->viewport_height>0)p->cascade.viewport_height=p->page->document->viewport_height;
        if(p->page->document){web_document_t *d=p->page->document;p->cascade.hover=d->hover;p->cascade.active=d->active;p->cascade.focus=d->focus;p->cascade.keyboard_focus=d->keyboard_focus;}
        sheets(p,lxb_dom_interface_node(doc)->first_child,0);
        if(p->page->document)p->page->document->state_rules=p->cascade.state_rules;
    }
    p->page->viewport_height=p->cascade.viewport_height?p->cascade.viewport_height:768;
    lxb_html_body_element_t *body=lxb_html_document_body_element(doc);
    if(body) {
        lxb_dom_node_t *node=lxb_dom_interface_node(body);
        if(node->parent && node->parent->type==LXB_DOM_NODE_TYPE_ELEMENT){
            normal.event_node=node->parent;
            web_cascade_apply(&p->cascade,node->parent,&normal);
        }
        if(normal.background!=WEB_TRANSPARENT)p->page->background=normal.background;
        if(normal.display!=WEB_DISPLAY_NONE){
            if(normal.display==WEB_DISPLAY_DEFAULT)normal.display=WEB_DISPLAY_BLOCK;
            size_t html_box=root_open(p,&normal);web_style_t body_style=normal;
            body_style.parent_display=normal.display;body_style.display=WEB_DISPLAY_DEFAULT;body_style.box=(web_box_style_t){0};
            body_style.bg_url[0]=0;body_style.animation_name[0]=0;body_style.background=WEB_TRANSPARENT;body_style.background_alpha_set=0;
            body_style.event_node=node;
            web_cascade_apply(&p->cascade,node,&body_style);
            if(body_style.background!=WEB_TRANSPARENT&&(!body_style.background_alpha_set||body_style.background_alpha==255))p->page->background=body_style.background;
            if(body_style.display!=WEB_DISPLAY_NONE){
                if(body_style.display==WEB_DISPLAY_DEFAULT)body_style.display=WEB_DISPLAY_BLOCK;
                size_t body_box=root_open(p,&body_style);if(body_box!=SIZE_MAX){body_style.background=WEB_TRANSPARENT;body_style.background_alpha_set=0;}walk(p,node->first_child,body_style,0);root_close(p,body_box,body_style);
            }
            root_close(p,html_box,normal);
        }
    }
    flush(p); web_cascade_free(&p->cascade);
}
/* Geometry uses the actual GUI layout during tick; during script evaluation
 * before paint, build a bounded offline layout with the same CSS engine. */
void web_document_geometry_clear(web_script_t *s) {
    web_layout_free(&s->geometry_fallback_layout);
    s->geometry_fallback_page.document=NULL;
    web_page_free(&s->geometry_fallback_page);
    s->geometry_fallback_valid=0;
}
static int geometry_measure(const char *text,int scale,void *ctx) {
    (void)ctx;int n=0;
    for(const unsigned char *p=(const unsigned char *)text;*p;p++)if((*p&0xc0)!=0x80)n++;
    return n*8*scale;
}
static int geometry_measure_styled(const char *text,const web_block_t *b,int zoom,void *ctx) {
    (void)ctx;int n=0,spaces=0;
    for(const unsigned char *p=(const unsigned char *)text;*p;p++){if((*p&0xc0)!=0x80)n++;if(*p==' ')spaces++;}
    int px=b->font_px?b->font_px:12*b->scale;
    int w=(n*px*2/3+n*b->letter_spacing+spaces*b->word_spacing)*zoom;
    return w>0?w:0;
}
static int geometry_fallback(web_script_t *s) {
    web_document_t *d=s->document;
    if(s->geometry_fallback_valid&&s->geometry_fallback_mutations==s->render_revision)return 0;
    /* One synchronous layout at most per host turn. Repeated write/read
     * pairs use that snapshot until the next rendered frame. */
    if(s->geometry_fallback_valid&&s->geometry_turn_reflows)return 0;
    if(!d||web_script_budget_expired(s))return -1;
    web_document_geometry_clear(s);
    s->geometry_turn_reflows++;s->geometry_reflows++;
    web_page_t *page=&s->geometry_fallback_page;
    page->document=d;page->background=0xffffff;
    parser_t *p=calloc(1,sizeof(*p));
    if(!p){page->document=NULL;return -1;}
    web_style_t normal={.color=0x20242b,.background=WEB_TRANSPARENT,.scale=1,.font_px=16};
    *p=(parser_t){.page=page,.base=d->base,.session=s->session,.style=normal,.cache_only=1,.csp=&d->csp};
    render_html(p,d->dom,normal);
    int failed=p->failed;free(p);
    if(!failed)failed=web_layout_styled(page,s->viewport,1,geometry_measure,geometry_measure_styled,NULL,&s->geometry_fallback_layout);
    page->document=NULL;
    if(failed){web_document_geometry_clear(s);return -1;}
    s->geometry_fallback_valid=1;s->geometry_fallback_mutations=s->render_revision;return 0;
}
static int geometry_contains(lxb_dom_node_t *parent,lxb_dom_node_t *child) {
    for(unsigned i=0;child&&i<65;i++,child=child->parent)if(child==parent)return 1;
    return 0;
}
static void geometry_union(double r[4],int *seen,const double b[4]) {
    if(!*seen){memcpy(r,b,4*sizeof(double));*seen=1;return;}
    double right=r[0]+r[2],bottom=r[1]+r[3];
    if(b[0]+b[2]>right)right=b[0]+b[2];
    if(b[1]+b[3]>bottom)bottom=b[1]+b[3];
    if(b[0]<r[0])r[0]=b[0];if(b[1]<r[1])r[1]=b[1];
    r[2]=right-r[0];r[3]=bottom-r[1];
}
static void geometry_transform(const web_layout_t *layout,size_t parent,int scroll,double r[4]) {
    double x[4]={r[0],r[0]+r[2],r[0],r[0]+r[2]},y[4]={r[1],r[1],r[1]+r[3],r[1]+r[3]};
    for(unsigned depth=0;parent&&parent<=layout->box_count&&depth<128;depth++){
        const web_box_rect_t *b=&layout->boxes[parent-1];parent=b->stack_parent;
        if(!b->affine_set)continue;
        double ox=b->x+b->w*b->origin_x/100.0,oy=web_viewport_y(b->y,b->position,b->pin_top,b->pin_origin,scroll)+b->h*b->origin_y/100.0;
        const double *a=b->affine;
        for(unsigned i=0;i<4;i++){double xx=x[i]-ox,yy=y[i]-oy;x[i]=ox+a[0]*xx+a[2]*yy+a[4];y[i]=oy+a[1]*xx+a[3]*yy+a[5];}
    }
    double l=x[0],t=y[0],right=x[0],bottom=y[0];
    for(unsigned i=1;i<4;i++){if(x[i]<l)l=x[i];if(x[i]>right)right=x[i];if(y[i]<t)t=y[i];if(y[i]>bottom)bottom=y[i];}
    r[0]=l;r[1]=t;r[2]=right-l;r[3]=bottom-t;
}
static void geometry_add(const web_layout_t *layout,int scroll,int zoom,int x,int y,int w,int h,
                         size_t clip,size_t stack,double rect[4],int *seen,double clipped[4],int *clip_seen) {
    if(w<0||h<0)return;
    double b[4]={x,y,w,h};geometry_transform(layout,stack,scroll,b);
    for(unsigned i=0;i<4;i++)b[i]/=zoom;
    geometry_union(rect,seen,b);
    int cr[4]={x,y,w,h};web_layout_clip(layout,clip,scroll,cr);
    if(cr[2]>0&&cr[3]>0){double a[4]={cr[0],cr[1],cr[2],cr[3]};geometry_transform(layout,stack,scroll,a);for(unsigned i=0;i<4;i++)a[i]/=zoom;geometry_union(clipped,clip_seen,a);}
}
int web_document_geometry(web_script_t *s,lxb_dom_node_t *node,double rect[4],double clipped[4],int *present) {
    memset(rect,0,4*sizeof(double));memset(clipped,0,4*sizeof(double));*present=0;
    if(!s||!s->document||!node||!geometry_contains(lxb_dom_interface_node(s->dom),node))return 0;
    if(web_script_budget_expired(s))return -1;
    const web_page_t *page=s->geometry_page;const web_layout_t *layout=s->geometry_layout;
    int scroll=s->document->page_scroll,zoom=s->document->page_zoom>0?s->document->page_zoom:1;
    /* The GUI supplies a stable painted snapshot. Never trigger a
     * complete synchronous CSS cascade from a geometry query in a GUI turn. */
    if(!page||!layout){
        if(geometry_fallback(s))return -1;
        page=&s->geometry_fallback_page;layout=&s->geometry_fallback_layout;scroll/=zoom;zoom=1;
    }
    int seen=0,clip_seen=0;
    /* Prefer the element's own border box to overflowing descendants. */
    for(size_t i=0;i<layout->box_count;i++){
        const web_box_rect_t *b=&layout->boxes[i];
        if(b->block>=page->count||page->blocks[b->block].event_node!=node)continue;
        geometry_add(layout,scroll,zoom,b->x,web_viewport_y(b->y,b->position,b->pin_top,b->pin_origin,scroll),b->w,b->h,b->clip_parent,i+1,rect,&seen,clipped,&clip_seen);
    }
    if(!seen){
        /* Inline and unboxed elements are represented by rendered fragments. */
        for(size_t i=0;i<layout->count;i++){
            const web_line_t *b=&layout->lines[i];
            if(b->block>=page->count||!geometry_contains(node,page->blocks[b->block].event_node))continue;
            geometry_add(layout,scroll,zoom,b->x,web_viewport_y(b->y,b->position,b->pin_top,b->pin_origin,scroll),b->w,b->h,b->clip_parent,b->stack_parent,rect,&seen,clipped,&clip_seen);
        }
        for(size_t i=0;i<layout->box_count;i++){
            const web_box_rect_t *b=&layout->boxes[i];
            if(b->block>=page->count||!geometry_contains(node,page->blocks[b->block].event_node))continue;
            geometry_add(layout,scroll,zoom,b->x,web_viewport_y(b->y,b->position,b->pin_top,b->pin_origin,scroll),b->w,b->h,b->clip_parent,i+1,rect,&seen,clipped,&clip_seen);
        }
    }
    *present=seen?(clip_seen?2:1):0;return 0;
}
static const web_box_rect_t *node_box(const web_layout_t *l,const lxb_dom_node_t *n){
    for(size_t i=0;i<l->box_count;i++)if(l->boxes[i].node==n)return &l->boxes[i];
    return NULL;
}
static int nonnegative(int v){return v>0?v:0;}
static int viewport_element(const web_document_t *d,const lxb_dom_node_t *n){
    return n && (d->dom->dom_document.compat_mode==LXB_DOM_DOCUMENT_CMODE_QUIRKS?
        n==lxb_dom_interface_node(lxb_html_document_body_element(d->dom)):
        n==lxb_dom_interface_node(d->dom->dom_document.element));
}
/* Untransformed layout sizes, distinct from the transformed client rect.
 * All results are CSS pixels. Inline elements use their fragment union. */
int web_document_box_metrics(web_script_t *s,lxb_dom_node_t *n,double v[12],lxb_dom_node_t **parent){
    memset(v,0,12*sizeof(*v));*parent=NULL;
    if(!s||!s->document||!n||!geometry_contains(lxb_dom_interface_node(s->dom),n))return 0;
    if(web_script_budget_expired(s))return -1;
    web_document_t *d=s->document;
    const web_layout_t *l=s->geometry_layout;const web_page_t *p=s->geometry_page;
    int zoom=d->page_zoom>0?d->page_zoom:1;
    if(!l||!p){if(geometry_fallback(s))return -1;l=&s->geometry_fallback_layout;p=&s->geometry_fallback_page;zoom=1;}
    const web_box_rect_t *b=node_box(l,n);
    double rect[4]={0};int seen=0;
    if(b){rect[0]=b->x;rect[1]=b->y;rect[2]=b->w;rect[3]=b->h;seen=1;}
    else for(size_t i=0;i<l->count;i++){
        if((i&63u)==0&&web_script_budget_expired(s))return -1;
        const web_line_t *f=&l->lines[i];
        if(f->block>=p->count||!geometry_contains(n,p->blocks[f->block].event_node))continue;
        double r[4]={f->x,f->y,f->w,f->h};geometry_union(rect,&seen,r);
    }
    if(!seen&&!viewport_element(d,n))return 0;
    v[0]=rect[0]/zoom;v[1]=rect[1]/zoom;v[2]=rect[2]/zoom;v[3]=rect[3]/zoom;
    if(n->local_name!=LXB_TAG_BODY&&n->local_name!=LXB_TAG_HTML&&(!b||b->position!=WEB_POSITION_FIXED)){
        for(lxb_dom_node_t *a=n->parent;a&&a->type==LXB_DOM_NODE_TYPE_ELEMENT;a=a->parent){
            const web_box_rect_t *ab=node_box(l,a);
            if(a->local_name==LXB_TAG_BODY||(ab&&ab->position!=WEB_POSITION_STATIC)){
                *parent=a;
                if(ab){v[0]-=(ab->x+ab->border_sides[3]-ab->scroll_x)/(double)zoom;
                       v[1]-=(ab->y+ab->border_sides[0]-ab->scroll_y)/(double)zoom;}
                break;
            }
        }
    }
    if(b){
        v[4]=b->border_sides[3]/(double)zoom;v[5]=b->border_sides[0]/(double)zoom;
        v[6]=nonnegative(b->w-b->border_sides[1]-b->border_sides[3])/(double)zoom;
        v[7]=nonnegative(b->h-b->border_sides[0]-b->border_sides[2])/(double)zoom;
        v[8]=b->scroll_x/(double)zoom;v[9]=b->scroll_y/(double)zoom;
        v[10]=v[6]+b->scroll_max_x/(double)zoom;v[11]=v[7]+b->scroll_max_y/(double)zoom;
    }else if(seen){
        /* Replaced controls and images have a client box even without a wrapper. */
        for(size_t i=0;i<p->count;i++)if(p->blocks[i].event_node==n&&(p->blocks[i].control||p->blocks[i].pixels.rgba||p->blocks[i].src)){
            const web_box_style_t *style=&p->blocks[i].box;
            int edge[4];for(unsigned k=0;k<4;k++)edge[k]=(style->border_mask&(1u<<k))?style->border_sides[k]:style->border;
            v[4]=edge[3];v[5]=edge[0];
            v[6]=v[2]>edge[1]+edge[3]?v[2]-edge[1]-edge[3]:0;
            v[7]=v[3]>edge[0]+edge[2]?v[3]-edge[0]-edge[2]:0;
            break;
        }
        /* The reader omits paint boxes for ordinary flow blocks without
         * decorations. Their client width is still the containing width. */
        if(!v[6]&&(block(n->local_name)||n->local_name==LXB_TAG_BODY||n->local_name==LXB_TAG_HTML)&&n->local_name!=LXB_TAG_BR){
            web_style_t style={0};
            if(!web_document_computed_script(s,n,&style)&&style.display==WEB_DISPLAY_BLOCK){
                double width=d->viewport;
                for(lxb_dom_node_t *a=n->parent;a;a=a->parent){
                    const web_box_rect_t *ab=node_box(l,a);
                    if(ab){
                        width=nonnegative(ab->w-ab->border_sides[1]-ab->border_sides[3])/(double)zoom;
                        if(ab->block<p->count)width-=p->blocks[ab->block].box.padding[1]+p->blocks[ab->block].box.padding[3];
                        break;
                    }
                }
                if(width>0)v[2]=v[6]=width;
                v[7]=v[3];
            }
        }
        v[10]=v[6];v[11]=v[7];
    }
    if(viewport_element(d,n)){
        v[6]=d->viewport;v[7]=d->viewport_height;v[8]=0;v[9]=d->page_scroll/(double)d->page_zoom;
        v[10]=v[6];v[11]=l->height/(double)zoom;
        if(v[11]<v[7])v[11]=v[7];
    }
    return 0;
}
int web_page_apply_scroll(web_page_t *p,web_layout_t *l,int *page_scroll,int zoom,int height){
    if(!p||!p->document||!l||!page_scroll)return 0;
    web_document_t *d=p->document;int changed=0;
    if(zoom<1)zoom=1;
    for(unsigned i=0;i<d->scroll_request_count;i++){
        lxb_dom_node_t *n=d->scroll_requests[i].node;
        int axis=d->scroll_requests[i].axis;
        int64_t want=(int64_t)d->scroll_requests[i].value*zoom;
        int target=want>INT_MAX?INT_MAX:(int)want;
        if(!n||viewport_element(d,n)){
            if(!axis)continue; /* reader currently scrolls the top-level page vertically */
            int max=nonnegative(l->height-height);
            int next=target<max?target:max;
            if(next!=*page_scroll){*page_scroll=next;changed=1;}
        }else for(size_t j=0;j<l->box_count;j++){
            web_box_rect_t *b=&l->boxes[j];if(b->node!=n)continue;
            changed|=web_layout_scroll_box(l,j,target-(axis?b->scroll_y:b->scroll_x),!axis);
            break;
        }
    }
    d->scroll_request_count=0;d->page_scroll=*page_scroll;d->page_zoom=zoom;
    return changed;
}
static int parse(const web_response_t *r,web_resource_loader_t load,void *ctx,web_session_t *session,const int *cancel,int scripted,int viewport,int defer_images,web_page_t *out,const web_window_metrics_t *window) {
    if(!out) return -1;
    memset(out,0,sizeof(*out)); out->background=0xffffff;
    if(!r || !r->body || r->size>WEB_BODY_MAX) return -1;
    web_style_t normal={.color=0x20242b,.background=WEB_TRANSPARENT,.scale=1,.font_px=16};
    parser_t p={.page=out,.base=r->url,.load=load,.ctx=ctx,.session=session,.cancel=cancel,.style=normal,.defer_images=defer_images};
    if(r->mime && !strncasecmp(r->mime,"image/",6)) {
        if(decode_image(r->body,r->size,r->mime,WEB_IMAGE_PIXELS,&out->image)) return -1;
    } else if(mime(r->mime,"text/plain")) {
        size_t pos=0;
        while(pos<r->size && !p.failed && !out->truncated) {
            size_t end=pos;
            while(end<r->size && r->body[end]!='\n') end++;
            text(&p,r->body+pos,end-pos,normal); linebreak(&p,1);
            pos=end<r->size?end+1:end;
        }
    } else if(mime(r->mime,"text/html") || mime(r->mime,"application/xhtml+xml")) {
        lxb_html_document_t *doc=lxb_html_document_create();
        if(!doc) return -1;
        if(lxb_html_document_parse(doc,(const lxb_char_t *)r->body,r->size)!=LXB_STATUS_OK) {
            lxb_html_document_destroy(doc); return -1;
        }
        web_document_t *d=calloc(1,sizeof(*d));
        if(!d) { lxb_html_document_destroy(doc); return -1; }
        d->dom=doc; d->viewport=viewport; d->page_zoom=1;
        if(window)d->window=*window;
        d->viewport_height=window&&window->inner_height>0?window->inner_height:768;
        d->base=r->url?strdup(r->url):NULL;
        if(r->url && !d->base) { document_free(d); return -1; }
        out->document=d;
        d->csp.state=r->has_csp;
        if(r->has_csp==1){
            memcpy(d->csp.text,r->csp,sizeof(d->csp.text));
            if(!memchr(d->csp.text,0,sizeof(d->csp.text))||!d->csp.text[0])d->csp.state=2;
        }
        unsigned meta_visited=0;
        collect_meta(lxb_dom_interface_node(doc)->first_child,0,&meta_visited,&d->csp);
        p.csp=&d->csp;
        discovery_t found={.csp=!web_csp_runtime_allowed(&d->csp),.scripted=scripted,.viewport=viewport>0?viewport:1024};
        discover(&p,lxb_dom_interface_node(doc)->first_child,0,&found);
        int csp=found.csp;unsigned visited=found.visited;
        if(session){web_session_begin_document(session,r->url,visited<16384 && d->csp.state!=2 && !web_csp_has_directive(&d->csp,"sandbox"));web_session_set_csp(session,&d->csp);}
        prefetch_discovered(&p,&found);
        if(scripted && (csp || visited>=16384))d->script_blocked=csp?1:2;
        if(scripted && !csp && visited<16384 && !(cancel && __atomic_load_n(cancel,__ATOMIC_ACQUIRE))) {
            d->script=web_script_create(doc,d->base,&d->csp);
            if(d->script) {
                d->script->document=d;
                d->script->viewport=viewport>0?viewport:1024;
                d->script->session=session;
                /* Keep navigation cancellation valid for initial lifecycle events
                 * and nested dynamic scripts, then detach the worker's pointer. */
                d->script->cancel=cancel;
                out->script_errors=web_script_run_document(d->script,d->base,session,cancel);
                if(!(cancel&&__atomic_load_n(cancel,__ATOMIC_ACQUIRE)))
                    web_script_dispatch(d->script,lxb_dom_interface_node(doc),"load");
                d->script->cancel=NULL;
                out->script_errors+=d->script->callback_errors;
                d->rendered_mutations=d->script->render_revision;
            }
            else {out->script_errors=1;d->script_blocked=3;}
        }
        render_html(&p,doc,normal);
    } else return -1;
    flush(&p);
    if(!out->title) out->title=strdup(r->url?r->url:"Document");
    if(p.failed || !out->title) { web_page_free(out); return -1; }
    return 0;
}
int web_parse_resources(const web_response_t *r,web_resource_loader_t load,void *ctx,web_page_t *out) {
    return parse(r,load,ctx,NULL,NULL,0,1024,0,out,NULL);
}
int web_parse_session(const web_response_t *r,web_session_t *s,const int *cancel,web_page_t *out) {
    return parse(r,NULL,NULL,s,cancel,0,1024,0,out,NULL);
}
int web_parse(const web_response_t *r,web_page_t *out) {
    return parse(r,NULL,NULL,NULL,NULL,0,1024,0,out,NULL);
}

int web_parse_scripted(const web_response_t *r,web_session_t *s,const int *cancel,web_page_t *out) {
    return parse(r,NULL,NULL,s,cancel,1,1024,0,out,NULL);
}
int web_parse_viewport(const web_response_t *r,web_session_t *s,const int *cancel,int scripted,int width,web_page_t *out) {
    return parse(r,NULL,NULL,s,cancel,scripted,width>0 && width<=32768?width:1024,0,out,NULL);
}
int web_parse_viewport_progressive(const web_response_t *r,web_session_t *s,const int *cancel,int scripted,int width,web_page_t *out) {
    return parse(r,NULL,NULL,s,cancel,scripted,width>0 && width<=32768?width:1024,1,out,NULL);
}
int web_parse_window(const web_response_t *r,web_session_t *s,const int *cancel,int scripted,const web_window_metrics_t *m,int progressive,web_page_t *out) {
    int w=m&&m->inner_width>0&&m->inner_width<=32768?m->inner_width:1024;
    return parse(r,NULL,NULL,s,cancel,scripted,w,!!progressive,out,m);
}
void web_page_window_metrics(web_page_t *page,const web_window_metrics_t *m,int scroll,int zoom){
    if(!page||!page->document)return;
    web_document_t *d=page->document;
    if(m)d->window=*m;
    d->page_scroll=scroll;d->page_zoom=zoom>0?zoom:1;
}
static int redraw(web_page_t *page,web_session_t *session,const int *cancel,int cached) {
    web_document_t *d=page->document;
    /* Keep interaction state across DOM updates; clearing hover/focus
     * causes a second complete cascade on the very next GUI iteration. */
    if(d->script&&d->rendered_mutations!=d->script->render_revision){
        if(!geometry_contains(lxb_dom_interface_node(d->dom),d->hover))d->hover=NULL;
        if(!geometry_contains(lxb_dom_interface_node(d->dom),d->active))d->active=NULL;
        if(!geometry_contains(lxb_dom_interface_node(d->dom),d->focus))d->focus=NULL;
    }
    web_page_t replacement={.background=0xffffff,.script_errors=page->script_errors,.document=d};
    web_style_t normal={.color=0x20242b,.background=WEB_TRANSPARENT,.scale=1,.font_px=16};
    parser_t p={.page=&replacement,.base=d->base,.session=session,.cancel=cancel,.style=normal,.cache_only=cached,.csp=&d->csp};
    render_html(&p,d->dom,normal);
    if(!replacement.title) replacement.title=strdup(d->base?d->base:"Document");
    if(p.failed || !replacement.title) { replacement.document=NULL; web_page_free(&replacement); return -1; }
    page->document=NULL; web_page_free(page);
    *page=replacement;
    if(d->script){
        d->rendered_mutations=d->script->render_revision;
        web_document_geometry_clear(d->script);
    }
    return 0;
}
int web_page_interaction(web_page_t *page,web_session_t *session,size_t hover,size_t active,size_t focus,int keyboard){
    if(!page||!page->document||!page->document->state_rules)return 0;
    web_document_t *d=page->document;
    lxb_dom_node_t *h=hover<page->count?page->blocks[hover].event_node:NULL;
    lxb_dom_node_t *a=active<page->count?page->blocks[active].event_node:NULL;
    lxb_dom_node_t *f=focus<page->count?page->blocks[focus].event_node:NULL;
    if(d->hover==h&&d->active==a&&d->focus==f&&d->keyboard_focus==keyboard)return 0;
    d->hover=h;d->active=a;d->focus=f;d->keyboard_focus=keyboard;
    return redraw(page,session,NULL,1)?-1:1;
}
int web_page_refresh_cached(web_page_t *page,web_session_t *session) {
    if(!page || !page->document)return 0;
    return redraw(page,session,NULL,1)?-1:1;
}
int web_page_viewport_size(web_page_t *page,web_session_t *session,int width,int height) {
    if(!page || !page->document || width<1 || width>32768)return 0;
    web_document_t *d=page->document;
    if(height<1||height>32768)height=d->viewport_height?d->viewport_height:768;
    if(d->viewport==width&&d->viewport_height==height)return 0;
    int previous=d->viewport,old_height=d->viewport_height; d->viewport=width;d->viewport_height=height;
    if(d->script)web_document_geometry_clear(d->script);
    if(redraw(page,session,NULL,1)){d->viewport=previous;d->viewport_height=old_height;return -1;}
    if(d->script){d->script->viewport=width;d->script->wake_at=0;web_document_computed_clear(d->script);}
    return 1;
}
int web_page_viewport(web_page_t *page,web_session_t *session,int width){return web_page_viewport_size(page,session,width,page?page->viewport_height:0);}
int web_page_eval(web_page_t *page,const char *source,size_t length,web_session_t *session,const int *cancel) {
    if(!web_page_has_script(page) || !web_csp_allow(&page->document->csp,CSP_EVAL,page->document->base,NULL,NULL,0,NULL,0)) return -1;
    int rc=web_script_eval(page->document->script,source,length,cancel);
    page->script_errors+=rc!=0;
    return redraw(page,session,cancel,0)?-1:rc;
}
int web_page_has_script(const web_page_t *page) { return page && page->document && page->document->script && !page->document->script->suspended; }
int web_page_script_wait(const web_page_t *page){
    return web_page_has_script(page)?web_script_wait(page->document->script):-1;
}
const char *web_page_script_diagnostic(const web_page_t *page) {
    if(!page || !page->document)return NULL;
    const web_document_t *d=page->document;
    if(d->script_blocked==1)return "JS blocked: invalid or unsupported restrictive CSP";
    if(d->script_blocked==2)return "JS blocked: document budget";
    if(d->script_blocked==3)return "JS runtime initialization failed";
    if(d->script && d->script->last_error[0])return d->script->last_error;
    return NULL;
}
int web_page_tick(web_page_t *page,web_session_t *session) {
    if(!page||!page->document||!page->document->script)return 0;
    web_document_t *d=page->document;
    unsigned previous=d->script->callback_errors;
    if(web_script_pump(d->script)) page->script_errors++;
    page->script_errors+=d->script->callback_errors-previous;
    if(d->rendered_mutations==d->script->render_revision) return 0;
    return redraw(page,session,NULL,1)?-1:1;
}
int web_page_tick_layout(web_page_t *page,web_session_t *session,const web_layout_t *layout,int scroll,int zoom) {
    if(!page||!page->document||!page->document->script)return 0;
    web_script_t *s=page->document->script;
    s->geometry_page=layout?page:NULL;s->geometry_layout=layout;
    s->geometry_scroll=scroll;s->geometry_zoom=zoom;
    web_page_window_metrics(page,NULL,scroll,zoom);
    int rc=web_page_tick(page,session);
    s->geometry_page=NULL;s->geometry_layout=NULL;
    return rc;
}
int web_page_click(web_page_t *page,size_t block) {
    if(!web_page_has_script(page) || block>=page->count || !page->blocks[block].event_node) return 0;
    return web_script_dispatch(page->document->script,page->blocks[block].event_node,"click");
}
