#include "util.h"
#include <sys/mount.h>

/*
 * mount                         the mounted filesystems
 * mount [-t type] <disk> <dir>  attaches a disk ("sdb", "/dev/usb0") or tmpfs to a
 *                               directory: mount usb0 /mnt/usb, mount -t tmpfs x /mnt/ram.
 *                               ext4 also by partition: mount sdb2 /mnt/linux
 * umount <dir>                  detaches it (refused while files are open there)
 * The disks are listed in /dev
 */
static int list() {
    uint32_t n;
    mx_mount_record_t *m = system_list(MX_INFO_MOUNTS, &n);
    if(m == NULL) {
        fail("mount", "list");
        return 1;
    }
    printf("%-10s %-20s %-8s %s\n", "Source", "Directory", "Type", "Mode");
    for(uint32_t i = 0; i < n; i++)
        printf("%-10s %-20s %-8s %s\n", m[i].source, m[i].path, m[i].type, (m[i].flags & MX_MOUNT_READ_ONLY) ? "ro" : "rw");
    return 0;
}

int main(int argc, char **argv) {
    char *name = prog_name(argv[0]);
    if(strcmp(name, "umount") == 0) {
        if(argc != 2) {
            fprintf(stderr, "usage: umount <dir>\n");
            return 1;
        }
        if(umount(argv[1]) != 0) {
            fail(argv[0], argv[1]);
            return 1;
        }
        return 0;
    }
    if(argc == 1)
        return list();
    char *type = NULL;
    int i = 1;
    if(strcmp(argv[i], "-t") == 0 && argc > i + 1) {
        type = argv[i + 1];
        i += 2;
    }
    if(argc - i != 2) {
        fprintf(stderr, "usage: mount [-t fat|ext4|tmpfs] <disk> <dir>\n");
        return 1;
    }
    if(mount(argv[i], argv[i + 1], type, 0, NULL) != 0) {
        fprintf(stderr, "mount: %s on %s: %s\n", argv[i], argv[i + 1], strerror(errno));
        return 1;
    }
    return 0;
}
