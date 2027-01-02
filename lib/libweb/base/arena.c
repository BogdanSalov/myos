/* Arena, growing array and pointer map. Interface: arena.h. */
#include "arena.h"
#include <stdlib.h>
#include <string.h>

#define CHUNK (64u*1024u)
struct web_arena_chunk {web_arena_chunk_t *next;size_t used,size;};
#define HEADER ((sizeof(web_arena_chunk_t)+15)&~(size_t)15)

void *web_arena_alloc(web_arena_t *a,size_t n){
    if(a->failed)return NULL;
    n=(n+15)&~(size_t)15;
    if(!n)n=16;
    web_arena_chunk_t *c=a->chunks;
    if(!c||c->size-c->used<n){
        size_t size=n>CHUNK/4?n:CHUNK;
        if((a->limit&&a->used+size>a->limit)||!(c=calloc(1,HEADER+size))){a->failed=1;return NULL;}
        c->size=size;a->used+=size;
        if(!a->chunks){static unsigned last;a->serial=__atomic_add_fetch(&last,1,__ATOMIC_RELAXED);}
        /* A large block gets its own chunk behind the current one. */
        if(size!=CHUNK&&a->chunks){c->next=a->chunks->next;a->chunks->next=c;}
        else{c->next=a->chunks;a->chunks=c;}
    }
    void *p=(char *)c+HEADER+c->used;c->used+=n;return p;
}
char *web_arena_strndup(web_arena_t *a,const char *s,size_t n){
    char *p=web_arena_alloc(a,n+1);if(p)memcpy(p,s,n);return p;
}
void web_arena_free(web_arena_t *a){
    while(a->chunks){web_arena_chunk_t *c=a->chunks;a->chunks=c->next;free(c);}
    a->used=0;a->failed=0;a->serial=0;
}
int web_grow(void *array,size_t *capacity,size_t need,size_t size){
    if(need<=*capacity)return 0;
    size_t n=*capacity?*capacity*2:16;if(n<need)n=need;
    void *old;memcpy(&old,array,sizeof(old));
    void *p=realloc(old,n*size);if(!p)return -1;
    memcpy(array,&p,sizeof(p));*capacity=n;return 0;
}
uint32_t web_hash(const char *s,size_t n){
    uint32_t h=2166136261u;for(size_t i=0;i<n;i++)h=(h^(unsigned char)s[i])*16777619u;return h;
}
uint32_t web_hash_lower(const char *s,size_t n){
    uint32_t h=2166136261u;
    for(size_t i=0;i<n;i++){unsigned char c=(unsigned char)s[i];if(c>='A'&&c<='Z')c+=32;h=(h^c)*16777619u;}
    return h;
}
static size_t slot(const web_map_t *m,const void *key){
    uint64_t h=(uint64_t)(uintptr_t)key*0x9e3779b97f4a7c15ull;size_t i=(size_t)(h>>32)&(m->capacity-1);
    while(m->keys[i]&&m->keys[i]!=key)i=(i+1)&(m->capacity-1);
    return i;
}
void *web_map_get(const web_map_t *m,const void *key){
    return m->capacity&&key?m->values[slot(m,key)]:NULL;
}
int web_map_set(web_map_t *m,const void *key,void *value){
    if(!key)return -1;
    if((m->count+1)*4>m->capacity*3){
        web_map_t next={.capacity=m->capacity?m->capacity*2:64};
        next.keys=calloc(next.capacity,sizeof(*next.keys));next.values=calloc(next.capacity,sizeof(*next.values));
        if(!next.keys||!next.values){free(next.keys);free(next.values);return -1;}
        for(size_t i=0;i<m->capacity;i++)if(m->keys[i]){size_t k=slot(&next,m->keys[i]);next.keys[k]=m->keys[i];next.values[k]=m->values[i];}
        next.count=m->count;free(m->keys);free(m->values);*m=next;
    }
    size_t i=slot(m,key);
    if(!m->keys[i]){m->keys[i]=key;m->count++;}
    m->values[i]=value;return 0;
}
void web_map_free(web_map_t *m){free(m->keys);free(m->values);*m=(web_map_t){0};}
