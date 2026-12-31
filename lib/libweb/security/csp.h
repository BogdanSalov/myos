#ifndef WEB_CSP_INTERNAL_H
#define WEB_CSP_INTERNAL_H
#include <web.h>
typedef struct { int state; char text[WEB_CSP_MAX+1]; } web_csp_t;
typedef enum {
    CSP_SCRIPT, CSP_STYLE, CSP_STYLE_ATTR, CSP_IMAGE, CSP_CONNECT,
    CSP_EVAL, CSP_FORM, CSP_FONT
} web_csp_kind_t;
/* state 0: absent, 1: complete, 2: invalid or overflowed (fail closed). */
void web_session_set_csp(web_session_t *,const web_csp_t *);
void web_csp_append(char *,int *,const char *,size_t);
int web_csp_runtime_allowed(const web_csp_t *);
int web_csp_has_directive(const web_csp_t *,const char *);
int web_csp_allow(const web_csp_t *,web_csp_kind_t,const char *base,
                  const char *url,const char *nonce,size_t nonce_len,
                  const char *source,size_t source_len);
/* External script source authorization includes SRI metadata. The caller
 * must verify the downloaded bytes using web_sri_verify before execution. */
int web_csp_allow_script_url(const web_csp_t *,const char *base,const char *url,
                            const char *nonce,size_t nonce_len,const char *integrity,size_t integrity_len,int dynamic);
int web_fetch_classic_resource(const char *base,const char *url,const web_csp_t *,const int *cancel,web_response_t *);
int web_sri_verify(const char *,const void *,size_t);
#endif
