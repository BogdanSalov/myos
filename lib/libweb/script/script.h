#ifndef WEB_SCRIPT_INTERNAL_H
#define WEB_SCRIPT_INTERNAL_H
#include <web.h>
#include "../security/csp.h"
#include <lexbor/html/html.h>
#include <quickjs/quickjs.h>
#include <time.h>
#include <pthread.h>
typedef struct { lxb_dom_node_t *node; JSValue value; } web_js_wrapper_t;
#define WEB_JS_REQUESTS 4
#define WEB_JS_MODULES 32
#define WEB_JS_DYNAMIC_SCRIPTS 48
typedef struct web_js_request {
    pthread_t thread;
    char *url,*headers,*response_headers;
    char method[16];
    uint8_t *body;size_t body_size;
    const char *base;const web_csp_t *csp;
    int redirected;
    web_response_t response;
    JSValue callback;
    uint64_t id;
    int active,done,cancel,ok,started;
    struct web_js_request *next;
} web_js_request_t;
typedef struct {
    lxb_dom_node_t *node;
    const char *base;
    const web_csp_t *csp;
    char *url,*source,*integrity;
    size_t length;
    pthread_t thread;
    web_response_t response;
    int stage,done,cancel,ok,external;
} web_dynamic_script_t;
typedef struct web_script {
    JSRuntime *rt;
    JSContext *ctx;
    lxb_html_document_t *dom;
    web_document_t *document; /* borrowed from the owning web page */
    uint64_t deadline,soft_deadline,next_pump,wake_at;
    unsigned task_source;
    unsigned interrupt_fuel,watchdog_strikes,job_backlog;
    int timed_out,suspended,ui_turn,loading_document;
    uint64_t initial_js_ms;
    char *base;
    const web_csp_t *csp; /* immutable, owned by document */
    JSValue pump,dispatch,dom_types;
    unsigned requests,computed_queries,callback_errors;
    void *computed_cache;
    unsigned computed_revision;
    int computed_width,computed_height,computed_turn;
    char last_error[160];
    unsigned log_count;
    unsigned module_count,module_pending_count;
    lxb_dom_node_t *current_script;
    web_dynamic_script_t dynamic[WEB_JS_DYNAMIC_SCRIPTS];
    unsigned dynamic_count;
    size_t dynamic_bytes;
    size_t module_bytes;
    int module_loading;
    char *module_names[WEB_JS_MODULES];
    JSValue module_pending[WEB_JS_MODULES];
    int viewport;
    /* Borrowed only during the owning thread's layout-aware tick. */
    const web_page_t *geometry_page;
    const web_layout_t *geometry_layout;
    int geometry_scroll,geometry_zoom;
    unsigned geometry_queries,geometry_turn_reflows;
    web_page_t geometry_fallback_page;
    web_layout_t geometry_fallback_layout;
    unsigned geometry_fallback_mutations,geometry_reflows;
    int geometry_fallback_valid;
    web_session_t *session; /* borrowed from owning tab; never used by JS worker */
    web_js_request_t network[WEB_JS_REQUESTS];
    web_js_request_t *network_head,*network_tail;
    uint64_t request_serial;
    const int *cancel;
    unsigned mutations,render_revision,queries;
    uint64_t dom_revision;
    size_t dom_allocated,count,wrapper_capacity;
    web_js_wrapper_t *wrappers;
} web_script_t;
web_script_t *web_script_create(lxb_html_document_t *,const char *base,const web_csp_t *);
void web_script_destroy(web_script_t *);
int web_script_eval(web_script_t *,const char *,size_t,const int *);
int web_script_eval_named(web_script_t *,const char *,size_t,const int *,const char *);
int web_script_eval_module(web_script_t *,const char *,size_t,const int *,const char *);
void web_script_report(web_script_t *,const char *,const char *,size_t);
char *web_script_resource_url(lxb_dom_node_t *,const char *base,const web_csp_t *);
unsigned web_script_run_document(web_script_t *,const char *,web_session_t *,const int *);
void web_dynamic_register(web_script_t *,lxb_dom_node_t *);
void web_dynamic_scan(web_script_t *);
void web_dynamic_pump(web_script_t *);
int web_dynamic_pending(web_script_t *);
void web_dynamic_destroy(web_script_t *);
int web_image_intrinsic(web_script_t *,lxb_dom_node_t *,int *,int *);
int web_dom_install(web_script_t *);
JSValue web_dom_wrap(JSContext *,lxb_dom_node_t *);
uint64_t web_script_now(void);
int web_script_budget_expired(web_script_t *);
void web_script_suspend(web_script_t *,const char *);
int web_script_pump(web_script_t *);
int web_script_wait(web_script_t *);
int web_script_dispatch(web_script_t *,lxb_dom_node_t *,const char *);
int web_api_install(web_script_t *);
void web_api_destroy(web_script_t *);
void web_api_network_poll(web_script_t *);
void web_api_network_cancel_all(web_script_t *);
#endif
