/*
 * Files in memory (kernel/fs/tmpfs.c)
 */

#ifndef TMPFS_H
#define TMPFS_H

#include <fs/vfs.h>

extern fs_type_t tmpfs_type;

// Mounts a tmpfs on /tmp
void tmpfs_init();

#endif
