/*
 * Devices as files (kernel/fs/devfs.c)
 */

#ifndef DEVFS_H
#define DEVFS_H

#include <fs/vfs.h>

extern fs_type_t devfs_type;

// Mounts devfs on /dev (null, zero, tty, the disks, pci/, acpi/)
void devfs_init();

/*
 * Adds /dev/<name>: its file operations get priv in f->vn->priv; size is shown by
 * ls and stat (0 for character devices). Returns 0 or a negative error
 */
int devfs_register(const char *name, const file_ops_t *ops, uint64_t size, void *priv);

struct device;
// /dev/<disk name>: the sectors of a block device, read only
int devfs_register_disk(struct device *dev);
// st_mode of a vnode of /dev (S_IFCHR, S_IFBLK for disks...)
uint32_t devfs_mode(vnode_t *vn);

#endif
