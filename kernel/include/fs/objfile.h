#ifndef FS_OBJFILE_H
#define FS_OBJFILE_H

#include <fs/vfs.h>
#include <proc/kobject.h>

/*
 * Kernel objects as file descriptors (kernel/fs/objfile.c), for the Linux
 * interfaces that are descriptors: epoll is a port, timerfd a timer, eventfd a counter.
 * The file counts as a handle to the object; poll shows the object's signals.
 */

// A file for o (which takes its own reference) in the lowest free descriptor
// of the caller. fops: read, write; the rest from OBJFILE_OPS. flags: O_NONBLOCK, O_CLOEXEC.
// tag: a number for fops (objfile_tag). The descriptor or -errno
int objfile_install(kobject_t *o, const file_ops_t *fops, int tag, int flags);
// The object behind f, NULL if f is another kind of file
kobject_t *objfile_object(vfile_t *f);
int objfile_tag(vfile_t *f);
// objfile_object if f was made with fops, else NULL
kobject_t *objfile_get(vfile_t *f, const file_ops_t *fops);

int objfile_poll(vfile_t *f);
sigsrc_t *objfile_source(vfile_t *f);
void objfile_released(vfile_t *f);

#define OBJFILE_OPS     .poll = objfile_poll, .source = objfile_source, .released = objfile_released, .stream = 1

#endif
