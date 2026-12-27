/*
 * Kernel information as text files (kernel/fs/procfs.c)
 */

#ifndef PROCFS_H
#define PROCFS_H

#include <fs/vfs.h>

extern fs_type_t procfs_type;

// Mounts procfs on /proc
void procfs_init();

#endif
