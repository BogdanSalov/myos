#include <web.h>
#include <lexbor/html/html.h>
#include <lexbor/css/css.h>
#include <lexbor/dom/interfaces/character_data.h>
#include <lexbor/dom/interfaces/element.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>

void web_page_free(web_page_t *p) {
    if(!p) return;
    for(size_t i = 0; i < p->count; i++) { free(p->blocks[i].text); free(p->blocks[i].href); }
    free(p->blocks); free(p->title); gd_rgba_free(&p->image); memset(p, 0, sizeof(*p));
}

typedef struct { uint32_t color; int scale; const char *href; } style_t;
typedef struct { web_page_t *p; const char *base; char text[4096]; size_t n; style_t style; int failed; unsigned css_count; } parser_t;
static int equal(style_t a, style_t b) {
    return a.color == b.color && a.scale == b.scale &&
        ((!a.href && !b.href) || (a.href && b.href && !strcmp(a.href, b.href)));
}
static void flush(parser_t *p) {
    if(!p->n || p->failed) return;
    while(p->n && p->text[p->n-1] == ' ') p->n--;
    if(!p->n) return;
    if(p->p->count == WEB_BLOCK_MAX || p->n > WEB_TEXT_MAX - p->p->text_size) {
        p->p->truncated = 1; p->n = 0; return;
    }
    if(p->p->count == p->p->capacity) {
        size_t cap = p->p->capacity ? p->p->capacity * 2 : 32;
        web_block_t *b = realloc(p->p->blocks, cap * sizeof(*b));
        if(!b) { p->failed = 1; return; }
        p->p->blocks = b; p->p->capacity = cap;
    }
    p->text[p->n] = 0;
    web_block_t b = {strdup(p->text), p->style.href ? strdup(p->style.href) : NULL,
                     p->style.color, p->style.scale};
    if(!b.text || (p->style.href && !b.href)) {
        free(b.text); free(b.href); p->failed = 1; return;
    }
    p->p->blocks[p->p->count++] = b;
    p->p->text_size += p->n; p->n = 0;
}
static void text(parser_t *p, const char *s, size_t n, style_t style) {
    if(p->failed || p->p->truncated) return;
    if(!equal(p->style, style)) { flush(p); p->style = style; }
    for(size_t i = 0; i < n && !p->failed && !p->p->truncated; ) {
        unsigned char c = (unsigned char)s[i];
        if(c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == ' ') {
            i++;
            if(p->n && p->text[p->n-1] != ' ' && p->n < sizeof(p->text)-1) p->text[p->n++] = ' ';
            continue;
        }
        if(c < 32 || c == 127) { i++; continue; }
        size_t k = 1;
        while(i+k < n && k < 4 && ((unsigned char)s[i+k] & 0xc0) == 0x80) k++;
        if(p->n + k >= sizeof(p->text)) flush(p);
        if(p->failed || p->p->truncated) break;
        memcpy(p->text+p->n, s+i, k); p->n += k; i += k;
    }
}
static int block(uintptr_t t) {
    switch(t) {
    case LXB_TAG_P: case LXB_TAG_DIV: case LXB_TAG_SECTION: case LXB_TAG_ARTICLE:
    case LXB_TAG_H1: case LXB_TAG_H2: case LXB_TAG_H3: case LXB_TAG_H4:
    case LXB_TAG_H5: case LXB_TAG_H6: case LXB_TAG_LI: case LXB_TAG_UL:
    case LXB_TAG_OL: case LXB_TAG_BR: case LXB_TAG_HR: case LXB_TAG_PRE:
    case LXB_TAG_TR: case LXB_TAG_TD: case LXB_TAG_TH: case LXB_TAG_BLOCKQUOTE:
    case LXB_TAG_HEADER: case LXB_TAG_FOOTER: case LXB_TAG_NAV: case LXB_TAG_MAIN:
        return 1;
    default: return 0;
    }
}
static const char *attribute(lxb_dom_node_t *n, const char *name, size_t *len) {
    return (const char *)lxb_dom_element_get_attribute(lxb_dom_interface_element(n),
                    (const lxb_char_t *)name, strlen(name), len);
}
/* Interpret a deliberately small subset of inline CSS through Lexbor.
 * Limit work on untrusted documents; external stylesheets are not loaded. */
static int inline_style(parser_t *p, lxb_dom_node_t *node, style_t *style) {
    size_t len=0;
    const char *raw=attribute(node,"style",&len);
    if(!raw || !len || len>2048 || p->css_count>=512) return 0;
    p->css_count++;
    lxb_css_parser_t *parser=lxb_css_parser_create();
    lxb_css_memory_t *memory=lxb_css_memory_create();
    int hidden=0, display_important=0, color_important=0;
    if(!parser || !memory || lxb_css_memory_init(memory,128)!=LXB_STATUS_OK ||
       lxb_css_parser_init(parser,NULL)!=LXB_STATUS_OK) goto done;
    parser->memory=memory;
    lxb_css_rule_declaration_list_t *list=lxb_css_declaration_list_parse(parser,(const lxb_char_t *)raw,len);
    if(!list) goto done;
    for(lxb_css_rule_t *r=list->first;r;r=r->next) {
        if(r->type!=LXB_CSS_RULE_DECLARATION) continue;
        lxb_css_rule_declaration_t *d=lxb_css_rule_declaration(r);
        if(d->type==LXB_CSS_PROPERTY_DISPLAY && d->u.display && (!display_important || d->important)) {
            hidden=d->u.display->a==LXB_CSS_DISPLAY_NONE;
            display_important=d->important;
        } else if(d->type==LXB_CSS_PROPERTY_COLOR && d->u.color && (!color_important || d->important)) {
            lxb_css_value_color_t *c=d->u.color;
            uint32_t rgb;
            switch(c->type) {
            case LXB_CSS_COLOR_HEX:
                if(c->u.hex.type!=LXB_CSS_PROPERTY_COLOR_HEX_TYPE_3 &&
                   c->u.hex.type!=LXB_CSS_PROPERTY_COLOR_HEX_TYPE_6) continue;
                rgb=((uint32_t)c->u.hex.rgba.r<<16)|((uint32_t)c->u.hex.rgba.g<<8)|c->u.hex.rgba.b;
                break;
            case LXB_CSS_COLOR_BLACK: rgb=0x000000; break;
            case LXB_CSS_COLOR_WHITE: rgb=0xffffff; break;
            case LXB_CSS_COLOR_RED: rgb=0xff0000; break;
            case LXB_CSS_COLOR_BLUE: rgb=0x0000ff; break;
            case LXB_CSS_COLOR_GREEN: rgb=0x008000; break;
            default: continue;
            }
            style->color=rgb; color_important=d->important;
        }
    }
done:
    if(parser) lxb_css_parser_destroy(parser,true);
    if(memory) lxb_css_memory_destroy(memory,true);
    return hidden;
}
/* Initial reader-style subset: inherit foreground and heading scale. A full
 * selector/cascade/layout implementation is deliberately not emulated here. */
static void walk(parser_t *p, lxb_dom_node_t *n, style_t style, unsigned depth) {
    if(depth > 64) { p->p->truncated = 1; return; }
    for(; n && !p->failed && !p->p->truncated; n = n->next) {
        if(n->type == LXB_DOM_NODE_TYPE_TEXT) {
            lxb_dom_character_data_t *d = (lxb_dom_character_data_t *)n;
            text(p, (const char *)d->data.data, d->data.length, style);
            continue;
        }
        if(n->type != LXB_DOM_NODE_TYPE_ELEMENT) continue;
        uintptr_t tag = n->local_name;
        if(tag == LXB_TAG_SCRIPT || tag == LXB_TAG_STYLE || tag == LXB_TAG_TEMPLATE ||
           tag == LXB_TAG_IFRAME || tag == LXB_TAG_OBJECT || tag == LXB_TAG_HEAD) continue;
        size_t len = 0;
        if(lxb_dom_element_has_attribute(lxb_dom_interface_element(n),(const lxb_char_t *)"hidden",6)) continue;
        style_t inner = style;
        if(inline_style(p,n,&inner)) continue;
        char *href = NULL;
        int boundary = block(tag) || tag == LXB_TAG_A || tag == LXB_TAG_IMG;
        if(boundary) flush(p);
        if(tag == LXB_TAG_H1 || tag == LXB_TAG_H2) inner.scale = 2;
        if(tag == LXB_TAG_A) {
            const char *raw = attribute(n, "href", &len);
            if(raw && len && len <= WEB_URL_MAX && !memchr(raw, 0, len)) {
                char *s = strndup(raw, len);
                if(s) { href = web_url(p->base, s); free(s); }
                if(href) { inner.href = href; inner.color = 0x1559a1; }
            }
        }
        if(tag == LXB_TAG_LI) text(p, "- ", 2, inner);
        if(tag == LXB_TAG_IMG) {
            const char *alt = attribute(n, "alt", &len);
            size_t src_len=0;
            const char *src=attribute(n,"src",&src_len);
            if(src && src_len && src_len<=WEB_URL_MAX && !memchr(src,0,src_len)) {
                char *raw=strndup(src,src_len);
                if(raw) { href=web_url(p->base,raw); free(raw); }
                if(href) { inner.href=href; inner.color=0x1559a1; }
            }
            if(alt && len) text(p, alt, len, inner);
            else text(p,"[Image]",7,inner);
        } else if(n->first_child) walk(p, n->first_child, inner, depth+1);
        if(boundary) flush(p);
        /* Never retain a borrowed link past its allocation. */
        if(href) { p->style = style; free(href); }
    }
}

static int is_mime(const char *mime, const char *name) {
    size_t n = strlen(name);
    return mime && !strncasecmp(mime, name, n) &&
           (!mime[n] || mime[n] == ';' || mime[n] == ' ');
}
int web_parse(const web_response_t *r, web_page_t *out) {
    if(!out) return -1;
    memset(out, 0, sizeof(*out));
    if(!r || !r->body || r->size > WEB_BODY_MAX) return -1;
    style_t normal = {0x20242b, 1, NULL};
    parser_t p = {.p=out, .base=r->url, .style=normal};
    if(r->mime && !strncasecmp(r->mime,"image/",6)) {
        if(gd_rgba_decode(r->body,r->size,&out->image)) return -1;
    } else if(is_mime(r->mime, "text/plain")) {
        const char *s = r->body; size_t pos = 0;
        while(pos < r->size && !p.failed && !out->truncated) {
            size_t end = pos;
            while(end < r->size && s[end] != '\n') end++;
            text(&p, s+pos, end-pos, normal); flush(&p);
            pos = end < r->size ? end+1 : end;
        }
    } else if(is_mime(r->mime, "text/html") || is_mime(r->mime, "application/xhtml+xml")) {
        lxb_html_document_t *doc = lxb_html_document_create();
        if(!doc) return -1;
        if(lxb_html_document_parse(doc, (const lxb_char_t *)r->body, r->size) != LXB_STATUS_OK) {
            lxb_html_document_destroy(doc); return -1;
        }
        size_t len = 0;
        const lxb_char_t *title = lxb_html_document_title(doc, &len);
        if(title && len) out->title = strndup((const char *)title, len > 255 ? 255 : len);
        lxb_html_body_element_t *body = lxb_html_document_body_element(doc);
        if(body) walk(&p, lxb_dom_interface_node(body)->first_child, normal, 0);
        flush(&p);
        lxb_html_document_destroy(doc);
    } else return -1;
    flush(&p);
    if(!out->title) out->title = strdup(r->url ? r->url : "Document");
    if(p.failed || !out->title) { web_page_free(out); return -1; }
    return 0;
}
