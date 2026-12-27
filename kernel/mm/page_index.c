/*
 * The pages of the page cache by file and index (kernel/mm/pagecache.c)
 */

#include "page_index.h"
#include <mm/memory.h>
#include <shared/string.h>

#define BUCKET_BITS 10
#define BUCKETS (1 << BUCKET_BITS)
#define CHUNK 64                     // small: most files have a few pages
#define RECLAIM 32
struct pc_chunk {
    pc_file_t *owner;
    pc_chunk_t *next, **link;        // file's sparse list
    pc_chunk_t *hash_next;
    pc_chunk_t *older, *newer;       // circular eviction list
    uint64_t number;
    uint64_t seen, hot;              // pages used once, and again since the hand passed
    unsigned used, cursor;
    uint64_t pages[CHUNK];
};

static pc_file_t *files[BUCKETS];
static pc_chunk_t *hand, *chunks[BUCKETS];
static uint64_t generation;
static _Atomic uint64_t resident;

uint64_t pagecache_pages(void) {
    return resident;
}

static unsigned bucket(struct mount *m, uint64_t ino) {
    return ((ino ^ ((uintptr_t)m >> 4)) * 0x9e3779b97f4a7c15ULL) >> (64 - BUCKET_BITS);
}

pc_file_t *pc_lookup(pc_key_t *key) {
    for(pc_file_t *f = files[bucket(key->mnt, key->ino)]; f; f = f->hash_next)
        if(f->mnt == key->mnt && f->ino == key->ino)
            return f;
    return NULL;
}

static void unlink_chunk(pc_chunk_t *c) {
    pc_chunk_t **slot = &chunks[bucket(c->owner->mnt, c->number ^ c->owner->id)];
    while(*slot != c)
        slot = &(*slot)->hash_next;
    *slot = c->hash_next;
    *c->link = c->next;
    if(c->next)
        c->next->link = c->link;
    if(hand == c)
        hand = c->newer == c ? NULL : c->newer;
    c->older->newer = c->newer;
    c->newer->older = c->older;
    kfree(c);
}

// Nobody finds the file any more, its pages are still there
static void detach(pc_file_t *f) {
    pc_file_t **link = &files[bucket(f->mnt, f->ino)];
    while(*link != f)
        link = &(*link)->hash_next;
    *link = f->hash_next;
    f->dropped = 1;
}

pc_file_t *pc_drop_start(pc_key_t *key) {
    pc_file_t *f = pc_lookup(key);
    if(f)
        detach(f);
    return f;
}

pc_file_t *pc_drop_start_mount(struct mount *mnt) {
    for(int i = 0; i < BUCKETS; i++)
        for(pc_file_t *f = files[i]; f; f = f->hash_next)
            if(f->mnt == mnt) {
                detach(f);
                return f;
            }
    return NULL;
}

int pc_drop_some(pc_file_t *f) {
    void *batch[CHUNK];
    pc_chunk_t *c = f->chunks;
    if(c) {
        unsigned n = 0;
        for(unsigned i = 0; i < CHUNK; i++)
            if(c->pages[i])
                batch[n++] = (void *)c->pages[i];
        resident -= n;
        f->resident -= n;
        unlink_chunk(c);
        pmm_free_batch(batch, n);
    }
    if(f->chunks)
        return 1;
    kfree(f);
    return 0;
}

static void drop(pc_file_t *f) {
    detach(f);
    while(pc_drop_some(f)) {}
}

pc_file_t *pc_entry(pc_key_t *key, uint64_t size) {
    pc_file_t *f = pc_lookup(key);
    if(f && f->size == size)
        return f;
    if(f)
        drop(f);
    if(!size || !(f = kmalloc(sizeof(*f))))
        return NULL;
    unsigned b = bucket(key->mnt, key->ino);
    generation++;
    *f = (pc_file_t){.mnt = key->mnt, .ino = key->ino, .size = size,
                     .id = generation, .gen = generation, .hash_next = files[b]};
    return files[b] = f;
}

void pc_changed(pc_file_t *f) {
    f->gen = ++generation;
}

static pc_chunk_t *chunk(pc_file_t *f, uint64_t i) {
    unsigned b = bucket(f->mnt, (i / CHUNK) ^ f->id);
    for(pc_chunk_t *c = chunks[b]; c; c = c->hash_next)
        if(c->owner == f && c->number == i / CHUNK)
            return c;
    return NULL;
}

uint64_t pc_get(pc_file_t *f, uint64_t i) {
    pc_chunk_t *c = chunk(f, i);
    return c ? c->pages[i % CHUNK] : 0;
}

unsigned pc_take(pc_file_t *f, uint64_t i, void **pages, unsigned max) {
    unsigned n = 0;
    pc_chunk_t *c = NULL;
    for(; n < max; i++) {
        if(!c || i % CHUNK == 0)
            c = chunk(f, i);
        if(!c || !c->pages[i % CHUNK] || !pmm_ref((void *)c->pages[i % CHUNK]))
            break;
        uint64_t bit = 1ULL << (i % CHUNK);
        c->hot |= c->seen & bit;
        c->seen |= bit;
        pages[n++] = (void *)c->pages[i % CHUNK];
    }
    return n;
}

static pc_chunk_t *new_chunk(pc_file_t *f, uint64_t number) {
    pc_chunk_t *c = kmalloc(sizeof(*c));
    if(!c)
        return NULL;
    memset(c, 0, sizeof(*c));
    c->number = number;
    unsigned b = bucket(f->mnt, number ^ f->id);
    c->hash_next = chunks[b];
    chunks[b] = c;
    c->owner = f;
    c->link = &f->chunks;
    c->next = f->chunks;
    if(c->next)
        c->next->link = &c->next;
    f->chunks = c;
    if(!hand)
        hand = c->older = c->newer = c;
    else {
        c->older = hand->older;
        c->newer = hand;
        hand->older->newer = c;
        hand->older = c;
    }
    return c;
}

// The caller owns one reference. Another one only if the page can be published
int pc_store(pc_file_t *f, uint64_t i, uint64_t phys) {
    pc_chunk_t *c = chunk(f, i);
    if(!c && !(c = new_chunk(f, i / CHUNK)))
        return 0;
    if(!pmm_ref((void *)phys)) {
        if(!c->used)
            unlink_chunk(c);
        return 0;
    }
    uint64_t *slot = &c->pages[i % CHUNK];
    if(*slot) {
        pmm_free((void *)*slot);
    } else {
        uint64_t bit = 1ULL << (i % CHUNK);
        c->seen &= ~bit;
        c->hot &= ~bit;
        c->used++;
        f->resident++;
        resident++;
    }
    *slot = phys;
    return 1;
}

void pc_remove(pc_file_t *f, uint64_t i) {
    pc_chunk_t *c = chunk(f, i);
    if(!c || !c->pages[i % CHUNK])
        return;
    pmm_free((void *)c->pages[i % CHUNK]);
    c->pages[i % CHUNK] = 0;
    f->resident--;
    resident--;
    if(!--c->used)
        unlink_chunk(c);
}

// Bound both the eviction batch and time spent scanning pinned pages. A page that was
// used again since the hand passed it stays for one more round: reading a long file
// once doesn't push out what is used all the time
unsigned pc_shrink(uint64_t limit) {
    if(resident < limit)
        return 0;
    void *batch[RECLAIM];
    unsigned n = 0;
    for(unsigned scan = 0; hand && scan < 2048 && n < RECLAIM; scan++) {
        pc_chunk_t *c = hand;
        unsigned at = c->cursor++;
        uint64_t *slot = &c->pages[at];
        if(c->cursor == CHUNK) {
            c->cursor = 0;
            hand = c->newer;
        }
        if(!*slot || pmm_shared((void *)*slot))
            continue;
        if(c->hot & (1ULL << at)) {
            c->hot &= ~(1ULL << at);
            continue;
        }
        batch[n++] = (void *)*slot;
        *slot = 0;
        resident--;
        pc_file_t *f = c->owner;
        f->resident--;
        if(!--c->used)
            unlink_chunk(c);
        if(!f->resident && !f->dropped)
            drop(f);
    }
    pmm_free_batch(batch, n);
    return n;
}
