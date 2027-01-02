#ifndef WEB_CSP_INTERNAL_H
#define WEB_CSP_INTERNAL_H
/* Content-Security-Policy: what a page says it may load and run, and the
 * integrity= of scripts and style sheets. */
#include <stddef.h>
typedef struct { char *text; size_t length; int broken; } web_csp_t; /* policies with ',' between them; broken: no memory for one, then nothing is allowed */
typedef enum { CSP_SCRIPT, CSP_STYLE, CSP_STYLE_ATTR, CSP_SCRIPT_ATTR, CSP_IMAGE, CSP_CONNECT, CSP_EVAL, CSP_WASM, CSP_FORM, CSP_FONT, CSP_FRAME, CSP_MEDIA, CSP_WORKER, CSP_BASE } web_csp_kind_t;
/* What asks: url for a load, source for a text in the page; nonce and integrity of the element. */
typedef struct { const char *url,*nonce,*integrity; const char *source; size_t length; int dynamic; } web_csp_ask_t; /* dynamic: put in by a script that was allowed itself */
void web_csp_add(web_csp_t *,const char *policy,size_t);
void web_csp_free(web_csp_t *);
int web_csp_allow(const web_csp_t *,web_csp_kind_t,const char *page,const web_csp_ask_t *);
int web_csp_sandboxed(const web_csp_t *,const char *permission); /* 1: a sandbox directive doesn't have "allow-scripts" and so on */
int web_csp_has(const web_csp_t *,const char *directive);
int web_sri_verify(const char *integrity,const void *,size_t); /* 1: it holds, also when no known hash is given */
#endif
