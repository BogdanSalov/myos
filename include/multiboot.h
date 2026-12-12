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

#ifndef MULTIBOOT_H
#define MULTIBOOT_H

#include <types.h>

/*
 * Multiboot2 (https://www.gnu.org/software/grub/manual/multiboot2/)
 * The header is in bootloader/init.asm, GRUB loads the kernel with `multiboot2`.
 */

#define MULTIBOOT2_HEADER_MAGIC         0xE85250D6
#define MULTIBOOT2_BOOTLOADER_MAGIC     0x36D76289

// Tags of the boot information structure
#define MB2_TAG_END                     0
#define MB2_TAG_CMDLINE                 1
#define MB2_TAG_BOOT_LOADER_NAME        2
#define MB2_TAG_MODULE                  3
#define MB2_TAG_BASIC_MEMINFO           4
#define MB2_TAG_BOOTDEV                 5
#define MB2_TAG_MMAP                    6
#define MB2_TAG_VBE                     7
#define MB2_TAG_FRAMEBUFFER             8
#define MB2_TAG_ACPI_OLD                14      // copy of the ACPI 1.0 RSDP
#define MB2_TAG_ACPI_NEW                15      // copy of the ACPI 2.0+ RSDP (XSDT)

// Framebuffer types
#define MB2_FRAMEBUFFER_TYPE_INDEXED    0
#define MB2_FRAMEBUFFER_TYPE_RGB        1
#define MB2_FRAMEBUFFER_TYPE_EGA_TEXT   2

typedef struct mb2_info {
    uint32_t total_size;
    uint32_t reserved;
    // tags follow, each 8 bytes aligned
} __attribute__((__packed__)) mb2_info_t;

typedef struct mb2_tag {
    uint32_t type;
    uint32_t size;
} __attribute__((__packed__)) mb2_tag_t;

typedef struct mb2_tag_basic_meminfo {
    uint32_t type;
    uint32_t size;
    uint32_t mem_lower;     // KB of memory below 1MB
    uint32_t mem_upper;     // KB of memory above 1MB (up to the first hole)
} __attribute__((__packed__)) mb2_tag_basic_meminfo_t;

typedef struct mb2_tag_mmap {
    uint32_t type;
    uint32_t size;
    uint32_t entry_size;
    uint32_t entry_version;
    // entries follow
} __attribute__((__packed__)) mb2_tag_mmap_t;

typedef struct mb2_mmap_entry {
    uint64_t addr;
    uint64_t len;
    uint32_t type;          // 1 = available RAM
    uint32_t zero;
} __attribute__((__packed__)) mb2_mmap_entry_t;

typedef struct mb2_tag_framebuffer {
    uint32_t type;
    uint32_t size;
    uint64_t addr;
    uint32_t pitch;
    uint32_t width;
    uint32_t height;
    uint8_t bpp;
    uint8_t fb_type;
    uint16_t reserved;
    // RGB framebuffers (fb_type 1): where each color is in a pixel
    uint8_t red_position;
    uint8_t red_size;
    uint8_t green_position;
    uint8_t green_size;
    uint8_t blue_position;
    uint8_t blue_size;
} __attribute__((__packed__)) mb2_tag_framebuffer_t;

// A file loaded by GRUB's module2 (physical addresses, below 4GB), then its command line
typedef struct mb2_tag_module {
    uint32_t type;
    uint32_t size;
    uint32_t mod_start;
    uint32_t mod_end;       // first byte after the module
    // zero-terminated string follows
} __attribute__((__packed__)) mb2_tag_module_t;

/*
 * What the kernel needs from the bootloader, copied out of the Multiboot2 structure
 * at the very beginning of kmain (GRUB may put that structure where the kernel heap goes)
 */

#define BOOT_MMAP_MAX 64

// Same layout as mem_region_t in mm/mm.h (the Multiboot1 memory map format pmm_init reads)
typedef struct boot_mmap_entry {
    uint32_t size;          // size of the rest of the entry (20)
    uint32_t addr_low;
    uint32_t addr_high;
    uint32_t len_low;
    uint32_t len_high;
    uint32_t type;
} __attribute__((__packed__)) boot_mmap_entry_t;

typedef struct boot_info {
    uint32_t mem_lower;     // KB
    uint32_t mem_upper;     // KB
    uint32_t mmap_count;
    boot_mmap_entry_t mmap[BOOT_MMAP_MAX];

    int has_framebuffer;
    uint64_t fb_addr;       // physical, can be above 4GB (UEFI GOP on real PCs)
    uint32_t fb_pitch;
    uint32_t fb_width;
    uint32_t fb_height;
    uint8_t fb_bpp;
    uint8_t fb_type;
    uint8_t fb_red_pos, fb_red_size;
    uint8_t fb_green_pos, fb_green_size;
    uint8_t fb_blue_pos, fb_blue_size;

    // ACPI: copy of the RSDP given by GRUB (on UEFI the BIOS areas have none)
    uint32_t rsdp_len;      // 0: none
    uint8_t rsdp[36];

    // Kernel command line (GRUB: the words after the kernel path), "" if none
    char cmdline[256];

    // The first module (GRUB module2: the archive of the programs, fs/initrd.c);
    // physical addresses, mod_end = mod_start: none. mod_count counts them all
    uint64_t mod_start;
    uint64_t mod_end;
    uint32_t mod_count;
} boot_info_t;

int multiboot2_parse(uint32_t magic, uintptr_t addr, boot_info_t *info);
boot_info_t *get_boot_info();

/*
 * Value of "key=value" on the kernel command line into out (a "key" alone gives "").
 * Returns 1 if the key is there
 */
int cmdline_get(const char *key, char *out, int len);

#endif
