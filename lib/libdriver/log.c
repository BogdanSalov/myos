/*
 * drv_log: a line on the console without stdio, whose buffers and code would be
 * most of a small driver
 */

#include <driver.h>
#include <stdarg.h>
#include <unistd.h>

typedef struct {
    char s[160];
    uint32_t n;
} line_t;

static void put(line_t *l, char ch) {
    if(l->n < sizeof(l->s) - 1)
        l->s[l->n++] = ch;
}

static void put_string(line_t *l, const char *s) {
    while(*s)
        put(l, *s++);
}

static void put_number(line_t *l, uint64_t v, uint32_t base) {
    char digits[20];
    int n = 0;
    do {
        digits[n++] = "0123456789abcdef"[v % base];
        v /= base;
    } while(v);
    while(n)
        put(l, digits[--n]);
}

void drv_log(drv_t *d, const char *fmt, ...) {
    (void) d;
    line_t l = { .n = 0 };
    va_list ap;
    va_start(ap, fmt);
    put_string(&l, "driver: ");
    for(; *fmt; fmt++) {
        if(*fmt != '%') {
            put(&l, *fmt);
            continue;
        }
        int is_long = *++fmt == 'l';
        if(is_long)
            fmt++;
        if(*fmt == 0)
            break;
        if(*fmt == 's') {
            put_string(&l, va_arg(ap, const char *));
        } else if(*fmt == 'd') {
            long v = is_long ? va_arg(ap, long) : va_arg(ap, int);
            if(v < 0)
                put(&l, '-');
            put_number(&l, v < 0 ? -(uint64_t) v : (uint64_t) v, 10);
        } else if(*fmt == 'u' || *fmt == 'x') {
            put_number(&l, is_long ? va_arg(ap, unsigned long) : va_arg(ap, unsigned), *fmt == 'x' ? 16 : 10);
        } else {
            put(&l, *fmt);
        }
    }
    va_end(ap);
    l.s[l.n++] = '\n';
    if(write(2, l.s, l.n) < 0)
        return;
}
