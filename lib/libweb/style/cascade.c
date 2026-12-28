/* Author stylesheet subset. Lexbor owns parsing and selector matching. */
#include "cascade.h"
#include <lexbor/css/unit/const.h>
#include <string.h>

enum { COLOR, BACKGROUND, SCALE, DISPLAY, PROPERTIES };
typedef struct {
    web_style_t *style;
    uint64_t rank[PROPERTIES];
    const lxb_css_rule_declaration_list_t *declarations;
} match_t;

static int rgb(const lxb_css_value_color_t *c,uint32_t *v) {
    if(!c) return 0;
    switch(c->type) {
    case LXB_CSS_COLOR_HEX:
        if(c->u.hex.type!=LXB_CSS_PROPERTY_COLOR_HEX_TYPE_3 &&
           c->u.hex.type!=LXB_CSS_PROPERTY_COLOR_HEX_TYPE_6) return 0;
        *v=((uint32_t)c->u.hex.rgba.r<<16)|((uint32_t)c->u.hex.rgba.g<<8)|c->u.hex.rgba.b;
        return 1;
    case LXB_CSS_COLOR_TRANSPARENT: *v=WEB_TRANSPARENT; return 1;
    case LXB_CSS_COLOR_BLACK: *v=0x000000; return 1;
    case LXB_CSS_COLOR_WHITE: *v=0xffffff; return 1;
    case LXB_CSS_COLOR_RED: *v=0xff0000; return 1;
    case LXB_CSS_COLOR_BLUE: *v=0x0000ff; return 1;
    case LXB_CSS_COLOR_GREEN: *v=0x008000; return 1;
    case LXB_CSS_COLOR_GRAY: case LXB_CSS_COLOR_GREY: *v=0x808080; return 1;
    default: return 0;
    }
}
/* Source order is preserved by traversal. Equal rank is last declaration wins.
 * Inline style beats any selector of the same importance. */
static void apply(match_t *m,const lxb_css_rule_declaration_list_t *list,uint32_t spec,int inl) {
    if(!list) return;
    for(const lxb_css_rule_t *r=list->first;r;r=r->next) {
        if(r->type!=LXB_CSS_RULE_DECLARATION) continue;
        const lxb_css_rule_declaration_t *d=(const lxb_css_rule_declaration_t *)r;
        uint64_t rank=1+((uint64_t)d->important<<33)+((uint64_t)inl<<32)+(spec&0x07ffffffu);
        unsigned k;
        uint32_t v=0;
        switch(d->type) {
        case LXB_CSS_PROPERTY_COLOR:
            k=COLOR; if(!rgb(d->u.color,&v) || v==WEB_TRANSPARENT) continue; break;
        case LXB_CSS_PROPERTY_BACKGROUND_COLOR:
            k=BACKGROUND; if(!rgb(d->u.background_color,&v)) continue; break;
        case LXB_CSS_PROPERTY_DISPLAY:
            k=DISPLAY;
            if(!d->u.display) continue;
            switch(d->u.display->a) {
            case LXB_CSS_DISPLAY_NONE: v=WEB_DISPLAY_NONE; break;
            case LXB_CSS_DISPLAY_BLOCK: v=WEB_DISPLAY_BLOCK; break;
            case LXB_CSS_DISPLAY_INLINE: v=WEB_DISPLAY_INLINE; break;
            default: continue;
            }
            break;
        case LXB_CSS_PROPERTY_FONT_SIZE: {
            k=SCALE;
            const lxb_css_property_font_size_t *s=d->u.font_size;
            if(!s || s->type!=LXB_CSS_VALUE__LENGTH || s->length.type!=LXB_CSS_VALUE__LENGTH ||
               s->length.u.length.unit!=(lxb_css_unit_t)LXB_CSS_UNIT_PX) continue;
            double px=s->length.u.length.num;
            if(!(px>=1 && px<=96)) continue;
            /* Existing GUI text API measures in 12px scale units. */
            v=px<18?1:px<30?2:3;
            break;
        }
        default: continue;
        }
        if(rank<m->rank[k]) continue;
        m->rank[k]=rank;
        if(k==COLOR) m->style->color=v;
        else if(k==BACKGROUND) m->style->background=v;
        else if(k==SCALE) m->style->scale=(int)v;
        else m->style->display=(int)v;
    }
}
static lxb_status_t matched(lxb_dom_node_t *node,lxb_css_selector_specificity_t spec,void *ctx) {
    (void)node;
    match_t *m=ctx;
    apply(m,m->declarations,spec,0);
    return LXB_STATUS_OK;
}
/* Deliberately restrict expensive selector constructs and nesting. */
static int supported(const lxb_css_selector_list_t *list) {
    unsigned groups=0;
    for(;list;list=list->next) {
        if(++groups>8) return 0;
        unsigned n=0;
        for(const lxb_css_selector_t *s=list->first;s;s=s->next) {
            if(++n>12 || s->type<LXB_CSS_SELECTOR_TYPE_ANY ||
               s->type>LXB_CSS_SELECTOR_TYPE_ATTRIBUTE ||
               s->combinator>LXB_CSS_SELECTOR_COMBINATOR_CHILD) return 0;
        }
        if(!n) return 0;
    }
    return groups!=0;
}
int web_cascade_init(web_cascade_t *c) {
    memset(c,0,sizeof(*c));
    c->selectors=lxb_selectors_create();
    if(!c->selectors || lxb_selectors_init(c->selectors)!=LXB_STATUS_OK) {
        web_cascade_free(c); return -1;
    }
    return 0;
}
void web_cascade_free(web_cascade_t *c) {
    if(c->selectors) lxb_selectors_destroy(c->selectors,true);
    for(unsigned i=0;i<c->sheet_count;i++) lxb_css_stylesheet_destroy(c->sheets[i],true);
    memset(c,0,sizeof(*c));
}
void web_cascade_add(web_cascade_t *c,const char *text,size_t length) {
    if(!c->selectors || !length || length>65536 || c->sheet_count==WEB_SHEET_MAX ||
       c->rule_count==WEB_RULE_MAX) return;
    lxb_css_parser_t *p=lxb_css_parser_create();
    lxb_css_stylesheet_t *sheet=NULL;
    if(!p || lxb_css_parser_init(p,NULL)!=LXB_STATUS_OK) goto done;
    sheet=lxb_css_stylesheet_create(NULL);
    if(!sheet || lxb_css_stylesheet_parse(sheet,p,(const lxb_char_t *)text,length)!=LXB_STATUS_OK) goto done;
    if(!sheet->root || sheet->root->type!=LXB_CSS_RULE_LIST) goto done;
    c->sheets[c->sheet_count++]=sheet;
    lxb_css_rule_list_t *list=(lxb_css_rule_list_t *)sheet->root;
    sheet=NULL;
    for(lxb_css_rule_t *r=list->first;r && c->rule_count<WEB_RULE_MAX;r=r->next) {
        if(r->type!=LXB_CSS_RULE_STYLE) continue;
        lxb_css_rule_style_t *rule=(lxb_css_rule_style_t *)r;
        if(supported(rule->selector)) c->rules[c->rule_count++]=rule;
    }
done:
    if(p) lxb_css_parser_destroy(p,true);
    if(sheet) lxb_css_stylesheet_destroy(sheet,true);
}
void web_cascade_apply(web_cascade_t *c,lxb_dom_node_t *node,web_style_t *style) {
    match_t m={.style=style};
    if(c->selectors) for(unsigned i=0;i<c->rule_count && c->checks<250000;i++,c->checks++) {
        m.declarations=c->rules[i]->declarations;
        lxb_selectors_match_node(c->selectors,node,c->rules[i]->selector,matched,&m);
    }
    size_t len=0;
    const lxb_char_t *raw=lxb_dom_element_get_attribute(lxb_dom_interface_element(node),
                                    (const lxb_char_t *)"style",5,&len);
    if(!raw || !len || len>2048 || c->inline_count>=512) return;
    c->inline_count++;
    lxb_css_parser_t *p=lxb_css_parser_create();
    lxb_css_memory_t *memory=lxb_css_memory_create();
    if(!p || !memory || lxb_css_memory_init(memory,128)!=LXB_STATUS_OK ||
       lxb_css_parser_init(p,NULL)!=LXB_STATUS_OK) goto done;
    p->memory=memory;
    apply(&m,lxb_css_declaration_list_parse(p,raw,len),0,1);
done:
    if(p) lxb_css_parser_destroy(p,true);
    if(memory) lxb_css_memory_destroy(memory,true);
}
