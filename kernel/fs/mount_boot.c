/*
 * The file tree at boot: one root filesystem on "/", everything else inside it
 *
 *   /           the root disk (see below), or tmpfs if there is no disk
 *   /proc /dev /tmp
 *   /mnt/<name> the other disks with a filesystem ("/mnt/fda", "/mnt/sdb")
 *
 * The root disk: root=<name> on the kernel command line (root=tmpfs: no disk),
 * or root=UUID=XXXX-XXXX: the FAT filesystem with that volume serial number
 * (blkid's UUID; tools/usb.sh puts the flash drive's there, whatever usbN it gets),
 * otherwise the first hard disk with the shell (/apps/sh), then any disk with
 * the shell, then the first hard disk with a filesystem, then any disk.
 * With an archive of the programs from the loader (see kernel/fs/initrd.c) and no
 * root=<disk>: a tmpfs filled from the archive (USB flash drives).
 */

#include <fs/vfs.h>
#include <fs/fat.h>
#include <fs/procfs.h>
#include <fs/devfs.h>
#include <fs/tmpfs.h>
#include <fs/pty.h>
#include <fs/initrd.h>
#include <drivers/device.h>
#include <boot_info.h>
#include <shared/string.h>
#include <kmsg.h>

static char root_name[16] = "tmpfs";

const char *vfs_root_device() {
    return root_name;
}

static int is_disk(device_t *d) {
    return d->type != DEV_FLOPPY;
}

// Mounts dev on "/"; with need_shell only if it has /apps/sh
static int try_root(device_t *dev, int need_shell) {
    if(vfs_mount("/", &fat_fs_type, dev->mount, dev) < 0)
        return 0;
    if(need_shell && vfs_type("/apps/sh") != FS_FILE) {
        vfs_unmount("/");
        return 0;
    }
    strcpy(root_name, dev->mount);
    return 1;
}

// "UUID=1A2B-3C4D" → 0x1A2B3C4D; 0 if it isn't one
static int parse_uuid(const char *s, uint32_t *id) {
    if(strncmp((char *) s, "UUID=", 5) != 0)
        return 0;
    uint32_t v = 0;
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
        v = (v << 4) | d;
        digits++;
    }
    *id = v;
    return digits == 8;
}

// The disk whose filesystem has volume serial id, mounted on "/"
static int root_by_uuid(uint32_t id) {
    for(int i = 0; i < device_count(); i++) {
        device_t *d = get_dev_by_id(i);
        if(d == NULL || d->mounted || !try_root(d, 0))
            continue;
        if(d->fs_id == id)
            return 1;
        vfs_unmount("/");
        strcpy(root_name, "tmpfs");
    }
    return 0;
}

void vfs_mount_boot() {
    char want[32] = "";
    int asked = cmdline_get("root", want, sizeof(want)) && want[0];
    int found = 0;

    uint32_t uuid;
    if(asked && parse_uuid(want, &uuid)) {
        found = root_by_uuid(uuid);
        if(!found)
            printk(KERN_ERR "root=%s: no disk with that filesystem\n", want);
    } else if(asked && strcmp(want, "tmpfs") != 0) {
        device_t *dev = get_dev_by_name(want);
        if(dev && try_root(dev, 0))
            found = 1;
        else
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
                found = try_root(d, pass < 2);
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
        if(d == NULL || d->mounted)
            continue;
        char path[32];
        snprintf(path, sizeof(path), "/mnt/%s", d->mount);
        if(vfs_mount(path, &fat_fs_type, d->mount, d) == 0)
            printk("Mounted %s on %s (%s)\n", d->mount, path, d->fsname);
    }
}
