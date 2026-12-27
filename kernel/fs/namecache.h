#ifndef NAMECACHE_H
#define NAMECACHE_H

#include <fs/vfs.h>

/*
 * Name cache (kernel/fs/namecache.c), called by the VFS with the mount lock held.
 * An entry keeps its directory and what the name leads to in memory (a reference of
 * both), so before anything asks how many references a vnode has: names_forget
 */

// The driver's lookup of name in dir, through the cache if the filesystem has
// FS_NAME_CACHE: 0 and a referenced vnode, or -errno
int names_lookup(vnode_t *dir, const char *name, vnode_t **out);
// dir got the name: it leads to vn (NULL: not known here)
void names_added(vnode_t *dir, const char *name, vnode_t *vn);
// Every name that leads to vn, and those in it if it is a directory (deleted, renamed)
void names_forget(vnode_t *vn);
void names_forget_mount(mount_t *m);

#endif
