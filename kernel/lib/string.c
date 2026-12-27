/*
 * Strings, memory and number formatting of the kernel
 */

#include <shared/string.h>

/*
 * Up to 64 bytes are copied with overlapping loads and stores, all the loads first (so
 * the areas may overlap); more with rep movsq, which CPUs run a cache line at a time but
 * start slowly. Not rep movsb: under QEMU's TCG that is 8 times slower
 */
#define COPY_SMALL  64

typedef uint64_t __attribute__((aligned(1), may_alias)) word_t;
typedef uint32_t __attribute__((aligned(1), may_alias)) half_t;
typedef uint16_t __attribute__((aligned(1), may_alias)) quarter_t;

static inline void copy_small(uint8_t *d, const uint8_t *s, size_t n) {
#define W(p, i)     (((word_t *) (p))[i])
    if(n > 32) {
        const uint8_t *se = s + n - 32;
        uint8_t *de = d + n - 32;
        uint64_t a = W(s, 0), b = W(s, 1), c = W(s, 2), e = W(s, 3);
        uint64_t f = W(se, 0), g = W(se, 1), h = W(se, 2), i = W(se, 3);
        W(d, 0) = a; W(d, 1) = b; W(d, 2) = c; W(d, 3) = e;
        W(de, 0) = f; W(de, 1) = g; W(de, 2) = h; W(de, 3) = i;
    } else if(n > 16) {
        uint64_t a = W(s, 0), b = W(s, 1), c = W(s + n - 16, 0), e = W(s + n - 16, 1);
        W(d, 0) = a; W(d, 1) = b;
        W(d + n - 16, 0) = c; W(d + n - 16, 1) = e;
    } else if(n >= 8) {
        uint64_t a = W(s, 0), b = W(s + n - 8, 0);
        W(d, 0) = a;
        W(d + n - 8, 0) = b;
    } else if(n >= 4) {
        uint32_t a = *(half_t *) s, b = *(half_t *) (s + n - 4);
        *(half_t *) d = a;
        *(half_t *) (d + n - 4) = b;
    } else if(n >= 2) {
        uint16_t a = *(quarter_t *) s, b = *(quarter_t *) (s + n - 2);
        *(quarter_t *) d = a;
        *(quarter_t *) (d + n - 2) = b;
    } else if(n) {
        *d = *s;
    }
}

static inline void copy_forward(uint8_t *d, const uint8_t *s, size_t n) {
    // The last word may overlap the one before it: read first, written last
    uint64_t last = W(s + n - 8, 0);
    uint8_t *end = d + n - 8;
    size_t words = n / 8;
    asm volatile("rep movsq" : "+D" (d), "+S" (s), "+c" (words) : : "memory");
    W(end, 0) = last;
}

void *memcpy(void *dest, const void *src, size_t n) {
    if(n <= COPY_SMALL)
        copy_small(dest, src, n);
    else
        copy_forward(dest, src, n);
    return dest;
}

void *memmove(void *dest, const void *src, size_t n) {
    uint8_t *d = dest;
    const uint8_t *s = src;
    if(n <= COPY_SMALL) {
        copy_small(d, s, n);
    } else if((uintptr_t) d - (uintptr_t) s >= n) {     // below the source, or past its end
        copy_forward(d, s, n);
    } else {
        // From the end down, the first bytes last (they are overwritten on the way)
        uint64_t first = W(s, 0);
        for(; n > 8; n -= 8)
            W(d + n - 8, 0) = W(s + n - 8, 0);
        W(d, 0) = first;
    }
    return dest;
#undef W
}

void *memset(void *dest, int c, size_t n) {
    uint8_t *d = dest;
    size_t words = n / 8, rest = n % 8;
    asm volatile("rep stosq; mov %[rest], %%rcx; rep stosb" : "+&D" (d), "+&c" (words)
                 : "a" ((uint8_t) c * 0x0101010101010101ULL), [rest] "r" (rest) : "memory");
    return dest;
}

int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *x = a, *y = b;
    while(n >= 8 && *(const word_t *) x == *(const word_t *) y) {
        x += 8;
        y += 8;
        n -= 8;
    }
    for(; n; n--, x++, y++)
        if(*x != *y)
            return *x - *y;
    return 0;
}

void *memchr(const void *s, int c, size_t n) {
    for(const uint8_t *p = s; n; n--, p++)
        if(*p == (uint8_t) c)
            return (void *) p;
    return NULL;
}

size_t strlen(const char *s) {
    const char *end = s;
    while(*end)
        end++;
    return end - s;
}

int strcmp(const char *a, const char *b) {
    while(*a && *a == *b) {
        a++;
        b++;
    }
    return (uint8_t) *a - (uint8_t) *b;
}

int strncmp(const char *a, const char *b, size_t n) {
    while(n && *a && *a == *b) {
        a++;
        b++;
        n--;
    }
    return n ? (uint8_t) *a - (uint8_t) *b : 0;
}

char *strchr(const char *s, int c) {
    for(; *s; s++)
        if(*s == (char) c)
            return (char *) s;
    return NULL;
}

char *strcpy(char *dest, const char *src) {
    return memcpy(dest, src, strlen(src) + 1);
}

char *strcat(char *dest, const char *src) {
    strcpy(dest + strlen(dest), src);
    return dest;
}

size_t strlcpy(char *dest, const char *src, size_t size) {
    size_t len = strlen(src);
    if(size) {
        size_t n = len < size ? len : size - 1;
        memcpy(dest, src, n);
        dest[n] = 0;
    }
    return len;
}

char toupper(char c) {
    return (c >= 'a' && c <= 'z') ? c - ('a' - 'A') : c;
}

char tolower(char c) {
    return (c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c;
}

int atoi(const char *s) {
    while(*s == ' ')
        s++;
    int neg = *s == '-';
    if(*s == '-' || *s == '+')
        s++;
    unsigned int n = 0;
    for(; *s >= '0' && *s <= '9'; s++)
        n = n * 10 + (unsigned int) (*s - '0');
    return (int) (neg ? 0 - n : n);
}

// val in base (2 to 16) with a 0 at the end: up to 65 bytes
static void put_number(unsigned long val, char *out, unsigned int base) {
    char digits[64];
    int n = 0;
    do {
        digits[n++] = "0123456789ABCDEF"[val % base];
        val /= base;
    } while(val);
    while(n)
        *out++ = digits[--n];
    *out = 0;
}

/**
 * Formats into str writing at most size bytes (terminator included)
 * Conversions: %c %d %i %u %x %X %p %b %s %%, with "l" for 64 bit values,
 * a width (%8d), left alignment (%-8s) and zero padding (%08x)
 */
int vsnprintf(char *str, size_t size, const char *format, va_list args) {
    size_t j = 0;
    char buf[72];
    
    if(size == 0)
        return 0;
    
// Appends a character if there is room for it and the terminator
#define PUT(ch) do { if(j + 1 < size) str[j++] = (ch); } while(0)
    
    for(int i = 0; format[i] != '\0'; i++) {
        if(format[i] != '%') {
            PUT(format[i]);
            continue;
        }
        i++;
        int left = 0, zero = 0, width = 0;
        while(format[i] == '-' || format[i] == '0') {
            if(format[i] == '-')
                left = 1;
            else
                zero = 1;
            i++;
        }
        if(format[i] == '*') {          // width from the arguments
            width = va_arg(args, int);
            if(width < 0) {
                left = 1;
                width = -width;
            }
            i++;
        }
        while(format[i] >= '0' && format[i] <= '9')
            width = width * 10 + (format[i++] - '0');
        // Precision: digits after the point (%.2f), at most so many characters (%.5s),
        // %.*s: from the arguments
        int prec = -1;
        if(format[i] == '.') {
            prec = 0;
            i++;
            if(format[i] == '*') {
                prec = va_arg(args, int);
                if(prec < 0)
                    prec = -1;
                i++;
            }
            while(format[i] >= '0' && format[i] <= '9')
                prec = prec * 10 + (format[i++] - '0');
        }
        // 'l' / 'll' / 'z' / 'j' / 't': 64 bit argument; 'h' / 'hh': int as passed
        int is_long = 0;
        while(format[i] == 'l' || format[i] == 'z' || format[i] == 'j' || format[i] == 't' || format[i] == 'h') {
            if(format[i] != 'h')
                is_long = 1;
            i++;
        }
        char *out = buf;
        int neg = 0;
        buf[0] = '\0';
        switch(format[i]) {
            case '\0':
                i--; // '%' at the end of the string
                continue;
            case 'c':
                buf[0] = (char) va_arg(args, int);
                buf[1] = '\0';
                break;
            case 'd':
            case 'i': {
                long v = is_long ? va_arg(args, long) : va_arg(args, int);
                if(v < 0) {
                    neg = 1;
                    put_number(-(unsigned long) v, buf, 10);
                } else {
                    put_number(v, buf, 10);
                }
                break;
            }
            case 'u':
                put_number(is_long ? va_arg(args, unsigned long) : va_arg(args, unsigned int), buf, 10);
                break;
            case 'x':
            case 'X':
                put_number(is_long ? va_arg(args, unsigned long) : va_arg(args, unsigned int), buf, 16);
                if(format[i] == 'x')
                    for(int k = 0; buf[k]; k++)
                        buf[k] = tolower(buf[k]);
                break;
            case 'p':
                PUT('0');
                PUT('x');
                put_number((unsigned long) va_arg(args, void *), buf, 16);
                break;
            case 'b':
                put_number(is_long ? va_arg(args, unsigned long) : va_arg(args, unsigned int), buf, 2);
                break;
            case 's':
                out = (char *) va_arg(args, char *);
                if(out == NULL)
                    out = (char *) "(null)";
                zero = 0;
                // (without a precision the string ends with 0; with one it need not)
                if(prec >= 0 && memchr(out, 0, prec) == NULL) {
                    int k = (prec < (int) sizeof(buf) - 1) ? prec : (int) sizeof(buf) - 1;
                    memcpy(buf, out, k);
                    buf[k] = 0;
                    out = buf;
                }
                break;
            case '%':
                buf[0] = '%';
                buf[1] = '\0';
                break;
            default:
                buf[0] = '\0';
                break;
        }
        int len = strlen(out) + neg;
        int pad = (width > len) ? width - len : 0;
        if(!left && !zero)
            for(; pad > 0; pad--)
                PUT(' ');
        if(neg)
            PUT('-');
        if(!left && zero)
            for(; pad > 0; pad--)
                PUT('0');
        for(int k = 0; out[k]; k++)
            PUT(out[k]);
        for(; pad > 0; pad--)
            PUT(' ');
    }
#undef PUT
    str[j] = '\0';
    return j;
}

int snprintf(char *str, size_t size, const char *format, ...) {
    va_list args;
    va_start(args, format);
    int r = vsnprintf(str, size, format, args);
    va_end(args);
    return r;
}
