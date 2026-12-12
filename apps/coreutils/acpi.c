#include "util.h"

/*
 * acpi [-v] [-t TABLE] [-x TABLE] [-d DIR]   ACPI tables of the firmware
 *   (nothing)   summary (processors, interrupt controllers, PCI Express, power)
 *               and the list of tables
 *   -v          the summary and every table in detail
 *   -t TABLE    one table in detail (FACP, APIC, MCFG, HPET, DSDT, SSDT2...)
 *   -x TABLE    one table in hexadecimal, as the firmware wrote it
 *   -d DIR      copies every table to DIR/<TABLE>.dat (acpi -d /tmp)
 * The data comes from /proc/acpi (text) and /dev/acpi (the tables themselves)
 */

static char text[32768];

static int show(char *path) {
    if(read_text(path, text, sizeof(text)) < 0) {
        fail("acpi", path);
        return 1;
    }
    fputs(text, stdout);
    return 0;
}

static int show_table(char *name) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/acpi/%s", name);
    return show(path);
}

static int hex_table(char *name) {
    static unsigned char buf[65536];
    char path[64];
    snprintf(path, sizeof(path), "/dev/acpi/%s", name);
    int fd = open(path, O_RDONLY);
    if(fd < 0) {
        fail("acpi", path);
        return 1;
    }
    long pos = 0, r;
    while((r = read(fd, buf, sizeof(buf))) > 0) {
        hex_dump(buf, r, pos);
        pos += r;
    }
    close(fd);
    printf("%ld bytes\n", pos);
    return 0;
}

/**
 * Copies /dev/acpi/<table> to dir/<table>.dat
 */
static int dump_all(char *dir) {
    static unsigned char buf[4096];
    int count = 0, err = 0;
    DIR *d = opendir("/dev/acpi");
    if(d == NULL) {
        fail("acpi", "/dev/acpi");
        return 1;
    }
    struct dirent *e;
    while((e = readdir(d)) != NULL) {
        if(e->d_name[0] == '.')
            continue;
        char src[300], dst[300];
        snprintf(src, sizeof(src), "/dev/acpi/%s", e->d_name);
        snprintf(dst, sizeof(dst), "%s/%s.dat", dir, e->d_name);
        int in = open(src, O_RDONLY);
        int out = (in >= 0) ? open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644) : -1;
        if(in < 0 || out < 0) {
            fail("acpi", in < 0 ? src : dst);
            if(in >= 0)
                close(in);
            err = 1;
            continue;
        }
        long r, total = 0;
        while((r = read(in, buf, sizeof(buf))) > 0) {
            if(write(out, buf, r) != r) {
                fail("acpi", dst);
                err = 1;
                break;
            }
            total += r;
        }
        close(in);
        close(out);
        printf("%-8s %6ld bytes -> %s\n", e->d_name, total, dst);
        count++;
    }
    closedir(d);
    printf("%d tables copied\n", count);
    return err;
}

int main(int argc, char **argv) {
    if(argc >= 3 && strcmp(argv[1], "-t") == 0)
        return show_table(argv[2]);
    if(argc >= 3 && strcmp(argv[1], "-x") == 0)
        return hex_table(argv[2]);
    if(argc >= 3 && strcmp(argv[1], "-d") == 0)
        return dump_all(argv[2]);
    int verbose = (argc >= 2 && strcmp(argv[1], "-v") == 0);
    if(argc >= 2 && !verbose) {
        fprintf(stderr, "usage: acpi [-v] [-t TABLE] [-x TABLE] [-d DIR]\n");
        return 2;
    }
    if(show("/proc/acpi/info"))
        return 1;
    if(!verbose) {
        printf("\nTable  Address             Length Sum Description\n");
        return show("/proc/acpi/tables");
    }
    DIR *d = opendir("/proc/acpi");
    struct dirent *e;
    while(d && (e = readdir(d)) != NULL) {
        if(e->d_name[0] == '.' || strcmp(e->d_name, "info") == 0 || strcmp(e->d_name, "tables") == 0)
            continue;
        printf("\n");
        show_table(e->d_name);
    }
    if(d)
        closedir(d);
    return 0;
}
