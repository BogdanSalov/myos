#include "util.h"
#include <sys/mount.h>

/*
 * mount                         the mounted filesystems (/proc/mounts)
 * mount [-t type] <disk> <dir>  attaches a disk ("sdb", "/dev/fda") or tmpfs to a
 *                               directory: mount fda /mnt/fda, mount -t tmpfs x /mnt/ram.
 *                               ext4 also by partition: mount sdb2 /mnt/linux
 * umount <dir>                  detaches it (refused while files are open there)
 * The disks are listed in /proc/disks and /dev
 */
static int list() {
    static char text[4096];
    if(read_text("/proc/mounts", text, sizeof(text)) < 0) {
        fail("mount", "/proc/mounts");
        return 1;
    }
    printf("%-10s %-20s %-8s %s\n", "Source", "Directory", "Type", "Mode");
    char *p = text;
    while(*p) {
        char src[32], dir[128], type[16], mode[8];
        char *fields[4] = {src, dir, type, mode};
        int sizes[4] = {32, 128, 16, 8};
        for(int i = 0; i < 4; i++) {
            int n = 0;
            while(*p && *p != ' ' && *p != '\n') {
                if(n < sizes[i] - 1)
                    fields[i][n++] = *p;
                p++;
            }
            fields[i][n] = 0;
            if(*p == ' ')
                p++;
        }
        printf("%-10s %-20s %-8s %s\n", src, dir, type, mode);
        while(*p && *p != '\n')
            p++;
        if(*p == '\n')
            p++;
    }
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
