#ifndef WEB_ARENA_H
#define WEB_ARENA_H
#include <stddef.h>
#include <stdint.h>
/* Memory freed all at once: a parsed sheet, a styled document, a layout.
 * Allocations are zeroed. After a failure `failed` stays set and every later
 * call returns NULL, so a caller can check once at the end. */
typedef struct web_arena_chunk web_arena_chunk_t;
typedef struct { web_arena_chunk_t *chunks; size_t used,limit; int failed; unsigned serial; } web_arena_t; /* serial: of its contents, never the same again after web_arena_free(), unlike its address */
void *web_arena_alloc(web_arena_t *,size_t);
char *web_arena_strndup(web_arena_t *,const char *,size_t);
void web_arena_free(web_arena_t *);
#define WEB_NEW(arena,type) ((type *)web_arena_alloc((arena),sizeof(type)))
#define WEB_NEW_N(arena,type,n) ((type *)web_arena_alloc((arena),sizeof(type)*(size_t)(n)))

/* A growing array on the heap: web_grow(&v,&cap,need,sizeof(*v)) is 0 on success. */
int web_grow(void *array,size_t *capacity,size_t need,size_t size);
#define WEB_GROW(v,cap,need) web_grow(&(v),&(cap),(need),sizeof(*(v)))
uint32_t web_hash(const char *,size_t);
/* ASCII case is ignored. */
uint32_t web_hash_lower(const char *,size_t);

/* Pointer -> pointer. */
typedef struct { const void **keys; void **values; size_t count,capacity; } web_map_t;
void *web_map_get(const web_map_t *,const void *key);
int web_map_set(web_map_t *,const void *key,void *value);
void web_map_free(web_map_t *);
#endif
