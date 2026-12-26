#ifndef PROC_FD_H
#define PROC_FD_H

#include <proc/proc.h>
#include <fs/vfs.h>

/*
 * The descriptor table of a process (process_t.files, fd_flags) under its
 * fd_lock: the threads of a process share it, so a slot is found and filled in
 * one step, and a file in use by a system call holds a reference of its own
 * (another thread's close can't free it under the call).
 */

// The file of fd with a reference taken (NULL: bad or empty fd); fd_put drops it
vfile_t *fd_get(process_t *p, int fd);
void fd_put(vfile_t *f);
// Puts f in the lowest free descriptor >= min. The descriptor, or -EMFILE (the
// caller still owns f then)
int fd_install(process_t *p, int min, vfile_t *f, int cloexec);
// Takes fd out of the table: its file (to vfs_close), NULL if it was empty
vfile_t *fd_remove(process_t *p, int fd);
// dup2: f goes to fd; returns the file that was there (to vfs_close) or NULL
vfile_t *fd_replace(process_t *p, int fd, vfile_t *f, int cloexec);
// fork: dst, that nobody sees yet, gets the descriptors of src (the same open files)
void fd_table_copy(process_t *dst, process_t *src);
// The file of fd of the current process for the running system call: the
// reference is dropped by fd_release_borrowed when the call ends
vfile_t *fd_borrow(int fd);
void fd_release_borrowed();

#endif
