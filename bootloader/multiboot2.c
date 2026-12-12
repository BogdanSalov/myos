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

#include <multiboot.h>
#include <lib/string.h>

/**
 * Copies what the kernel needs out of the Multiboot2 boot information
 * Returns 0 if the kernel was not loaded by a Multiboot2 bootloader
 */
int multiboot2_parse(uint32_t magic, uintptr_t addr, boot_info_t *info) {
    memset(info, 0, sizeof(boot_info_t));

    if(magic != MULTIBOOT2_BOOTLOADER_MAGIC || addr == 0 || (addr & 7))
        return 0;

    mb2_info_t *mbi = (mb2_info_t *) addr;
    uintptr_t end = addr + mbi->total_size;
    int has_meminfo = 0;
    uint32_t highest = 0;   // end of the highest usable region below 4GB, in KB

    // Tags start after the 8 bytes header and are 8 bytes aligned
    mb2_tag_t *tag = (mb2_tag_t *) (addr + 8);
    while((uintptr_t) tag + sizeof(mb2_tag_t) <= end && tag->type != MB2_TAG_END) {
        switch(tag->type) {
            case MB2_TAG_BASIC_MEMINFO: {
                mb2_tag_basic_meminfo_t *mem = (mb2_tag_basic_meminfo_t *) tag;
                info->mem_lower = mem->mem_lower;
                info->mem_upper = mem->mem_upper;
                has_meminfo = 1;
                break;
            }
            case MB2_TAG_MMAP: {
                mb2_tag_mmap_t *mmap = (mb2_tag_mmap_t *) tag;
                uintptr_t entry = (uintptr_t) mmap + sizeof(mb2_tag_mmap_t);
                uintptr_t tag_end = (uintptr_t) tag + tag->size;
                if(mmap->entry_size < sizeof(mb2_mmap_entry_t))
                    break;
                for(; entry + mmap->entry_size <= tag_end && info->mmap_count < BOOT_MMAP_MAX; entry += mmap->entry_size) {
                    mb2_mmap_entry_t *e = (mb2_mmap_entry_t *) entry;
                    boot_mmap_entry_t *out = &info->mmap[info->mmap_count++];
                    // Convert to the Multiboot1 layout used by pmm_init
                    out->size = sizeof(boot_mmap_entry_t) - sizeof(uint32_t);
                    out->addr_low = (uint32_t) e->addr;
                    out->addr_high = (uint32_t) (e->addr >> 32);
                    out->len_low = (uint32_t) e->len;
                    out->len_high = (uint32_t) (e->len >> 32);
                    out->type = e->type;

                    uint64_t region_end = e->addr + e->len;
                    if(e->type == 1 && region_end <= 0x100000000ULL && (uint32_t) (region_end >> 10) > highest)
                        highest = (uint32_t) (region_end >> 10);
                }
                break;
            }
            case MB2_TAG_MODULE: {
                mb2_tag_module_t *mod = (mb2_tag_module_t *) tag;
                if(tag->size >= sizeof(mb2_tag_module_t) && info->mod_count++ == 0 &&
                   mod->mod_end > mod->mod_start) {
                    info->mod_start = mod->mod_start;
                    info->mod_end = mod->mod_end;
                }
                break;
            }
            case MB2_TAG_CMDLINE: {
                uint32_t len = tag->size - sizeof(mb2_tag_t);
                if(len >= sizeof(info->cmdline))
                    len = sizeof(info->cmdline) - 1;
                memcpy(info->cmdline, (uint8_t *) tag + sizeof(mb2_tag_t), len);
                info->cmdline[len] = 0;
                break;
            }
            case MB2_TAG_ACPI_OLD:
            case MB2_TAG_ACPI_NEW: {
                // The new one (with the XSDT) wins over the old one
                uint32_t len = tag->size - sizeof(mb2_tag_t);
                if(len > sizeof(info->rsdp))
                    len = sizeof(info->rsdp);
                if(len >= 20 && (tag->type == MB2_TAG_ACPI_NEW || info->rsdp_len == 0)) {
                    memcpy(info->rsdp, (uint8_t *) tag + sizeof(mb2_tag_t), len);
                    info->rsdp_len = len;
                }
                break;
            }
            case MB2_TAG_FRAMEBUFFER: {
                mb2_tag_framebuffer_t *fb = (mb2_tag_framebuffer_t *) tag;
                info->has_framebuffer = 1;
                info->fb_addr = fb->addr;
                info->fb_pitch = fb->pitch;
                info->fb_width = fb->width;
                info->fb_height = fb->height;
                info->fb_bpp = fb->bpp;
                info->fb_type = fb->fb_type;
                if(fb->fb_type == MB2_FRAMEBUFFER_TYPE_RGB && tag->size >= sizeof(mb2_tag_framebuffer_t)) {
                    info->fb_red_pos = fb->red_position;
                    info->fb_red_size = fb->red_size;
                    info->fb_green_pos = fb->green_position;
                    info->fb_green_size = fb->green_size;
                    info->fb_blue_pos = fb->blue_position;
                    info->fb_blue_size = fb->blue_size;
                } else {
                    // The usual layout: 0x00RRGGBB
                    info->fb_red_pos = 16;
                    info->fb_green_pos = 8;
                    info->fb_blue_pos = 0;
                    info->fb_red_size = info->fb_green_size = info->fb_blue_size = 8;
                }
                break;
            }
        }
        // Next tag: size rounded up to 8 bytes
        tag = (mb2_tag_t *) ((uintptr_t) tag + ((tag->size + 7) & ~7));
    }

    // Without the basic memory tag (UEFI) or with holes in memory (the basic tag only
    // counts up to the first hole) use the end of the highest usable region
    if(!has_meminfo)
        info->mem_lower = 640;
    if(highest > 1024 && highest - 1024 > info->mem_upper)
        info->mem_upper = highest - 1024;
    return 1;
}

int cmdline_get(const char *key, char *out, int len) {
    const char *s = get_boot_info()->cmdline;
    int klen = strlen((char *) key);
    while(*s) {
        while(*s == ' ')
            s++;
        const char *w = s;
        while(*s && *s != ' ')
            s++;
        if(strncmp((char *) w, (char *) key, klen) == 0 && (w + klen == s || w[klen] == '=')) {
            int n = 0;
            if(w[klen] == '=')
                for(const char *v = w + klen + 1; v < s && n < len - 1; v++)
                    out[n++] = *v;
            if(len > 0)
                out[n] = 0;
            return 1;
        }
    }
    return 0;
}
