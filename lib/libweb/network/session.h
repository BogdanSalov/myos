#ifndef WEB_SESSION_INTERNAL_H
#define WEB_SESSION_INTERNAL_H
#include <web.h>
#include <curl/curl.h>
#include "../security/csp.h"
void web_session_set_csp(web_session_t *,const web_csp_t *);
int web_fetch_reuse(const char *,const int *,web_response_t *,int resource,int redirects,CURLSH *,size_t limit,CURL *);
int web_fetch_internal(const char *,const int *,web_response_t *,int resource,int redirects,CURLSH *,size_t limit);
#endif
