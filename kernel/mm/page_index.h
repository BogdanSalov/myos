#ifndef PAGE_INDEX_H
#define PAGE_INDEX_H
#include <mm/pagecache.h>

// All operations run under pc_lock. An unpopulated chunk consumes no slots.
typedef struct pc_chunk pc_chunk_t;
typedef struct pc_file {
    struct mount *mnt;
    uint64_t ino, size, resident;
    uint64_t id;                // never changes, never used again
    uint64_t gen;               // changes with the contents (pc_changed)
    int dropped;                // not found any more, pc_drop_some frees it
    pc_chunk_t *chunks;
    struct pc_file *hash_next;
} pc_file_t;

pc_file_t *pc_lookup(pc_key_t *key);
// The file, made if missing or if it has another size
pc_file_t *pc_entry(pc_key_t *key, uint64_t size);
void pc_changed(pc_file_t *f);
uint64_t pc_get(pc_file_t *f, uint64_t index);
// The pages from index that are there one after the other, at most max. A reference of each
unsigned pc_take(pc_file_t *f, uint64_t index, void **pages, unsigned max);
int pc_store(pc_file_t *f, uint64_t index, uint64_t phys);      // instead of what was there
void pc_remove(pc_file_t *f, uint64_t index);
/*
 * Dropping a file: after the start nobody finds it, then its pages go in steps
 * (pc_drop_some until it gives 0), so that the lock isn't held for all of a big one
 */
pc_file_t *pc_drop_start(pc_key_t *key);
pc_file_t *pc_drop_start_mount(struct mount *mnt);
int pc_drop_some(pc_file_t *f);
unsigned pc_shrink(uint64_t limit);     // some pages less if there are so many: how many
#endif
