/*
 * Pipes (kernel/fs/pipe.c)
 */

#ifndef PIPE_H
#define PIPE_H

#include <fs/vfs.h>

// A new pipe: *rd is the read end, *wr the write end. 0 or a negative error
int pipe_create(vfile_t **rd, vfile_t **wr);

#endif
