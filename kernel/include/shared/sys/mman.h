#ifndef SYS_MMAN_H
#define SYS_MMAN_H

#include <types.h>

/*
 * Memory mappings (shared with the kernel: kernel/mm/mmap.c)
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
#define PROT_EXEC       4       // executable pages have NX cleared when supported

#define MAP_SHARED      0x01
#define MAP_PRIVATE     0x02
#define MAP_FIXED       0x10    // exactly at addr (replaces what was there)
#define MAP_ANONYMOUS   0x20    // no file: fd is ignored (pass -1)
#define MAP_ANON        MAP_ANONYMOUS
// Linux hints the kernel accepts and ignores (pages always come on demand)
#define MAP_GROWSDOWN   0x0100
#define MAP_DENYWRITE   0x0800
#define MAP_EXECUTABLE  0x1000
#define MAP_LOCKED      0x2000
#define MAP_NORESERVE   0x4000
#define MAP_POPULATE    0x8000
#define MAP_NONBLOCK    0x10000
#define MAP_STACK       0x20000
#define MAP_HUGETLB     0x40000
#define MAP_FIXED_NOREPLACE 0x100000    // at addr or EEXIST (never elsewhere)

// madvise advice (Linux values)
#define MADV_NORMAL     0
#define MADV_RANDOM     1
#define MADV_SEQUENTIAL 2
#define MADV_WILLNEED   3
#define MADV_DONTNEED   4       // not supported (EINVAL): would have to zero the pages
#define MADV_FREE       8       // accepted: the pages stay as they are

// mremap flags
#define MREMAP_MAYMOVE  1
#define MREMAP_FIXED    2

#define MAP_FAILED      ((void *) -1)

// msync flags (both write the dirty pages back now)
#define MS_ASYNC        1
#define MS_INVALIDATE   2
#define MS_SYNC         4

// memfd_create flags (MFD_ALLOW_SEALING accepted, no seals are kept)
#define MFD_CLOEXEC         1
#define MFD_ALLOW_SEALING   2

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
