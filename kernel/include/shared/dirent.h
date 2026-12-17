#ifndef DIRENT_H
#define DIRENT_H

#include "sys/types.h"

/*
 * Directories (lib/libc/fs.c over getdents64)
 *
 *   DIR *d = opendir("/tmp");
 *   struct dirent *e;
 *   while((e = readdir(d)) != NULL)
 *       printf("%s\n", e->d_name);
 *   closedir(d);
 *
 * Every directory starts with "." and "..". d_type tells the type without a
 * stat (DT_DIR, DT_REG, DT_CHR...). "/" also lists the mount points (/proc,
 * /dev, /tmp, /mnt) and /mnt the disks.
 */

#define DT_UNKNOWN  0
#define DT_FIFO     1
#define DT_CHR      2
#define DT_DIR      4
#define DT_BLK      6
#define DT_REG      8
#define DT_LNK      10
#define DT_SOCK     12

// The record of getdents64 (Linux): d_reclen bytes, a multiple of 8
struct linux_dirent64 {
    ino_t d_ino;
    off_t d_off;                // position of the next entry (lseek / seekdir)
    unsigned short d_reclen;
    unsigned char d_type;
    char d_name[];
};

#ifndef __MYOS_KERNEL__
struct dirent {
    ino_t d_ino;
    off_t d_off;
    unsigned short d_reclen;
    unsigned char d_type;
    char d_name[256];
};

typedef struct __dir DIR;

DIR *opendir(const char *path);
DIR *fdopendir(int fd);                 // takes the descriptor (closedir closes it)
struct dirent *readdir(DIR *d);         // NULL at the end (errno unchanged) or on error
int closedir(DIR *d);
void rewinddir(DIR *d);
long telldir(DIR *d);
void seekdir(DIR *d, long pos);
int dirfd(DIR *d);
// Raw records: bytes filled (0 at the end), -1 and errno on error
long getdents64(int fd, void *buf, unsigned long size);
#endif

#endif
