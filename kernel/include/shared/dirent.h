#ifndef DIRENT_H
#define DIRENT_H

#include "sys/types.h"

/*
 * Reading directories (getdents64). Every directory starts with "." and "..".
 * d_type tells the type without a stat (DT_DIR, DT_REG, DT_CHR...). "/" also
 * lists the mount points (/proc, /dev, /tmp, /mnt) and /mnt the disks.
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

#endif
