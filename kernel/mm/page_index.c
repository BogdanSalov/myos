#include "page_index.h"
#include <mm/memory.h>
#include <shared/string.h>

#define BUCKETS 256
#define CHUNK 512
#define RECLAIM 32
struct pc_chunk {
    pc_file_t *owner;
    pc_chunk_t *next, **link;        // file's sparse list
    pc_chunk_t *hash_next;
    pc_chunk_t *older, *newer;       // circular eviction list
    uint64_t number;
    unsigned length, used, cursor;
    uint64_t pages[];
};

static pc_file_t *files[BUCKETS];
static pc_chunk_t *hand, *chunks[BUCKETS];
static uint64_t generation;
static _Atomic uint64_t resident;

uint64_t pagecache_pages(void) {
    return resident;
}

static unsigned bucket(struct mount *m, uint64_t ino) {
    return ((ino ^ ((uintptr_t)m >> 4)) * 0x9e3779b97f4a7c15ULL) >> 56;
}

pc_file_t *pc_lookup(pc_key_t *key) {
    for(pc_file_t *f = files[bucket(key->mnt, key->ino)]; f; f = f->hash_next)
        if(f->mnt == key->mnt && f->ino == key->ino)
            return f;
    return NULL;
}

static void unlink_chunk(pc_chunk_t *c) {
    pc_chunk_t **slot = &chunks[bucket(c->owner->mnt, c->number ^ c->owner->gen)];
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

void pc_drop(pc_file_t *f) {
    pc_file_t **link = &files[bucket(f->mnt, f->ino)];
    while(*link != f)
        link = &(*link)->hash_next;
    *link = f->hash_next;
    resident -= f->resident;
    void *batch[PMM_BATCH];
    unsigned n = 0;
    while(f->chunks) {
        pc_chunk_t *c = f->chunks;
        for(unsigned i = 0; i < c->length; i++) {
            if(!c->pages[i])
                continue;
            batch[n++] = (void *)c->pages[i];
            if(n == PMM_BATCH) {
                pmm_free_batch(batch, n);
                n = 0;
            }
        }
        unlink_chunk(c);
    }
    pmm_free_batch(batch, n);
    kfree(f);
}

void pc_drop_mount(struct mount *mnt) {
    for(int i = 0; i < BUCKETS; i++) {
        pc_file_t *next;
        for(pc_file_t *f = files[i]; f; f = next) {
            next = f->hash_next;
            if(f->mnt == mnt)
                pc_drop(f);
        }
    }
}

pc_file_t *pc_entry(pc_key_t *key, uint64_t size) {
    pc_file_t *f = pc_lookup(key);
    if(f && f->size == size)
        return f;
    if(f)
        pc_drop(f);
    if(!size || !(f = kmalloc(sizeof(*f))))
        return NULL;
    unsigned b = bucket(key->mnt, key->ino);
    *f = (pc_file_t){.mnt = key->mnt, .ino = key->ino, .size = size,
                     .gen = ++generation, .hash_next = files[b]};
    return files[b] = f;
}

static pc_chunk_t *chunk(pc_file_t *f, uint64_t i) {
    unsigned b = bucket(f->mnt, (i / CHUNK) ^ f->gen);
    for(pc_chunk_t *c = chunks[b]; c; c = c->hash_next)
        if(c->owner == f && c->number == i / CHUNK)
            return c;
    return NULL;
}

uint64_t pc_get(pc_file_t *f, uint64_t i) {
    if(i > (f->size - 1) / PAGE_SIZE)
        return 0;
    pc_chunk_t *c = chunk(f, i);
    return c ? c->pages[i % CHUNK] : 0;
}

// Caller owns one reference. Acquire another only if we can publish the page.
int pc_store(pc_file_t *f, uint64_t i, uint64_t phys) {
    if(i > (f->size - 1) / PAGE_SIZE)
        return 0;
    pc_chunk_t *c = chunk(f, i);
    if(!c) {
        uint64_t left = 1 + (f->size - 1) / PAGE_SIZE - (i / CHUNK) * CHUNK;
        unsigned n = left < CHUNK ? left : CHUNK;
        size_t bytes = sizeof(*c) + n * sizeof(uint64_t);
        c = kmalloc(bytes);
        if(!c)
            return 0;
        memset(c, 0, bytes);
        c->number = i / CHUNK;
        unsigned b = bucket(f->mnt, c->number ^ f->gen);
        c->hash_next = chunks[b];
        chunks[b] = c;
        c->length = n;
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
    }
    if(c->pages[i % CHUNK] || !pmm_ref((void *)phys)) {
        if(!c->used)
            unlink_chunk(c);
        return 0;
    }
    c->pages[i % CHUNK] = phys;
    c->used++;
    f->resident++;
    resident++;
    return 1;
}

// Bound both the eviction batch and time spent scanning pinned pages.
void pc_shrink(uint64_t limit) {
    if(resident < limit)
        return;
    void *batch[RECLAIM];
    unsigned n = 0;
    for(unsigned scan = 0; hand && scan < CHUNK * 4 && n < RECLAIM; scan++) {
        pc_chunk_t *c = hand;
        uint64_t *slot = &c->pages[c->cursor++];
        if(c->cursor == c->length) {
            c->cursor = 0;
            hand = c->newer;
        }
        if(!*slot || pmm_shared((void *)*slot))
            continue;
        batch[n++] = (void *)*slot;
        *slot = 0;
        resident--;
        pc_file_t *f = c->owner;
        f->resident--;
        if(!--c->used)
            unlink_chunk(c);
        if(!f->resident)
            pc_drop(f);
    }
    pmm_free_batch(batch, n);
}
