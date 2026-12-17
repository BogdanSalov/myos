
/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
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
