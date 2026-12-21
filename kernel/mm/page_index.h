#ifndef PAGE_INDEX_H
#define PAGE_INDEX_H
#include <mm/pagecache.h>

// All operations run under pc_lock. An unpopulated chunk consumes no slots.
typedef struct pc_chunk pc_chunk_t;
typedef struct pc_file {
    struct mount *mnt;
    uint64_t ino, size, gen, resident;
    pc_chunk_t *chunks;
    struct pc_file *hash_next;
} pc_file_t;

pc_file_t *pc_lookup(pc_key_t *key);
pc_file_t *pc_entry(pc_key_t *key, uint64_t size);
uint64_t pc_get(pc_file_t *f, uint64_t index);
int pc_store(pc_file_t *f, uint64_t index, uint64_t phys);
void pc_drop(pc_file_t *f);
void pc_drop_mount(struct mount *mnt);
void pc_shrink(uint64_t limit);
#endif
