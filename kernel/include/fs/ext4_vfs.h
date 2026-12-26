#ifndef EXT4_VFS_H
#define EXT4_VFS_H

#include <drivers/partition.h>

/*
 * ext4 volumes in the VFS (the filesystem itself: kernel/fs/ext4/)
 */

// uuid: 16 bytes or NULL. 1 if there is ext4 on v
int ext4_volume_probe(const volume_t *v, uint8_t *uuid);

// replay: a journal that another system left is written back too. Without it
// such a volume is read only and stays as it is (that system may be hibernated)
int ext4_mount_volume(const char *path, const volume_t *v, int replay);
// The mount at path is one that only waits for that
int ext4_wants_replay(const char *path);

// Unmounts what is mounted from dev (pulled out). Returns how many stay in use
int ext4_unmount_device(device_t *dev);

#endif
