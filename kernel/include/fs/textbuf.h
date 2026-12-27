/*
 * A text being built (the content of a /proc file): printf into a fixed buffer. What
 * doesn't fit is left out: len is cap - 1 then
 */

#ifndef TEXTBUF_H
#define TEXTBUF_H

#include <types.h>

typedef struct {
    char *buf;
    uint32_t len;
    uint32_t cap;
} textbuf_t;

void tb_printf(textbuf_t *t, char *format, ...);
void tb_append(textbuf_t *t, const char *data, uint32_t len);     // as much as fits
void tb_kb(textbuf_t *t, char *key, uint64_t kb);   // "Key:        1234 kB"

#endif
