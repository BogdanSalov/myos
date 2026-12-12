/*
 * The archive of the programs given by GRUB (module2), unpacked into tmpfs
 *
 * grub.cfg:   multiboot2 /boot/kernel.bin
 *             module2 /boot/apps.tar
 *
 * apps.tar (made by the Makefile: build/apps.tar) holds /apps, /apps/core and
 * /config, the same tree as the disks. With it the root filesystem is a tmpfs filled
 * from the archive (fs/mount_boot.c), like Linux with an initramfs: the system
 * doesn't need to read the disk it was booted from (USB flash drives: no USB driver
 * yet). The disks the kernel can read are still mounted on /mnt/<name>.
 * Without the module2 line, or with root=<disk> on the command line, nothing changes.
 *
 * GRUB often puts the module right after the kernel image, inside the first 8MB
 * where the kernel heap grows: initrd_early copies it above before the heap starts.
 *
 * Format: ustar, 512 byte headers; directories (type '5') and regular files
 * ('0' or 0) are created, anything else is skipped. Names with ".." are refused.
 */

#include <fs/initrd.h>
#include <fs/vfs.h>
#include <multiboot.h>
#include <mm/mm.h>
#include <lib/string.h>
#include <kmsg.h>

#define TAR_BLOCK 512

typedef struct tar_header {
    char name[100];
    char mode[8];
    char uid[8];
    char gid[8];
    char size[12];
    char mtime[12];
    char chksum[8];
    char typeflag;
    char linkname[100];
    char magic[6];          // "ustar"
    char version[2];
    char uname[32];
    char gname[32];
    char devmajor[8];
    char devminor[8];
    char prefix[155];
    char pad[12];
} __attribute__((__packed__)) tar_header_t;

static uint64_t octal(const char *s, int len) {
    uint64_t v = 0;
    for(int i = 0; i < len && s[i] >= '0' && s[i] <= '7'; i++)
        v = v * 8 + (s[i] - '0');
    return v;
}

void initrd_early() {
    boot_info_t *bi = get_boot_info();
    if(bi->mod_count > 1)
        printk(KERN_WARNING "initrd: %u GRUB modules, only the first one is used\n", bi->mod_count);
    if(bi->mod_end <= bi->mod_start)
        return;
    if(bi->mod_end > HHDM_SIZE) {
        printk(KERN_ERR "initrd: the archive is above 4GB, ignored\n");
        bi->mod_start = bi->mod_end = 0;
        return;
    }
    if(bi->mod_start >= KERNEL_SPACE_END)
        return;         // already kept out of the pmm by pmm_init
    // In the first 8MB the kernel heap would overwrite it: a copy above
    uint64_t len = bi->mod_end - bi->mod_start;
    uint32_t blocks = (len + BLOCKS_LEN - 1) / BLOCKS_LEN;
    void *copy = pmm_malloc_contiguous(blocks);
    if(copy == NULL) {
        printk(KERN_ERR "initrd: no memory for the archive (%u KB)\n", (uint32_t) (len / 1024));
        bi->mod_start = bi->mod_end = 0;
        return;
    }
    memcpy(PHYS_TO_VIRT(copy), PHYS_TO_VIRT(bi->mod_start), len);
    // The part of the original above 8MB (if any) is free again
    for(uint64_t p = KERNEL_SPACE_END; p < bi->mod_end; p += BLOCKS_LEN)
        pmm_free((void *) p);
    bi->mod_start = (uint64_t) copy;
    bi->mod_end = (uint64_t) copy + len;
}

int initrd_present() {
    boot_info_t *bi = get_boot_info();
    return bi->mod_end > bi->mod_start;
}

// Creates the directories of path (each one up to the last '/')
static void make_parents(char *path) {
    for(char *p = path + 1; *p; p++) {
        if(*p == '/') {
            *p = 0;
            vfs_mkdir(path);
            *p = '/';
        }
    }
}

// "./apps/sh" in the archive -> "<dir>/apps/sh"; 0 if the name is refused or empty
static int entry_path(const char *dir, tar_header_t *h, char *out) {
    char name[256];
    char pre[156], nm[101];
    memcpy(pre, h->prefix, 155);
    pre[155] = 0;
    memcpy(nm, h->name, 100);
    nm[100] = 0;
    if(pre[0])
        snprintf(name, sizeof(name), "%s/%s", pre, nm);
    else
        snprintf(name, sizeof(name), "%s", nm);

    char *n = name;
    while(n[0] == '.' && n[1] == '/')
        n += 2;
    while(*n == '/')
        n++;
    int len = strlen(n);
    while(len > 0 && n[len - 1] == '/')
        n[--len] = 0;
    if(len == 0 || strcmp(n, ".") == 0)
        return 0;
    // No ".." anywhere: the archive stays inside dir
    for(char *c = n; *c; c++)
        if(c[0] == '.' && c[1] == '.' && (c == n || c[-1] == '/') && (c[2] == '/' || c[2] == 0))
            return 0;
    if(strlen((char *) dir) + 1 + len >= VFS_PATH_LEN)
        return 0;
    if(strcmp((char *) dir, "/") == 0)
        snprintf(out, VFS_PATH_LEN, "/%s", n);
    else
        snprintf(out, VFS_PATH_LEN, "%s/%s", dir, n);
    return 1;
}

int initrd_unpack(const char *dir) {
    boot_info_t *bi = get_boot_info();
    if(bi->mod_end <= bi->mod_start)
        return -1;
    uint8_t *base = PHYS_TO_VIRT(bi->mod_start);
    uint64_t size = bi->mod_end - bi->mod_start;
    uint64_t off = 0;
    int files = 0, bad = 0;
    uint64_t bytes = 0;
    char path[VFS_PATH_LEN];

    if(dir == NULL)
        bad = 1;                        // only free the memory
    else if(size < TAR_BLOCK || memcmp(((tar_header_t *) base)->magic, "ustar", 5) != 0) {
        printk(KERN_ERR "initrd: the GRUB module is not a tar archive (ustar)\n");
        bad = -1;
    }
    while(bad == 0 && off + TAR_BLOCK <= size) {
        tar_header_t *h = (tar_header_t *) (base + off);
        if(h->name[0] == 0)
            break;                      // end of the archive (zero blocks)
        if(memcmp(h->magic, "ustar", 5) != 0) {
            printk(KERN_ERR "initrd: broken archive at byte %u\n", (uint32_t) off);
            break;
        }
        uint64_t len = octal(h->size, sizeof(h->size));
        uint64_t data = off + TAR_BLOCK;
        if(data + len > size) {
            printk(KERN_ERR "initrd: the archive is cut short\n");
            break;
        }
        if(entry_path(dir, h, path)) {
            if(h->typeflag == '5') {
                make_parents(path);
                vfs_mkdir(path);
            } else if(h->typeflag == '0' || h->typeflag == 0) {
                make_parents(path);
                int err = 0;
                vfile_t *f = vfs_open(path, "w", &err);
                if(f == NULL || vfs_write(f, base + data, len) != (int64_t) len)
                    printk(KERN_ERR "initrd: cannot write %s\n", path);
                else {
                    files++;
                    bytes += len;
                }
                if(f)
                    vfs_close(f);
            }
        }
        off = data + (len + TAR_BLOCK - 1) / TAR_BLOCK * TAR_BLOCK;
    }

    // The archive's memory goes back to the pmm
    for(uint64_t p = bi->mod_start & ~(uint64_t) (BLOCKS_LEN - 1); p < bi->mod_end; p += BLOCKS_LEN)
        pmm_free((void *) p);
    bi->mod_start = bi->mod_end = 0;
    if(bad)
        return bad < 0 ? -1 : 0;
    printk(KERN_NOTICE "initrd: %d files (%u KB) unpacked into %s\n", files, (uint32_t) (bytes / 1024), dir);
    return files;
}
