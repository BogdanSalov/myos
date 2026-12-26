/*
 * The file tree at boot: one root filesystem on "/", everything else inside it
 *
 *   /           the root disk (see below), or tmpfs if there is no disk
 *   /proc /dev /tmp
 *   /mnt/<name> the other disks with a FAT filesystem ("/mnt/fda", "/mnt/sdb") and
 *               every ext4 partition ("/mnt/sda2", "/mnt/nvme0p1") or disk
 *
 * The root disk: root=<name> on the kernel command line (a disk, or an ext4
 * partition; root=tmpfs: no disk), or root=UUID=: XXXX-XXXX is the FAT filesystem
 * with that volume serial number (blkid's UUID; tools/usb.sh puts the flash drive's
 * there, whatever usbN it gets), 32 digits the ext4 volume,
 * otherwise the first hard disk with the shell (/system/bin/sh), then any disk with
 * the shell, then the first hard disk with a filesystem, then any disk.
 * With an archive of the programs from the loader (see kernel/fs/initrd.c) and no
 * root=<disk>: a tmpfs filled from the archive (USB flash drives).
 */

#include <fs/vfs.h>
#include <fs/fat.h>
#include <fs/ext4_vfs.h>
#include <fs/procfs.h>
#include <fs/devfs.h>
#include <fs/tmpfs.h>
#include <fs/pty.h>
#include <fs/initrd.h>
#include <drivers/device.h>
#include <boot_info.h>
#include <shared/string.h>
#include <kmsg.h>
#include <myos_paths.h>

static char root_name[24] = "tmpfs";

const char *vfs_root_device() {
    return root_name;
}

static int is_disk(device_t *d) {
    return d->type != DEV_FLOPPY;
}

// Mounts an ext4 volume on "/"; with need_shell only if it has the shell
static int try_root_ext4(const volume_t *v, int need_shell) {
    // A look at the volume of another system must not write to it
    if(ext4_mount_volume("/", v, !need_shell) < 0)
        return 0;
    if(need_shell && vfs_type(MYOS_SH) != FS_FILE) {
        vfs_unmount("/");
        return 0;
    }
    if(ext4_wants_replay("/") && (vfs_unmount("/") < 0 || ext4_mount_volume("/", v, 1) < 0))
        return 0;
    strcpy(root_name, v->name);
    return 1;
}

// An ext4 volume of dev with the shell
static int try_root_volumes(device_t *dev) {
    volume_t v;
    for(int part = 0, r; (r = volume_get(dev, part, &v)) >= 0; part++)
        if(r > 0 && try_root_ext4(&v, 1))
            return 1;
    return 0;
}

// Mounts the FAT filesystem of dev on "/"; with need_shell only if it has the shell
static int try_root(device_t *dev, int need_shell, const uint32_t *uuid) {
    if(fat_mount_device("/", dev, uuid) < 0)
        return 0;
    if(need_shell && vfs_type(MYOS_SH) != FS_FILE) {
        vfs_unmount("/");
        return 0;
    }
    strcpy(root_name, dev->mount);
    return 1;
}

// "UUID=1A2B-3C4D" → 1A 2B 3C 4D: how many bytes (4 FAT, 16 ext4), 0 if it isn't one
static int parse_uuid(const char *s, uint8_t *id) {
    if(strncmp((char *) s, "UUID=", 5) != 0)
        return 0;
    int digits = 0;
    for(s += 5; *s; s++) {
        int d;
        if(*s >= '0' && *s <= '9')
            d = *s - '0';
        else if(*s >= 'a' && *s <= 'f')
            d = *s - 'a' + 10;
        else if(*s >= 'A' && *s <= 'F')
            d = *s - 'A' + 10;
        else if(*s == '-')
            continue;
        else
            return 0;
        if(digits == 32)
            return 0;
        id[digits / 2] = digits % 2 ? id[digits / 2] | d : d << 4;
        digits++;
    }
    return digits == 8 || digits == 32 ? digits / 2 : 0;
}

// The disk whose filesystem has volume serial id, mounted on "/"
static int root_by_uuid(uint32_t id) {
    for(int i = 0; i < device_count(); i++) {
        device_t *d = get_dev_by_id(i);
        if(d == NULL || d->mounted || !try_root(d, 0, &id))
            continue;
        return 1;
    }
    return 0;
}

static int root_by_ext4_uuid(const uint8_t *id) {
    volume_t v;
    uint8_t uuid[16];
    for(int i = 0; i < device_count(); i++) {
        device_t *d = get_dev_by_id(i);
        for(int part = 0, r; d && (r = volume_get(d, part, &v)) >= 0; part++)
            if(r > 0 && ext4_volume_probe(&v, uuid) && memcmp(uuid, id, 16) == 0 && try_root_ext4(&v, 0))
                return 1;
    }
    return 0;
}

// root=<name>: the FAT filesystem of a disk, its ext4 volume with the system, or
// that ext4 volume
static int root_by_name(char *name) {
    volume_t v;
    device_t *dev = get_dev_by_name(name);
    if(dev && (try_root(dev, 0, NULL) || try_root_volumes(dev)))
        return 1;
    return volume_by_name(name, &v) && try_root_ext4(&v, 0);
}

void vfs_mount_disk(device_t *d) {
    char path[32];
    snprintf(path, sizeof(path), "/mnt/%s", d->mount);
    if(!d->mounted && fat_mount_device(path, d, NULL) == 0)
        printk("Mounted %s on %s (%s)\n", d->mount, path, d->fsname);
    volume_t v;
    for(int part = 0, r; (r = volume_get(d, part, &v)) >= 0; part++) {
        if(r == 0)
            continue;
        snprintf(path, sizeof(path), "/mnt/%s", v.name);
        if(ext4_mount_volume(path, &v, 0) < 0)
            continue;
        printk("Mounted %s on %s (ext4)\n", v.name, path);
        if(ext4_wants_replay(path))
            printk(KERN_WARNING "%s wasn't unmounted by the system that used it last: read only. To write to it, "
                   "make sure that system isn't hibernated, then: umount %s; mount %s %s\n", v.name, path, v.name, path);
    }
}

void vfs_mount_boot() {
    char want[64] = "";
    int asked = cmdline_get("root", want, sizeof(want)) && want[0];
    int found = 0;

    uint8_t uuid[16];
    int uuid_len = asked ? parse_uuid(want, uuid) : 0;
    if(uuid_len) {
        found = uuid_len == 16 ? root_by_ext4_uuid(uuid) :
                root_by_uuid((uint32_t) uuid[0] << 24 | uuid[1] << 16 | uuid[2] << 8 | uuid[3]);
        if(!found)
            printk(KERN_ERR "root=%s: no disk with that filesystem\n", want);
    } else if(asked && strcmp(want, "tmpfs") != 0) {
        found = root_by_name(want);
        if(!found)
            printk(KERN_ERR "root=%s: no such disk or no filesystem on it\n", want);
    }
    // The archive of the programs: the system runs from memory
    if(!found && initrd_present()) {
        if(vfs_mount("/", &tmpfs_type, "tmpfs", NULL) == 0) {
            if(initrd_unpack("/") < 0)
                printk(KERN_ERR "initrd: nothing unpacked\n");
            strcpy(root_name, "tmpfs");
            found = 1;
        }
    }
    if(!found && !(asked && strcmp(want, "tmpfs") == 0)) {
        // 0: hard disks with the shell, 1: any disk with the shell, 2: hard disks, 3: any disk
        for(int pass = 0; pass < 4 && !found; pass++) {
            for(int i = 0; i < device_count() && !found; i++) {
                device_t *d = get_dev_by_id(i);
                if(d == NULL || d->mounted || ((pass == 0 || pass == 2) && !is_disk(d)))
                    continue;
                found = try_root(d, pass < 2, NULL) || (pass < 2 && try_root_volumes(d));
            }
        }
    }
    if(!found) {
        vfs_mount("/", &tmpfs_type, "tmpfs", NULL);
        strcpy(root_name, "tmpfs");
    }
    printk(KERN_NOTICE "Root filesystem: %s\n", root_name);
    // root=<disk> was given: the archive isn't used, its memory is freed
    if(initrd_present()) {
        printk(KERN_NOTICE "initrd: root=%s given, the archive of the programs is not used\n", want);
        initrd_unpack(NULL);
    }

    procfs_init();
    devfs_init();
    tmpfs_init();
    pty_init();

    // The other disks
    for(int i = 0; i < device_count(); i++) {
        device_t *d = get_dev_by_id(i);
        if(d)
            vfs_mount_disk(d);
    }
}
