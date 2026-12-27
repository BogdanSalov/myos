/*
 * Name cache: which file a name in a directory is (kernel/fs/namecache.h)
 *
 * Each step of a path asked the filesystem: it searched the directory and made the vnode
 * and its inode anew, as nothing kept them between two calls. Here the last NAMES_MAX
 * names of a mount stay, with their vnodes, also names that don't exist (a program looks
 * for its libraries in several places). Everything is protected by the mount lock.
 *
 * A new name in a directory makes its missing ones uncertain, not only the same one: on
 * FAT one file has several spellings. names_gen of the directory counts them; an entry of
 * a missing name with an older number doesn't count.
 */

#include "namecache.h"
#include <mm/kheap.h>
#include <shared/string.h>
#include <shared/errno.h>

#define BUCKETS     512
#define NAMES_MAX   1024        // of one mount

typedef struct name_entry {
    vnode_t *dir;
    vnode_t *vn;                            // NULL: there is no such name
    uint32_t hash, gen;
    struct name_entry *hash_next;
    struct name_entry *prev, *next;         // of the mount, the one used last first
    struct name_entry *dir_next, **dir_link;    // the names in dir
    struct name_entry *vn_next, **vn_link;      // the names of vn
    char name[];
} name_entry_t;

struct name_cache {
    name_entry_t *hash[BUCKETS];
    name_entry_t *first, *last;
    int count;
};

static uint32_t hash_of(vnode_t *dir, const char *name) {
    uint32_t h = 2166136261u ^ (uint32_t) ((uintptr_t) dir >> 4);
    for(; *name; name++)
        h = (h ^ (uint8_t) *name) * 16777619u;
    return h ^ h >> 15;
}

static void unlink_order(struct name_cache *c, name_entry_t *e) {
    if(e->prev)
        e->prev->next = e->next;
    else
        c->first = e->next;
    if(e->next)
        e->next->prev = e->prev;
    else
        c->last = e->prev;
}

static void link_first(struct name_cache *c, name_entry_t *e) {
    e->prev = NULL;
    e->next = c->first;
    if(c->first)
        c->first->prev = e;
    else
        c->last = e;
    c->first = e;
}

static void link_vnode(name_entry_t *e, vnode_t *vn) {
    e->vn = vn;
    if(vn == NULL)
        return;
    vnode_ref(vn);
    e->vn_next = vn->names;
    if(e->vn_next)
        e->vn_next->vn_link = &e->vn_next;
    e->vn_link = &vn->names;
    vn->names = e;
}

static void unlink_vnode(name_entry_t *e) {
    if(e->vn == NULL)
        return;
    *e->vn_link = e->vn_next;
    if(e->vn_next)
        e->vn_next->vn_link = e->vn_link;
    vnode_t *vn = e->vn;
    e->vn = NULL;
    vnode_put(vn);
}

static void remove_entry(struct name_cache *c, name_entry_t *e) {
    name_entry_t **slot = &c->hash[e->hash % BUCKETS];
    while(*slot != e)
        slot = &(*slot)->hash_next;
    *slot = e->hash_next;
    unlink_order(c, e);
    *e->dir_link = e->dir_next;
    if(e->dir_next)
        e->dir_next->dir_link = e->dir_link;
    c->count--;
    vnode_t *dir = e->dir;
    unlink_vnode(e);
    kfree(e);
    vnode_put(dir);
}

static struct name_cache *cache_of(vnode_t *dir) {
    mount_t *m = dir->mnt;
    if(!(m->type->flags & FS_NAME_CACHE))
        return NULL;
    if(m->names == NULL && (m->names = kmalloc(sizeof(struct name_cache))) != NULL)
        memset(m->names, 0, sizeof(struct name_cache));
    return m->names;
}

static name_entry_t *find(struct name_cache *c, vnode_t *dir, const char *name, uint32_t hash) {
    name_entry_t *e = c->hash[hash % BUCKETS];
    while(e && (e->hash != hash || e->dir != dir || strcmp(e->name, name) != 0))
        e = e->hash_next;
    return e;
}

// The name leads to vn (NULL: it doesn't exist). Without memory it isn't kept
static void put(struct name_cache *c, vnode_t *dir, const char *name, uint32_t hash, vnode_t *vn) {
    name_entry_t *e = find(c, dir, name, hash);
    if(e) {
        unlink_vnode(e);
    } else {
        if(c->count >= NAMES_MAX)
            remove_entry(c, c->last);
        size_t len = strlen(name) + 1;
        if((e = kmalloc(sizeof(*e) + len)) == NULL)
            return;
        memset(e, 0, sizeof(*e));
        memcpy(e->name, name, len);
        e->hash = hash;
        e->dir = dir;
        vnode_ref(dir);
        e->hash_next = c->hash[hash % BUCKETS];
        c->hash[hash % BUCKETS] = e;
        e->dir_next = dir->entries;
        if(e->dir_next)
            e->dir_next->dir_link = &e->dir_next;
        e->dir_link = &dir->entries;
        dir->entries = e;
        link_first(c, e);
        c->count++;
    }
    e->gen = dir->names_gen;
    link_vnode(e, vn);
}

int names_lookup(vnode_t *dir, const char *name, vnode_t **out) {
    struct name_cache *c = cache_of(dir);
    if(c == NULL)
        return dir->ops->lookup(dir, name, out);
    uint32_t hash = hash_of(dir, name);
    name_entry_t *e = find(c, dir, name, hash);
    if(e && (e->vn || e->gen == dir->names_gen)) {
        if(c->first != e) {
            unlink_order(c, e);
            link_first(c, e);
        }
        if(e->vn == NULL)
            return VFS_ENOENT;
        vnode_ref(e->vn);
        *out = e->vn;
        return VFS_OK;
    }
    int r = dir->ops->lookup(dir, name, out);
    if((r == VFS_OK || r == VFS_ENOENT) && !dir->removed)
        put(c, dir, name, hash, r == VFS_OK ? *out : NULL);
    return r;
}

void names_added(vnode_t *dir, const char *name, vnode_t *vn) {
    struct name_cache *c = cache_of(dir);
    dir->names_gen++;
    if(c && vn)
        put(c, dir, name, hash_of(dir, name), vn);
}

void names_forget(vnode_t *vn) {
    struct name_cache *c = vn ? vn->mnt->names : NULL;
    if(c == NULL)
        return;
    vnode_ref(vn);              // the entries may hold the last ones
    while(vn->names)
        remove_entry(c, vn->names);
    while(vn->entries)
        remove_entry(c, vn->entries);
    vnode_put(vn);
}

void names_forget_mount(mount_t *m) {
    struct name_cache *c = m->names;
    if(c == NULL)
        return;
    while(c->last)
        remove_entry(c, c->last);
    m->names = NULL;
    kfree(c);
}
