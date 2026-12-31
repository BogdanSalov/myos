#ifndef WEB_SESSION_INTERNAL_H
#define WEB_SESSION_INTERNAL_H
#include <web.h>
#include <curl/curl.h>
#include "../security/csp.h"
int web_fetch_reuse(const char *,const int *,web_response_t *,int resource,int redirects,CURLSH *,size_t limit,CURL *);
int web_fetch_reuse_timeout(const char *,const int *,web_response_t *,int resource,int redirects,CURLSH *,size_t limit,CURL *,long timeout_ms);
int web_fetch_request(const char *,const int *,web_response_t *,int resource,int redirects,CURLSH *,size_t limit,CURL *,const char *post,const char *base);
typedef struct {
    const char *method,*headers;
    const void *body;
    size_t body_size;
    char **response_headers;
} web_http_options_t;
/* Credential-free, no automatic redirects. The owner authorizes each hop. */
int web_fetch_http(const char *,const int *,web_response_t *,const web_http_options_t *);
int web_fetch_internal(const char *,const int *,web_response_t *,int resource,int redirects,CURLSH *,size_t limit);
#endif
