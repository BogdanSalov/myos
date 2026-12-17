#ifndef FS_PTY_H
#define FS_PTY_H

#include <fs/vfs.h>
#include <proc/proc.h>

// Pseudo-terminals (kernel/fs/pty.c): /dev/ptmx and /dev/pts/N
#define PTY_MAX 16

void pty_register();                // /dev/ptmx (devfs_init)
void pty_init();                    // mounts /dev/pts
int pty_is(vfile_t *f);             // either end of a pseudo-terminal
int pty_slave_is(vfile_t *f);       // a /dev/pts/N open

#endif
