/*
 * The file tree at boot: one root filesystem on "/", everything else inside it
 *
 *   /           the root disk (see below), or tmpfs if there is no disk
 *   /proc /dev /tmp
 *   /mnt/<name> the other disks with a filesystem ("/mnt/fda", "/mnt/sdb")
 *
 * The root disk: root=<name> on the kernel command line (root=tmpfs: no disk),
 * otherwise the first hard disk with the shell (/apps/sh), then any disk with
 * the shell, then the first hard disk with a filesystem, then any disk.
 * With an archive of the programs from GRUB (module2, fs/initrd.c) and no
 * root=<disk>: a tmpfs filled from the archive (USB flash drives).
 */

#include <fs/vfs.h>
#include <fs/fat.h>
#include <fs/procfs.h>
#include <fs/devfs.h>
#include <fs/tmpfs.h>
#include <fs/pty.h>
#include <fs/initrd.h>
#include <hal/device.h>
#include <multiboot.h>
#include <lib/string.h>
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

void vfs_mount_boot() {
    char want[16] = "";
    int asked = cmdline_get("root", want, sizeof(want)) && want[0];
    int found = 0;

    if(asked && strcmp(want, "tmpfs") != 0) {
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
