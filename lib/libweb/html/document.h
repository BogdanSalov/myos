#ifndef WEB_DOCUMENT_INTERNAL_H
#define WEB_DOCUMENT_INTERNAL_H
#include <web.h>
#include "../script/script.h"

typedef struct {
    lxb_dom_node_t *node;
    char *value,*label,*placeholder;
    unsigned kind;
    int disabled,readonly,checked;
    size_t capacity;
    unsigned option_count;
    int selected;
    char *options[WEB_FORM_OPTIONS_MAX],*option_values[WEB_FORM_OPTIONS_MAX];
} web_control_t;
struct web_document {
    lxb_html_document_t *dom;
    web_script_t *script;
    char *base;
    unsigned rendered_mutations;
    lxb_dom_node_t *hover,*active,*focus;
    int keyboard_focus,state_rules;
    int viewport,viewport_height;
    web_window_metrics_t window;
    int page_scroll, page_zoom;
    struct { lxb_dom_node_t *node; int axis,value; } scroll_requests[32];
    unsigned scroll_request_count;
    web_csp_t csp;
    int script_blocked; /* 1 CSP, 2 document budget, 3 initialization failure */
    web_control_t controls[WEB_FORM_MAX];
    unsigned control_count;
};
int web_document_geometry(web_script_t *,lxb_dom_node_t *,double rect[4],double clipped[4],int *present);
int web_document_box_metrics(web_script_t *,lxb_dom_node_t *,double values[12],lxb_dom_node_t **offset_parent);
void web_document_geometry_clear(web_script_t *);
unsigned web_form_register(web_document_t *,lxb_dom_node_t *);
void web_forms_free(web_document_t *);
web_control_t *web_form_node(web_document_t *,lxb_dom_node_t *);
int web_form_update_node(web_document_t *,web_control_t *,const char *value,int checked);
int web_form_update_selection(web_control_t *,int selected);
int web_form_update_script_value(web_control_t *,const char *,size_t);
#endif
