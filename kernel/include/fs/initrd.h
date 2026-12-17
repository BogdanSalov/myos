#ifndef INITRD_H
#define INITRD_H

/*
 * The archive of the programs provided by the loader: a tar
 * (ustar) file unpacked into the tmpfs root, so that the system runs from memory
 * when the kernel can't read the disk it was booted from (a USB flash drive:
 * there is no USB driver). See kernel/fs/initrd.c
 */

// After pmm_init/vmm_init, before the kernel heap: moves the archive out of the
// first 8MB (where the heap goes) if the loader placed it there
void initrd_early();

// 1 if the loader supplied an archive (not unpacked yet)
int initrd_present();

// Unpacks the archive into the directory dir ("/") and frees its memory (dir NULL:
// only frees it). Returns the number of files, -1 if it isn't a tar archive
int initrd_unpack(const char *dir);

#endif
