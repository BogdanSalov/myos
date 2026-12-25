#ifndef MYOS_PATHS_H
#define MYOS_PATHS_H

/*
 * Where programs are on the root disk, for the kernel and the programs (not
 * paths.h: musl has a header of that name)
 */

// PATH when the environment has none. The other disks have the same directories
// in /mnt/<disk>
#define MYOS_PATH       "/apps/core:/apps"
#define MYOS_SH         "/apps/sh"

#endif
