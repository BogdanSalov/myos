#include <web.h>
#include <stdlib.h>
#include <string.h>

void web_layout_free(web_layout_t *l) {
    if(!l) return;
    free(l->lines); memset(l, 0, sizeof(*l));
}
static size_t next(const char *s, size_t at, size_t n) {
    at++;
    while(at < n && ((unsigned char)s[at] & 0xc0) == 0x80) at++;
    return at;
}
static int push(web_layout_t *l, web_line_t row) {
    if(l->count == WEB_LINE_MAX) { l->truncated = 1; return 1; }
    if(l->count == l->capacity) {
        size_t cap = l->capacity ? l->capacity*2 : 64;
        web_line_t *p = realloc(l->lines, cap*sizeof(*p));
        if(!p) return -1;
        l->lines = p; l->capacity = cap;
    }
    l->lines[l->count++] = row; return 0;
}
/* Word wrap on UTF-8 boundaries, with bounded scratch and output. */
int web_layout(const web_page_t *page, int width, web_measure_t measure, void *ctx, web_layout_t *out) {
    if(!out) return -1;
    memset(out, 0, sizeof(*out));
    if(!page || !measure || width <= 0) return -1;
    for(size_t b = 0; b < page->count; b++) {
        const web_block_t *block = &page->blocks[b];
        const char *s = block->text;
        size_t n = strlen(s);
        for(size_t at = 0; at < n;) {
            while(at < n && s[at] == ' ') at++;
            if(at == n) break;
            char buf[256];
            size_t end = at, last_space = at;
            while(end < n) {
                size_t k = next(s, end, n);
                if(k-at >= sizeof(buf)) break;
                memcpy(buf, s+at, k-at); buf[k-at] = 0;
                if(end > at && measure(buf, block->scale, ctx) > width) break;
                if(s[end] == ' ') last_space = end;
                end = k;
            }
            if(end == at) end = next(s, at, n);
            if(end < n && last_space > at) end = last_space;
            int rc = push(out, (web_line_t){b, at, end-at});
            if(rc < 0) { web_layout_free(out); return -1; }
            if(rc > 0) return 0;
            at = end;
        }
    }
    return 0;
}
