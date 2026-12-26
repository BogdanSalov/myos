#ifndef PROC_HANDLE_FD_H
#define PROC_HANDLE_FD_H

#include <types.h>

/*
 * The fd <-> handle bridge (kernel/proc/handle_fd.c): an H_TYPE_FD object is an
 * open file (vfile_t); its signals are the file's poll state
 */

// h_from_fd(fd, rights) -> h: the fd stays open, both share the open file
uint64_t sys_h_from_fd(uint64_t fd, uint64_t rights);
// fd_from_h(h, flags) -> fd (flags: O_CLOEXEC); the handle stays
uint64_t sys_fd_from_h(uint64_t h, uint64_t flags);

#endif
