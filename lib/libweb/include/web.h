#ifndef MYOS_WEB_H
#define MYOS_WEB_H
#include <stddef.h>
#include <stdint.h>
#include <gd_rgba.h>
#ifdef __cplusplus
extern "C" {
#endif

#define WEB_URL_MAX 4095
#define WEB_BODY_MAX (2u * 1024u * 1024u)
#define WEB_TEXT_MAX (256u * 1024u)
#define WEB_BLOCK_MAX 4096u
#define WEB_LINE_MAX 8192u

typedef struct {
    char *body, *url, *mime;
    size_t size;
    long status;
    char error[256];
} web_response_t;

int web_init(void);
void web_shutdown(void);
/* HTTP(S) only. Relative references are resolved against base, if given.
 * Returns malloc-owned canonical URL, or NULL. Rejects embedded credentials. */
char *web_url(const char *base, const char *reference);
/* Blocking, bounded operation; call from a worker, not the GUI thread.
 * Cancel flag is accessed atomically by the caller and callee. */
int web_fetch(const char *url, const int *cancel, web_response_t *out);
void web_response_free(web_response_t *);

typedef struct {
    char *text, *href;
    uint32_t color;
    int scale;
} web_block_t;

typedef struct {
    char *title;
    gd_rgba_t image;
    web_block_t *blocks;
    size_t count, capacity, text_size;
    int truncated;
} web_page_t;

/* Lexbor HTML5 parser; builds a bounded reader document, not a full CSS layout.
 * Plain text is also supported. Unsupported content types are rejected. */
int web_parse(const web_response_t *, web_page_t *);
void web_page_free(web_page_t *);

typedef struct { size_t block, start, length; } web_line_t;
typedef struct { web_line_t *lines; size_t count, capacity; int truncated; } web_layout_t;
typedef int (*web_measure_t)(const char *text, int scale, void *context);
int web_layout(const web_page_t *, int width, web_measure_t, void *, web_layout_t *);
void web_layout_free(web_layout_t *);

#ifdef __cplusplus
}
#endif
#endif
