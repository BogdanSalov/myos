#ifndef WEB_LOADER_H
#define WEB_LOADER_H
/* All network of the browser: one thread with libcurl, requests from any
 * thread, answers by callbacks. Keeps cookies and a cache in memory. What a
 * page may ask for (CSP, CORS, mixed content) is decided by page/. */
#include <web.h>

#define WEB_URL_MAX 16384
typedef struct web_loader web_loader_t;
typedef struct web_load web_load_t;
enum { WEB_LOAD_HEAD, WEB_LOAD_DATA, WEB_LOAD_DONE }; /* HEAD and DATA only for streams */
typedef void (*web_load_fn)(void *ctx,web_load_t *,int event); /* on the network thread; after DONE the load belongs to the receiver: web_load_free() */
typedef struct {
    const char *url,*method,*headers; /* headers: lines "Name: value\n" */
    const void *body; size_t body_size;
    const char *referrer; /* NULL: none */
    const char *top; /* address of the page in the window: cookies go only to its site */
    size_t limit; int timeout_ms; /* 0: the usual ones */
    uint8_t cors,no_cookies,no_cache,reload,stream,manual_redirect; /* reload: ask the server even when the copy is fresh */
} web_load_request_t;
struct web_load {
    char *url; /* after redirects */
    int status; /* 0: no answer, see error */
    char *headers; /* lines "name: value\n", names in lower case, without Set-Cookie */
    char *body; size_t size; /* ends with a zero byte that is not counted */
    char error[160]; int cancelled,redirected; char *redirect;
    void *user; /* for the receiver */
};
web_loader_t *web_loader_create(const char *user_agent,const char *languages);
void web_loader_destroy(web_loader_t *); /* every load must be done */
/* Always ends with one DONE, also after a cancel. NULL: no memory, no callback. */
web_load_t *web_loader_start(web_loader_t *,const web_load_request_t *,web_load_fn,void *ctx,void *user);
void web_load_cancel(web_load_t *);
void web_load_free(web_load_t *);
/* The value of a header, malloc; several with the same name are joined by ", ". */
char *web_load_header(const web_load_t *,const char *name);
/* document.cookie: without those of HttpOnly. */
char *web_loader_cookies(web_loader_t *,const char *url);
void web_loader_set_cookie(web_loader_t *,const char *url,const char *text);

/* A WebSocket; text and data arrive by the callback on a thread of its own. */
typedef struct web_socket web_socket_t;
enum { WEB_SOCKET_OPEN, WEB_SOCKET_TEXT, WEB_SOCKET_BINARY, WEB_SOCKET_CLOSED, WEB_SOCKET_FAILED };
typedef void (*web_socket_fn)(void *ctx,int event,const void *data,size_t size,int code); /* CLOSED or FAILED is the last one */
web_socket_t *web_socket_open(web_loader_t *,const char *url,const char *origin,const char *protocols,int cookies,web_socket_fn,void *ctx);
int web_socket_send(web_socket_t *,const void *,size_t,int binary);
void web_socket_close(web_socket_t *,int code,const char *reason);
void web_socket_free(web_socket_t *); /* waits for its thread */

/* ---- addresses ---- */
typedef struct { char *href,*protocol,*username,*password,*host,*hostname,*port,*pathname,*search,*hash,*origin; } web_url_parts_t;
int web_url_split(const char *absolute,web_url_parts_t *);
void web_url_parts_free(web_url_parts_t *);
int web_url_same_origin(const char *,const char *);
int web_url_same_site(const char *,const char *);
int web_url_is(const char *url,const char *scheme); /* "https" */
#endif
