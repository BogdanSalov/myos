#ifndef SYS_MMAN_H
#define SYS_MMAN_H

#include "../../types.h"

/*
 * Memory mappings (shared with the kernel: mm/mmap.c)
 *
 *  MAP_PRIVATE | MAP_ANONYMOUS   zeroed memory of the process, pages given on the
 *                                first touch; fork shares them copy-on-write
 *  MAP_SHARED | MAP_ANONYMOUS    memory shared with the children (fork): writes
 *                                are seen by all of them
 *  MAP_PRIVATE + fd              a copy of the file (read when mapped)
 *  MAP_SHARED + fd               the file: writes go back to it on msync, munmap
 *                                and exit (only the pages that were written)
 *  MAP_SHARED + device fd        device memory (/dev/fb: the framebuffer)
 *
 * Mappings live between 16 TB and 127 TB of the address space; addresses and
 * offsets are multiples of 4096 (lengths are rounded up). The mappings are kept by
 * fork, removed by exec and exit. mmap returns MAP_FAILED (and errno) on error
 */

#define PROT_NONE       0
#define PROT_READ       1
#define PROT_WRITE      2
#define PROT_EXEC       4       // accepted (no NX bit: readable memory can run)

#define MAP_SHARED      0x01
#define MAP_PRIVATE     0x02
#define MAP_FIXED       0x10    // exactly at addr (replaces what was there)
#define MAP_ANONYMOUS   0x20    // no file: fd is ignored (pass -1)
#define MAP_ANON        MAP_ANONYMOUS

#define MAP_FAILED      ((void *) -1)

// msync flags (both write the dirty pages back now)
#define MS_ASYNC        1
#define MS_INVALIDATE   2
#define MS_SYNC         4

// memfd_create flags
#define MFD_CLOEXEC     1

#ifndef __MYOS_KERNEL__
void *mmap(void *addr, size_t len, int prot, int flags, int fd, long offset);
int munmap(void *addr, size_t len);
int mprotect(void *addr, size_t len, int prot);
int msync(void *addr, size_t len, int flags);
// Shared memory: files in /dev/shm (tmpfs). MAP_SHARED of them maps the same
// pages in every process: ftruncate to the size first, then mmap
int shm_open(const char *name, int oflag, int mode);   // "/name", O_CREAT | O_RDWR...
int shm_unlink(const char *name);
// A file in memory with no name: share it by sending the descriptor (sys/socket.h)
int memfd_create(const char *name, unsigned int flags);
#endif

#endif
