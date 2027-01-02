/*
 * Devices: PCI, ACPI and the screen (/dev/fb)
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <sys/mman.h>
#include <fb.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <libsys.h>
#include "devtest.h"

/*
 * PCI and ACPI files
 */
static void test_hw(void) {
    static mx_device_info_t devs[64];
    static mx_firmware_table_record_t tables[64];
    mx_handle_t system = MX_HANDLE_INVALID;
    uint32_t ndevs = 0, ntables = 0;
    mx_system_open(&system);
    mx_object_query(system, MX_INFO_DEVICES, devs, sizeof(devs), &ndevs, NULL);
    mx_object_query(system, MX_INFO_FIRMWARE_TABLES, tables, sizeof(tables), &ntables, NULL);
    mx_handle_close(system);
    check("the devices of the machine: the host bridge first", ndevs > 0 && strcmp(devs[0].name, "pci/00:00.0") == 0);
    unsigned char cfg[256];
    int fd = open("/dev/pci/00:00.0", O_RDONLY);
    long got = (fd >= 0) ? read(fd, cfg, sizeof(cfg)) : -1;
    if(fd >= 0)
        close(fd);
    check("/dev/pci configuration space", got == 256 && devs[0].pci.vendor == (cfg[1] << 8 | cfg[0]));
    check("/dev/pci is read only", open("/dev/pci/00:00.0", O_WRONLY | O_CREAT | O_TRUNC, 0644) < 0 && errno == EACCES);
    if(ntables) {
        unsigned char sig[8];
        fd = open("/dev/acpi/RSDP", O_RDONLY);
        got = (fd >= 0) ? read(fd, sig, 8) : -1;
        if(fd >= 0)
            close(fd);
        check("/dev/acpi/RSDP", got == 8 && memcmp(sig, "RSD PTR ", 8) == 0);
        fd = open("/dev/acpi/FACP", O_RDONLY);
        got = (fd >= 0) ? read(fd, sig, 4) : -1;
        if(fd >= 0)
            close(fd);
        check("/dev/acpi/FACP", got == 4 && memcmp(sig, "FACP", 4) == 0);
    }
    // Disks with interrupts (MSI/MSI-X): the interrupts must arrive
    uint32_t n;
    int msi = 0, silent = 0;
    mx_property_record_t *p = system_records(MX_INFO_DRIVER_STATE, &n);
    for(uint32_t i = 0; i < n; i++) {
        if(strcmp(p[i].name, "interrupt kind") == 0)
            msi = strncmp(p[i].text, "MSI", 3) == 0;
        silent += msi && strcmp(p[i].name, "interrupts") == 0 && p[i].value == 0;
    }
    free(p);
    check("the drivers tell about their devices, interrupts (MSI) arrive", n > 0 && !silent);
}

static void fb_hold(void *arg) {
    (void) arg;
    int fd = open("/dev/fb", O_RDWR);
    fb_info_t info;
    if(fd < 0 || ioctl(fd, FBIOGET_INFO, &info) < 0)
        exit(1);
    char *s = mmap(NULL, info.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if(s == MAP_FAILED)
        exit(2);
    s[0] = s[0];
    exit(0);    // without close or munmap
}

static void test_fb(void) {
    if(path_type("/dev/fb") != STAT_FILE) {
        printf("/dev/fb: no screen, skipped\n");
        return;
    }
    fb_info_t info;
    int ro = open("/dev/fb", O_RDONLY);
    check("/dev/fb: FBIOGET_INFO", ro >= 0 && ioctl(ro, FBIOGET_INFO, &info) == 0 && info.width >= 320 &&
          info.height >= 200 && info.pitch >= info.width * info.bytes_per_pixel &&
          info.size >= (uint64_t) info.pitch * info.height && (info.size & 4095) == 0);
    printf("/dev/fb: %ux%u %u bpp, pitch %u\n", info.width, info.height, info.bpp, info.pitch);
    check("/dev/fb: bad pointer: EFAULT", ioctl(ro, FBIOGET_INFO, (void *) 0x10) == -1 && errno == EFAULT);
    check("/dev/fb: unknown request: ENOTTY", ioctl(ro, 0x1234, NULL) == -1 && errno == ENOTTY);
    check("/dev/fb: read only open can't map for writing",
          mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, ro, 0) == MAP_FAILED && errno == EACCES);
    fb_blit_info_t blit;
    fb_blit_t rows = { info.height, 1 };
    int has_blit = ioctl(ro, FBIO_GET_BLIT, &blit) == 0;
    check("/dev/fb: copies by a device: not by everyone, or ENODEV",
          (has_blit || errno == ENODEV) && ioctl(ro, FBIO_BLIT, &rows) == -1 &&
          errno == (has_blit ? EPERM : ENODEV));
    int fd = open("/dev/fb", O_RDWR);
    check("/dev/fb: open for writing: the master", fd >= 0 && ioctl(fd, FBIO_IS_MASTER, NULL) == 1);
    // The master: the holder may open again (not the master), nobody else (EBUSY)
    int fd2 = open("/dev/fb", O_RDWR);
    check("/dev/fb: the master's holder opens again", fd2 >= 0 && ioctl(fd2, FBIO_IS_MASTER, NULL) == 0 &&
          ioctl(ro, FBIO_IS_MASTER, NULL) == 0);
    int other = fork();
    if(other == 0) {
        close(fd);
        close(fd2);
        exit(open("/dev/fb", O_RDWR) == -1 && errno == EBUSY ? 0 : 1);
    }
    check("/dev/fb: another program can't (EBUSY)", fork_wait(other) == 0);
    uint32_t zero = 0;
    check("/dev/fb: write() needs the master", write(fd2, &zero, 4) == -1 && errno == EBUSY &&
          write(ro, &zero, 4) == -1);
    check("FBIO_SET_MASTER moves the master", ioctl(fd2, FBIO_SET_MASTER, NULL) == 0 &&
          ioctl(fd2, FBIO_IS_MASTER, NULL) == 1 && ioctl(fd, FBIO_IS_MASTER, NULL) == 0 &&
          ioctl(ro, FBIO_SET_MASTER, NULL) == -1 && errno == EBADF);
    check("FBIO_DROP_MASTER only by the master", ioctl(fd, FBIO_DROP_MASTER, NULL) == -1 && errno == EINVAL &&
          ioctl(fd2, FBIO_DROP_MASTER, NULL) == 0 && ioctl(fd2, FBIO_IS_MASTER, NULL) == 0 &&
          ioctl(fd, FBIO_SET_MASTER, NULL) == 0 && ioctl(fd, FBIO_IS_MASTER, NULL) == 1);
    close(fd2);
    check("/dev/fb: map past the end: EINVAL",
          mmap(NULL, info.size + 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) == MAP_FAILED && errno == EINVAL);
    uint8_t *s = mmap(NULL, info.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    check("/dev/fb: mmap", s != MAP_FAILED);
    if(s == MAP_FAILED)
        return;
    // A pixel written through the mapping is in the framebuffer
    uint32_t pix = 0x00A5C3E1 & ((info.bpp >= 24) ? 0xFFFFFF : 0x7FFF);
    uint64_t at = (uint64_t) 10 * info.pitch + 10 * info.bytes_per_pixel;
    memcpy(s + at, &pix, info.bytes_per_pixel >= 3 ? 3 : 2);
    uint32_t back = 0;
    lseek(ro, at, SEEK_SET);
    check("/dev/fb: mmap and read() see the same pixel", read(ro, &back, info.bytes_per_pixel >= 3 ? 3 : 2) > 0 &&
          back == pix);
    close(fd);
    check("/dev/fb: the mapping keeps the screen", open("/dev/fb", O_RDWR) == -1 && errno == EBUSY);
    int pid = fork();
    if(pid == 0)
        exit(open("/dev/fb", O_RDWR) == -1 && errno == EBUSY ? 0 : 1);
    check("/dev/fb: the child shares the mapping", fork_wait(pid) == 0);
    munmap(s, info.size);
    fd = open("/dev/fb", O_RDWR);
    check("/dev/fb: munmap gives the screen back", fd >= 0);
    close(fd);
    check("/dev/fb: exit gives the screen back", in_child(fb_hold, NULL) == 0 &&
          (fd = open("/dev/fb", O_RDWR)) >= 0);
    close(fd);
    // Killed while it draws (stopped by the scheduler, not by exit)
    int ready[2];
    pipe(ready);
    pid = fork();
    if(pid == 0) {
        int f = open("/dev/fb", O_RDWR);
        char *m = mmap(NULL, info.size, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0);
        close(f);
        write(ready[1], "r", 1);
        while(m != MAP_FAILED)
            m[0] = m[1];
        exit(1);
    }
    char c;
    read(ready[0], &c, 1);
    close(ready[0]);
    close(ready[1]);
    int status = 0;
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    check("/dev/fb: a killed program gives the screen back", WIFSIGNALED(status) &&
          (fd = open("/dev/fb", O_RDWR)) >= 0);
    close(fd);
    close(ro);
}

const test_group_t test_groups[] = {
    { "hw", test_hw, 0 },
    { "fb", test_fb, 0 },
    { "input", test_input, 0 },
    { "seat", test_seat, 0 },
    { "drivers", test_drivers, 0 },
    { "audio", test_audio, 0 },
    { 0 }
};

const test_mode_t test_modes[] = {
    { "bench", mode_bench },
    { 0 }
};
