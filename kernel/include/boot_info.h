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

#ifndef BOOT_INFO_H
#define BOOT_INFO_H

#include <types.h>

#define BOOT_FRAMEBUFFER_RGB 1
#define BOOT_FRAMEBUFFER_EGA_TEXT 2

#define BOOT_MMAP_MAX 1024

// Same layout as mem_region_t in mm/mm.h (the memory map format pmm_init reads)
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

    // ACPI: copy of the RSDP provided by the loader
    uint32_t rsdp_len;      // 0: none
    uint8_t rsdp[36];

    // Kernel command line (loader-provided arguments), "" if none
    char cmdline[256];

    // Optional initial filesystem module (see kernel/fs/initrd.c);
    // physical addresses, mod_end = mod_start: none. mod_count counts them all
    uint64_t mod_start;
    uint64_t mod_end;
    uint32_t mod_count;
} boot_info_t;

int ubs_parse(const void *root, boot_info_t *info);
boot_info_t *get_boot_info(void);

/*
 * Value of "key=value" on the kernel command line into out (a "key" alone gives "").
 * Returns 1 if the key is there
 */
int cmdline_get(const char *key, char *out, int len);

#endif
