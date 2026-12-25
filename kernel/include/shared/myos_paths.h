#ifndef MYOS_PATHS_H
#define MYOS_PATHS_H

/*
 * Where programs are on the root disk, for the kernel and the programs (not
 * paths.h: musl has a header of that name)
 */

// PATH when the environment has none. The other disks have the same directories
// in /mnt/<disk>. No name is in two of them, so the order is only for speed: commands
// first. A program in /apps has a directory of its own, /apps/term/term: MyOS
// programs find it by its name (find_program of libmyos), execvp doesn't
#define MYOS_PATH       "/system/bin:/apps:/system/core:/system/services:/system/tests"
#define MYOS_SH         "/system/bin/sh"

#endif
