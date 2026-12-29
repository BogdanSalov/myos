#ifndef BOOT_INFO_H
#define BOOT_INFO_H

#include <types.h>

/*
 * What the UEFI loader handed over (kernel/arch/x86_64/boot/ubs.c decodes it)
 */
#define BOOT_RAM_MAX 1024

typedef struct ram_range {
    uint64_t base, size;            // physical, whole pages
} ram_range_t;

/* Optional trusted boot producer grant. Not derived from GOP, conventional
 * RAM or a command-line address. Producer must exclusively transfer the
 * range and establish that PSP has no conflicting live TMR. */
typedef struct boot_gpu_tmr {
    uint64_t offset, physical, size;
    uint16_t segment;
    uint8_t bus, devfn;
    int valid;
} boot_gpu_tmr_t;

typedef struct boot_info {
    ram_range_t ram[BOOT_RAM_MAX];  // the RAM the kernel may use; the ranges don't overlap
    uint32_t ram_count;
    uint64_t ram_kb;                // all of it

    int has_framebuffer;            // UEFI GOP, 32 bits per pixel
    uint64_t fb_addr;               // physical, can be above 4GB
    uint32_t fb_pitch;              // bytes per line
    uint32_t fb_width, fb_height;
    uint8_t fb_red_pos, fb_red_size;
    uint8_t fb_green_pos, fb_green_size;
    uint8_t fb_blue_pos, fb_blue_size;

    int has_rsdp;
    uint8_t rsdp[36];               // copy of the ACPI root pointer (2.0+)

    boot_gpu_tmr_t gpu_tmr;
    char cmdline[256];              // kernel command line, "" if none
} boot_info_t;

int ubs_parse(const void *root, boot_info_t *info);
boot_info_t *get_boot_info(void);

/*
 * Value of "key=value" on the kernel command line into out (a "key" alone gives "").
 * Returns 1 if the key is there
 */
int cmdline_get(const char *key, char *out, int len);

#endif
