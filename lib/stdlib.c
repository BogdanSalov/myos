/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */

/*
 * malloc for programs: first-fit list of blocks in the heap, which grows with sbrk.
 * Blocks are in address order, so free blocks next to each other are merged.
 */

#include <lib/stdlib.h>
#include <lib/string.h>
#include <lib/unistd.h>

#define BLOCK_MAGIC 0x534F594D      // "MYOS"
#define MIN_GROW    (64 * 1024)

// 32 bytes: the data after a header stays 16 bytes aligned
typedef struct block {
    size_t size;            // bytes after the header
    struct block *next;
    int free;
    int magic;
    uint64_t pad;
} block_t;

static block_t *first = NULL;
static block_t *last = NULL;
static volatile int heap_lock;      // threads (lib/pthread.c): one malloc/free at a time

void __myos_lock(volatile int *l);
void __myos_unlock(volatile int *l);

static int grow(size_t need) {
    size_t size = need + sizeof(block_t);
    if(size < MIN_GROW)
        size = MIN_GROW;
    size = (size + 4095) & ~(size_t) 4095;
    void *p = sbrk((long) size);
    if(p == (void *) -1)
        return 0;
    if(last && last->free && (char *) (last + 1) + last->size == (char *) p) {
        last->size += size;
        return 1;
    }
    block_t *b = (block_t *) p;
    b->size = size - sizeof(block_t);
    b->next = NULL;
    b->free = 1;
    b->magic = BLOCK_MAGIC;
    if(last)
        last->next = b;
    else
        first = b;
    last = b;
    return 1;
}

static void *do_malloc(size_t len);

void *malloc(size_t len) {
    if(len == 0 || len > (256UL << 20))
        return NULL;
    __myos_lock(&heap_lock);
    void *p = do_malloc(len);
    __myos_unlock(&heap_lock);
    return p;
}

static void *do_malloc(size_t len) {
    len = (len + 15) & ~(size_t) 15;
    for(int attempt = 0; attempt < 2; attempt++) {
        for(block_t *b = first; b; b = b->next) {
            if(!b->free || b->size < len)
                continue;
            // Split if the rest can hold a header and some data
            if(b->size >= len + sizeof(block_t) + 16) {
                block_t *rest = (block_t *) ((char *) (b + 1) + len);
                rest->size = b->size - len - sizeof(block_t);
                rest->next = b->next;
                rest->free = 1;
                rest->magic = BLOCK_MAGIC;
                b->next = rest;
                b->size = len;
                if(last == b)
                    last = rest;
            }
            b->free = 0;
            return b + 1;
        }
        if(!grow(len))
            return NULL;
    }
    return NULL;
}

void free(void *ptr) {
    if(ptr == NULL)
        return;
    block_t *b = (block_t *) ptr - 1;
    __myos_lock(&heap_lock);
    if(b->magic != BLOCK_MAGIC || b->free) {
        __myos_unlock(&heap_lock);
        return;     // not from malloc, or freed twice
    }
    b->free = 1;
    // Merge free neighbours
    for(block_t *c = first; c && c->next; ) {
        if(c->free && c->next->free && (char *) (c + 1) + c->size == (char *) c->next) {
            block_t *n = c->next;
            c->size += sizeof(block_t) + n->size;
            c->next = n->next;
            n->magic = 0;
            if(last == n)
                last = c;
        } else {
            c = c->next;
        }
    }
    __myos_unlock(&heap_lock);
}

void *calloc(size_t n, size_t size) {
    if(size && n > (256UL << 20) / size)
        return NULL;
    void *p = malloc(n * size);
    if(p)
        memset(p, 0, n * size);
    return p;
}

void *realloc(void *ptr, size_t len) {
    if(ptr == NULL)
        return malloc(len);
    if(len == 0) {
        free(ptr);
        return NULL;
    }
    block_t *b = (block_t *) ptr - 1;
    if(b->magic != BLOCK_MAGIC)
        return NULL;
    if(b->size >= len)
        return ptr;
    void *n = malloc(len);
    if(n) {
        memcpy(n, ptr, b->size);
        free(ptr);
    }
    return n;
}

static int is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static int lower(char c) {
    return (c >= 'A' && c <= 'Z') ? c + 32 : c;
}

double strtod(const char *s, char **end) {
    const char *p = s;
    while(is_space(*p))
        p++;
    int neg = 0;
    if(*p == '+' || *p == '-')
        neg = (*p++ == '-');
    if(lower(p[0]) == 'i' && lower(p[1]) == 'n' && lower(p[2]) == 'f') {
        if(end)
            *end = (char *) p + 3;
        return neg ? -__builtin_inf() : __builtin_inf();
    }
    if(lower(p[0]) == 'n' && lower(p[1]) == 'a' && lower(p[2]) == 'n') {
        if(end)
            *end = (char *) p + 3;
        return __builtin_nan("");
    }
    double v = 0;
    int digits = 0;
    while(*p >= '0' && *p <= '9') {
        v = v * 10 + (*p++ - '0');
        digits++;
    }
    if(*p == '.') {
        p++;
        double f = 0.1;
        while(*p >= '0' && *p <= '9') {
            v += (*p++ - '0') * f;
            f /= 10;
            digits++;
        }
    }
    if(!digits) {
        if(end)
            *end = (char *) s;
        return 0;
    }
    if(lower(*p) == 'e') {
        const char *q = p + 1;
        int eneg = 0, e = 0, ed = 0;
        if(*q == '+' || *q == '-')
            eneg = (*q++ == '-');
        while(*q >= '0' && *q <= '9') {
            if(e < 10000)
                e = e * 10 + (*q - '0');
            q++;
            ed++;
        }
        if(ed) {
            p = q;
            double m = 1, b = 10;
            while(e) {
                if(e & 1)
                    m *= b;
                b *= b;
                e >>= 1;
            }
            v = eneg ? v / m : v * m;
        }
    }
    if(end)
        *end = (char *) p;
    return neg ? -v : v;
}

double atof(const char *s) {
    return strtod(s, NULL);
}

long strtol(const char *s, char **end, int base) {
    const char *p = s;
    while(is_space(*p))
        p++;
    int neg = 0;
    if(*p == '+' || *p == '-')
        neg = (*p++ == '-');
    if((base == 0 || base == 16) && p[0] == '0' && lower(p[1]) == 'x') {
        p += 2;
        base = 16;
    } else if(base == 0) {
        base = (p[0] == '0') ? 8 : 10;
    }
    long v = 0;
    const char *start = p;
    for(;;) {
        int c = lower(*p), d;
        if(c >= '0' && c <= '9')
            d = c - '0';
        else if(c >= 'a' && c <= 'z')
            d = c - 'a' + 10;
        else
            break;
        if(d >= base)
            break;
        v = v * base + d;
        p++;
    }
    if(end)
        *end = (char *) (p == start ? s : p);
    return neg ? -v : v;
}

int abs(int x) {
    return x < 0 ? -x : x;
}

/*
 * Environment. environ starts on the stack (set by the kernel); the first change
 * copies the array to the heap. The strings of new variables are allocated with
 * malloc (the old ones may be on the stack: they are never freed)
 */
char **environ = NULL;
static int env_own = 0;     // environ was allocated here
static int env_cap = 0;

static int env_find(const char *name, int len) {
    for(int i = 0; environ && environ[i]; i++)
        if(strncmp(environ[i], name, len) == 0 && environ[i][len] == '=')
            return i;
    return -1;
}

static int env_count() {
    int n = 0;
    while(environ && environ[n])
        n++;
    return n;
}

char *getenv(const char *name) {
    int len = strlen(name);
    int i = env_find(name, len);
    return (i < 0) ? NULL : environ[i] + len + 1;
}

static int valid_name(const char *name) {
    if(name == NULL || *name == 0)
        return 0;
    for(const char *c = name; *c; c++)
        if(*c == '=')
            return 0;
    return 1;
}

int setenv(const char *name, const char *value, int overwrite) {
    if(!valid_name(name) || value == NULL)
        return -1;
    int len = strlen(name);
    int i = env_find(name, len);
    if(i >= 0 && !overwrite)
        return 0;
    char *s = (char *) malloc(len + strlen(value) + 2);
    if(s == NULL)
        return -1;
    strcpy(s, name);
    s[len] = '=';
    strcpy(s + len + 1, value);
    if(i >= 0) {
        environ[i] = s;
        return 0;
    }
    int n = env_count();
    if(!env_own || n + 2 > env_cap) {
        int cap = (n + 2) * 2;
        char **e = (char **) malloc(cap * sizeof(char *));
        if(e == NULL) {
            free(s);
            return -1;
        }
        for(int k = 0; k < n; k++)
            e[k] = environ[k];
        if(env_own)
            free(environ);
        environ = e;
        env_own = 1;
        env_cap = cap;
    }
    environ[n] = s;
    environ[n + 1] = NULL;
    return 0;
}

int unsetenv(const char *name) {
    if(!valid_name(name))
        return -1;
    int i = env_find(name, strlen(name));
    if(i < 0)
        return 0;
    for(; environ[i]; i++)
        environ[i] = environ[i + 1];
    return 0;
}
