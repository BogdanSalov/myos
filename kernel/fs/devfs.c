/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */

/*
 * devfs: devices as files, mounted on /dev
 *
 *  /dev/null   reads give the end of the file, writes are thrown away
 *  /dev/zero   reads give zeros
 *  /dev/console  the kernel's console terminal (ttyS0; writes go to the terminal
 *              of TIOCCONS), /dev/tty the caller's controlling terminal (kernel/fs/tty.c)
 *  /dev/ttyS0  COM1 as a terminal (kernel/drivers/x86/serial.c)
 *  /dev/ptmx, /dev/pts/N   pseudo-terminals (kernel/fs/pty.c)
 *  /dev/pci/<bus:dev.fn>   configuration space of a PCI device (256 bytes, or
 *              4096 with PCI Express), read only
 *  /dev/acpi/<table>       an ACPI table as the firmware wrote it (and RSDP),
 *              read only
 *  /dev/fb     the framebuffer (graphics mode only): ioctl, mmap, read/write
 *              (kernel/drivers/video/fbdev.c)
 *
 * A program started by the kernel gets /dev/console as stdin, stdout and stderr.
 * Reads and writes run without the mount lock: reading a terminal waits.
 */

#include <drivers/random.h>
#include <proc/spinlock.h>
#include <arch/x86_64/hal.h>
#include <shared/string.h>
#include <fs/vfs.h>
#include <fs/devfs.h>
#include <proc/signal.h>
#include <mm/kheap.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <fs/pty.h>
#include <shared/poll.h>
#include <proc/mutex.h>
#include <fs/tty.h>
#include <drivers/serial.h>
#include <drivers/pci.h>
#include <drivers/acpi.h>
#include <drivers/block.h>
#include <drivers/video.h>
#include <shared/sys/stat.h>

/* ------------------------------------------------------------------------- */
/* null, zero                                                                */
/* ------------------------------------------------------------------------- */

static int64_t null_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    (void) f; (void) buf; (void) off; (void) n;
    return 0;
}

static int64_t null_write(vfile_t *f, const void *buf, uint64_t off, uint64_t n) {
    (void) f; (void) buf; (void) off;
    return n;
}

static int64_t zero_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    (void) f; (void) off;
    memset(buf, 0, n);
    return n;
}

/* ------------------------------------------------------------------------- */
/* The filesystem                                                            */
/* ------------------------------------------------------------------------- */

static const file_ops_t null_ops = { .read = null_read, .write = null_write };
static const file_ops_t zero_ops = { .read = zero_read, .write = null_write };

// Device files of /dev: added by devfs_register (the drivers, the block devices)
#define MAX_DEVNODES 48
typedef struct {
    char name[VFS_NAME_MAX + 1];
    const file_ops_t *ops;
    uint64_t size;
    void *priv;
} devnode_t;

static devnode_t devices[MAX_DEVNODES];
static int n_dev = 0;
#define N_DEV n_dev

static spinlock_t devfs_lock = SPINLOCK_INIT("devfs");

int devfs_register(const char *name, const file_ops_t *ops, uint64_t size, void *priv) {
    uint64_t flags = spin_lock_irqsave(&devfs_lock);
    int r = VFS_ENOSPC;
    // The same name again (a USB drive plugged in again): the node is updated
    for(int i = 0; i < n_dev; i++) {
        if(strcmp(devices[i].name, (char *) name) == 0) {
            devices[i].ops = ops;
            devices[i].size = size;
            devices[i].priv = priv;
            spin_unlock_irqrestore(&devfs_lock, flags);
            return VFS_OK;
        }
    }
    if(n_dev < MAX_DEVNODES && strlen(name) <= VFS_NAME_MAX) {
        devnode_t *d = &devices[n_dev];
        strcpy(d->name, name);
        d->ops = ops;
        d->size = size;
        d->priv = priv;
        n_dev++;
        r = VFS_OK;
    }
    spin_unlock_irqrestore(&devfs_lock, flags);
    return r;
}

/* ------------------------------------------------------------------------- */
/* /dev/pci, /dev/acpi                                                       */
/* ------------------------------------------------------------------------- */

static void pci_name(int i, char *out, int len) {
    pci_dev_t *d = pci_get(i);
    if(d->segment)
        snprintf(out, len, "%04x:%02x:%02x.%x", d->segment, d->bus, d->dev, d->func);
    else
        snprintf(out, len, "%02x:%02x.%x", d->bus, d->dev, d->func);
}

static uint64_t pci_size(int i) {
    return pci_get(i)->ecam ? 4096 : 256;
}

static void pci_raw(int i, uint8_t *buf, uint64_t off, uint64_t n) {
    pci_dev_t *d = pci_get(i);
    for(uint64_t k = 0; k < n; k++)
        buf[k] = pci_config_read8(d->segment, d->bus, d->dev, d->func, off + k);
}

static int acpi_count() {
    uint32_t len;
    return acpi_table_count() + (acpi_rsdp_data(&len) ? 1 : 0);
}

static void acpi_name(int i, char *out, int len) {
    if(i == acpi_table_count())
        snprintf(out, len, "RSDP");
    else
        snprintf(out, len, "%s", acpi_table(i)->name);
}

static uint64_t acpi_size(int i) {
    uint32_t len;
    if(i == acpi_table_count()) {
        acpi_rsdp_data(&len);
        return len;
    }
    return acpi_table(i)->length;
}

static void acpi_raw(int i, uint8_t *buf, uint64_t off, uint64_t n) {
    uint32_t len;
    uint8_t *data = (i == acpi_table_count()) ? acpi_rsdp_data(&len) : acpi_table(i)->data;
    memcpy(buf, data + off, n);
}

typedef struct {
    char *name;
    int (*count)();
    void (*entry_name)(int i, char *out, int len);
    uint64_t (*size)(int i);
    void (*read)(int i, uint8_t *buf, uint64_t off, uint64_t n);
} ddir_t;

static const ddir_t dirs[] = {
    {"pci", pci_count, pci_name, pci_size, pci_raw},
    {"acpi", acpi_count, acpi_name, acpi_size, acpi_raw},
};
#define N_DIRS ((int) (sizeof(dirs) / sizeof(dirs[0])))

// Vnode data of the files of these directories: the directory and the entry
#define RAW(dir, i)     ((void *) (uintptr_t) (((dir) << 16) | (i) | 0x80000000u))
#define RAW_DIR(p)      ((int) (((uintptr_t) (p) >> 16) & 0x7FFF))
#define RAW_INDEX(p)    ((int) ((uintptr_t) (p) & 0xFFFF))

static int64_t raw_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    const ddir_t *d = &dirs[RAW_DIR(f->vn->priv)];
    int i = RAW_INDEX(f->vn->priv);
    uint64_t size = d->size(i);
    if(off >= size)
        return 0;
    if(n > size - off)
        n = size - off;
    d->read(i, (uint8_t *) buf, off, n);
    return n;
}

/* ------------------------------------------------------------------------- */
/* The filesystem                                                            */
/* ------------------------------------------------------------------------- */

static const vnode_ops_t dev_dir_ops;
static const vnode_ops_t sub_dir_ops;
static const vnode_ops_t nested_dir_ops;
static const vnode_ops_t dev_file_ops = { 0 };
static const file_ops_t no_file_ops = { 0 };
static const file_ops_t raw_ops = { .read = raw_read };

/*
 * Devices registered as "dir/name" (acpi/DSDT) are in a directory of their
 * own: the directory is named after the first device that has its prefix
 */
static int prefix_len(const char *name) {
    for(int i = 0; name[i]; i++)
        if(name[i] == '/')
            return i;
    return -1;
}

static int same_dir(int a, int b) {
    int len = prefix_len(devices[a].name);
    return len >= 0 && prefix_len(devices[b].name) == len && strncmp(devices[a].name, devices[b].name, len) == 0;
}

// The first device in the same directory as device i
static int first_of_dir(int i) {
    for(int k = 0; k < i; k++)
        if(same_dir(k, i))
            return k;
    return i;
}

static vnode_t *device_vnode(vnode_t *dir, int i) {
    vnode_t *vn = vnode_find(dir->mnt, 2 + i);
    if(vn == NULL && (vn = vnode_new(dir->mnt, 2 + i, FS_FILE, &dev_file_ops, devices[i].ops,
                                     devices[i].priv)) == NULL)
        return NULL;
    vn->size = devices[i].size;
    return vn;
}

static int dev_lookup(vnode_t *dir, const char *name, vnode_t **out) {
    vnode_t *vn = NULL;
    for(int i = 0; i < N_DEV && !vn; i++) {
        int len = prefix_len(devices[i].name);
        if(len < 0) {
            if(strcmp(name, devices[i].name) != 0)
                continue;
            if((vn = device_vnode(dir, i)) == NULL)
                return VFS_ENOMEM;
        } else if((int) strlen(name) == len && strncmp(name, devices[i].name, len) == 0) {
            int first = first_of_dir(i);
            vn = vnode_find(dir->mnt, 0x200 + first);
            if(vn == NULL && (vn = vnode_new(dir->mnt, 0x200 + first, FS_DIR, &nested_dir_ops, &no_file_ops,
                                             (void *) (uintptr_t) first)) == NULL)
                return VFS_ENOMEM;
        }
    }
    for(int i = 0; i < N_DIRS && !vn; i++) {
        if(strcmp(name, dirs[i].name) != 0)
            continue;
        vn = vnode_find(dir->mnt, 0x100 + i);
        if(vn == NULL && (vn = vnode_new(dir->mnt, 0x100 + i, FS_DIR, &sub_dir_ops, &no_file_ops,
                                         (void *) (uintptr_t) i)) == NULL)
            return VFS_ENOMEM;
    }
    if(vn == NULL)
        return VFS_ENOENT;
    *out = vn;
    return VFS_OK;
}

static int dev_readdir(vnode_t *dir, uint64_t pos, vfs_dirent_t *out) {
    (void) dir;
    memset(out, 0, sizeof(*out));
    if(pos > 0x7FFFFFFF)
        return 0;
    int index = (int) pos;
    // Plain devices, and one entry for each directory of devices
    for(int i = 0; i < N_DEV; i++) {
        int len = prefix_len(devices[i].name);
        if(len >= 0 && first_of_dir(i) != i)
            continue;
        if(index-- > 0)
            continue;
        if(len < 0) {
            strcpy(out->name, devices[i].name);
            out->size = devices[i].size;
        } else {
            memcpy(out->name, devices[i].name, len);
            out->name[len] = 0;
            out->is_dir = 1;
        }
        return 1;
    }
    if(index < N_DIRS) {
        strcpy(out->name, dirs[index].name);
        out->is_dir = 1;
        return 1;
    }
    return 0;
}

static int nested_lookup(vnode_t *dir, const char *name, vnode_t **out) {
    int first = (int) (uintptr_t) dir->priv;
    int len = prefix_len(devices[first].name);
    for(int i = first; i < N_DEV; i++) {
        if(!same_dir(first, i) || strcmp(devices[i].name + len + 1, name) != 0)
            continue;
        vnode_t *vn = device_vnode(dir, i);
        if(vn == NULL)
            return VFS_ENOMEM;
        *out = vn;
        return VFS_OK;
    }
    return VFS_ENOENT;
}

static int nested_readdir(vnode_t *dir, uint64_t pos, vfs_dirent_t *out) {
    int first = (int) (uintptr_t) dir->priv;
    int len = prefix_len(devices[first].name);
    memset(out, 0, sizeof(*out));
    if(pos > 0x7FFFFFFF)
        return 0;
    int index = (int) pos;
    for(int i = first; i < N_DEV; i++) {
        if(!same_dir(first, i))
            continue;
        if(index-- > 0)
            continue;
        strcpy(out->name, devices[i].name + len + 1);
        out->size = devices[i].size;
        return 1;
    }
    return 0;
}

static int sub_lookup(vnode_t *dir, const char *name, vnode_t **out) {
    int d = (int) (uintptr_t) dir->priv;
    char entry[32];
    for(int i = 0; i < dirs[d].count(); i++) {
        dirs[d].entry_name(i, entry, sizeof(entry));
        if(strcmp(name, entry) != 0)
            continue;
        uint64_t ino = 0x10000 + ((uint64_t) d << 16) + i;
        vnode_t *vn = vnode_find(dir->mnt, ino);
        if(vn == NULL && (vn = vnode_new(dir->mnt, ino, FS_FILE, &dev_file_ops, &raw_ops, RAW(d, i))) == NULL)
            return VFS_ENOMEM;
        vn->size = dirs[d].size(i);
        *out = vn;
        return VFS_OK;
    }
    return VFS_ENOENT;
}

static int sub_readdir(vnode_t *dir, uint64_t pos, vfs_dirent_t *out) {
    int d = (int) (uintptr_t) dir->priv;
    memset(out, 0, sizeof(*out));
    if(pos > 0x7FFFFFFF)
        return 0;
    int index = (int) pos;
    if(index >= dirs[d].count())
        return 0;
    dirs[d].entry_name(index, out->name, sizeof(out->name));
    out->size = dirs[d].size(index);
    return 1;
}

static const vnode_ops_t dev_dir_ops = { .lookup = dev_lookup, .readdir = dev_readdir };
static const vnode_ops_t sub_dir_ops = { .lookup = sub_lookup, .readdir = sub_readdir };
static const vnode_ops_t nested_dir_ops = { .lookup = nested_lookup, .readdir = nested_readdir };

static int devfs_mount(mount_t *m, void *data) {
    (void) data;
    strcpy(m->fsname, "devfs");
    m->root = vnode_new(m, 1, FS_DIR, &dev_dir_ops, &no_file_ops, NULL);
    return m->root ? VFS_OK : VFS_ENOMEM;
}

fs_type_t devfs_type = {
    .name = "devfs",
    .mount = devfs_mount,
    .flags = FS_IO_UNLOCKED,
};

/* ------------------------------------------------------------------------- */
/* Disks: /dev/<name> gives the sectors (read only)                          */
/* ------------------------------------------------------------------------- */

static int64_t disk_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    device_t *dev = (device_t *) f->vn->priv;
    uint64_t size = dev->sectors * 512;
    if(off >= size)
        return 0;
    if(n > size - off)
        n = size - off;
    uint8_t *out = (uint8_t *) buf;
    uint64_t done = 0;
    static uint8_t sector[512];
    static mutex_t sector_lock = MUTEX_INIT;
    while(done < n) {
        uint64_t pos = off + done;
        uint64_t lba = pos / 512;
        uint32_t in = pos % 512;
        int r;
        if(in == 0 && n - done >= 512) {
            // Whole sectors straight into the buffer (64KB per request)
            uint64_t count = (n - done) / 512;
            if(count > 128)
                count = 128;
            r = block_read(dev, lba, (uint32_t) count, out + done);
            if(r < 0)
                return done ? (int64_t) done : r;
            done += count * 512;
            continue;
        }
        uint64_t k = 512 - in;
        if(k > n - done)
            k = n - done;
        mutex_lock(&sector_lock);
        r = block_read(dev, lba, 1, sector);
        if(r == 0)
            memcpy(out + done, sector + in, k);
        mutex_unlock(&sector_lock);
        if(r < 0)
            return done ? (int64_t) done : r;
        done += k;
    }
    return done;
}

static const file_ops_t disk_ops = { .read = disk_read };

int devfs_register_disk(device_t *dev) {
    return devfs_register(dev->mount, &disk_ops, dev->sectors * 512, dev);
}

/**
 * st_mode of a /dev file: disks are block devices, the tables of /dev/pci and
 * /dev/acpi read-only regular files, the rest character devices
 */
uint32_t devfs_mode(vnode_t *vn) {
    if(vn->type == FS_DIR)
        return S_IFDIR | 0755;
    if(vn->fops == &disk_ops)
        return S_IFBLK | 0440;
    if(vn->fops == &raw_ops)
        return S_IFREG | 0444;
    return S_IFCHR | 0666;
}

void devfs_init() {
    if(n_dev == 0 || strcmp(devices[0].name, "null") != 0) {
        // The standard devices first (disks may have been registered already)
        static devnode_t disks[MAX_DEVNODES];
        int nd = n_dev;
        memcpy(disks, devices, sizeof(devnode_t) * nd);
        n_dev = 0;
        devfs_register("null", &null_ops, 0, NULL);
        devfs_register("zero", &zero_ops, 0, NULL);
        random_register();
        tty_register();
        serial_register();
        for(int i = 0; i < nd && n_dev < MAX_DEVNODES; i++)
            devices[n_dev++] = disks[i];
        fbdev_register();
        pty_register();
    }
    vfs_mount("/dev", &devfs_type, "dev", NULL);
}
