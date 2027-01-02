#ifndef WEB_STYLE_INTERNAL_H
#define WEB_STYLE_INTERNAL_H
#include <web.h>
#include "../security/csp.h"
#include <lexbor/html/html.h>
#include <lexbor/css/css.h>
#include <lexbor/selectors/selectors.h>

enum { WEB_DISPLAY_DEFAULT, WEB_DISPLAY_INLINE, WEB_DISPLAY_BLOCK, WEB_DISPLAY_NONE, WEB_DISPLAY_FLEX, WEB_DISPLAY_GRID, WEB_DISPLAY_CONTENTS, WEB_DISPLAY_INLINE_BLOCK, WEB_DISPLAY_INLINE_FLEX, WEB_DISPLAY_INLINE_GRID };
typedef struct web_css_var web_css_var_t;
struct web_css_var {web_css_var_t *next,*allocated;uint64_t rank;char name[64],value[512];};
typedef struct {
    web_css_var_t *scope;
    uint32_t color,background;
    unsigned char color_alpha,background_alpha,color_alpha_set,background_alpha_set;
    int scale,display,parent_display,align,whitespace,decoration;
    char font_family[64],font_local[64];const char *font_remote;int font_weight,font_italic,font_px;
    int line_height,hidden,pointer_none,transform,list_style;
    int letter_spacing,word_spacing,vertical_align,line_clamp;
    int text_indent,decoration_thickness;uint32_t decoration_color;int decoration_color_set;
    char bg_url[1024],animation_name[64],svg_fill[96],svg_stroke[96];
    const char *href;
    void *event_node;
    web_box_style_t box;
} web_style_t;

#define WEB_SHEET_MAX 512
#define WEB_RULE_MAX 32768
#define WEB_CSS_BYTES_MAX (4u * 1024u * 1024u)
#define WEB_CSS_CHECK_MAX 8000000u
typedef struct {
    lxb_css_stylesheet_t **sheets;
    char **sheet_urls;
    const char **rule_urls,*pseudo_urls[256];
    unsigned sheet_capacity,rule_capacity;size_t css_bytes;
    const char *source_url;
    lxb_css_rule_style_t **rules;
    const lxb_css_selector_t **rule_keys;
    lxb_css_rule_style_t *pseudo_rules[256];
    unsigned pseudo_count,pseudo_checks;
    lxb_selectors_t *selectors;
    lxb_dom_node_t *hover,*active,*focus;
    int keyboard_focus,state_rules;
    unsigned sheet_count,rule_count,checks,inline_count;
    unsigned scans,scan_limit;
    int (*stop)(void *);void *stop_ctx;
    int stopped;
    int viewport,viewport_height,root_font_px;
    const web_csp_t *csp;
    const char *base;
    web_css_var_t *allocated_vars;unsigned var_count;
    struct {char name[64];int from[2],to[2];} keyframes[32];
    unsigned keyframe_count;
    struct {char family[64],local[64];char *url;} font_faces[32];
    unsigned font_face_count;
} web_cascade_t;

int web_cascade_init(web_cascade_t *);
int web_selector_supported(const lxb_css_selector_list_t *);
char *web_css_prepare(web_cascade_t *,const char *,size_t,size_t *);
char *web_css_resolve(const web_css_var_t *,const char *,size_t,int);
int web_css_media(const char *,size_t,int);
int web_css_supports(const char *name,const char *value);
struct web_script;
int web_document_computed_script(struct web_script *,lxb_dom_node_t *,web_style_t *);
void web_document_computed_clear(struct web_script *);
void web_cascade_free(web_cascade_t *);
void web_cascade_add(web_cascade_t *,const char *,size_t);
void web_cascade_apply(web_cascade_t *,lxb_dom_node_t *,web_style_t *);
void web_cascade_generated(web_cascade_t *,lxb_dom_node_t *,int after,web_style_t *,char out[256]);
#endif
