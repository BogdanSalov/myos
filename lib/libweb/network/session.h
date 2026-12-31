#ifndef WEB_SESSION_INTERNAL_H
#define WEB_SESSION_INTERNAL_H
#include <web.h>
#include <curl/curl.h>
#include "../security/csp.h"
int web_fetch_reuse(const char *,const int *,web_response_t *,int resource,int redirects,CURLSH *,size_t limit,CURL *);
int web_fetch_reuse_timeout(const char *,const int *,web_response_t *,int resource,int redirects,CURLSH *,size_t limit,CURL *,long timeout_ms);
int web_fetch_request(const char *,const int *,web_response_t *,int resource,int redirects,CURLSH *,size_t limit,CURL *,const char *post,const char *base);
int web_fetch_internal(const char *,const int *,web_response_t *,int resource,int redirects,CURLSH *,size_t limit);
#endif
