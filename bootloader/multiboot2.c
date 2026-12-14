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

#define MB2_INFO_MIN_SIZE       16U
#define MB2_TAG_MIN_SIZE        8U
#define MB2_MMAP_MIN_ENTRY      24U
#define MB2_UINTPTR_MAX         ((uintptr_t) ~(uintptr_t) 0)
#define MB2_UINT64_MAX          ((uint64_t) ~(uint64_t) 0)

static int range_valid(uintptr_t base, uint64_t size, uintptr_t limit) {
    return base <= limit && size <= (uint64_t) (limit - base);
}

static int rsdp_checksum(const uint8_t *p, uint32_t len) {
    uint8_t sum = 0;
    for(uint32_t i = 0; i < len; i++)
        sum = (uint8_t) (sum + p[i]);
    return sum == 0;
}

/**
 * Copies what the kernel needs out of the Multiboot2 boot information.
 * Returns 0 for malformed or incomplete boot information. In particular, a
 * truncated memory map is rejected: the PMM must never treat an incomplete map
 * as authoritative.
 */
int multiboot2_parse(uint32_t magic, uintptr_t addr, boot_info_t *info) {
    if(info == NULL)
        return 0;
    memset(info, 0, sizeof(*info));

    if(magic != MULTIBOOT2_BOOTLOADER_MAGIC || addr == 0 || (addr & 7))
        return 0;

    /* The Multiboot2 structure is addressed by a 32-bit physical pointer here. */
    if(addr > MB2_UINTPTR_MAX - MB2_INFO_MIN_SIZE)
        return 0;

    mb2_info_t *mbi = (mb2_info_t *) addr;
    uint32_t total_size = mbi->total_size;
    if(total_size < MB2_INFO_MIN_SIZE || (total_size & 7) != 0 ||
       !range_valid(addr, total_size, MB2_UINTPTR_MAX))
        return 0;

    uintptr_t end = addr + total_size;
    uintptr_t pos = addr + sizeof(*mbi);
    int has_meminfo = 0;
    int has_mmap = 0;
    int has_end = 0;
    uint64_t highest = 0; /* End of highest usable region below the 64 GiB direct map, in KB. */

    while(pos <= end && end - pos >= MB2_TAG_MIN_SIZE) {
        mb2_tag_t *tag = (mb2_tag_t *) pos;
        uint32_t tag_size = tag->size;

        if(tag_size < MB2_TAG_MIN_SIZE || tag_size > end - pos)
            return 0;

        if(tag->type == MB2_TAG_END) {
            if(tag_size != MB2_TAG_MIN_SIZE || pos + tag_size != end)
                return 0;
            has_end = 1;
            break;
        }

        uint32_t payload_size = tag_size - MB2_TAG_MIN_SIZE;
        switch(tag->type) {
            case MB2_TAG_BASIC_MEMINFO: {
                if(tag_size < sizeof(mb2_tag_basic_meminfo_t))
                    return 0;
                mb2_tag_basic_meminfo_t *mem = (mb2_tag_basic_meminfo_t *) tag;
                info->mem_lower = mem->mem_lower;
                info->mem_upper = mem->mem_upper;
                has_meminfo = 1;
                break;
            }

            case MB2_TAG_MMAP: {
                if(tag_size < sizeof(mb2_tag_mmap_t))
                    return 0;
                mb2_tag_mmap_t *mmap = (mb2_tag_mmap_t *) tag;
                uint32_t entries_size = tag_size - sizeof(mb2_tag_mmap_t);
                if(mmap->entry_size < MB2_MMAP_MIN_ENTRY ||
                   entries_size % mmap->entry_size != 0)
                    return 0;

                has_mmap = 1;
                uint32_t count = entries_size / mmap->entry_size;
                if(count > BOOT_MMAP_MAX - info->mmap_count)
                    return 0;

                uintptr_t entry = pos + sizeof(mb2_tag_mmap_t);
                for(uint32_t i = 0; i < count; i++, entry += mmap->entry_size) {
                    mb2_mmap_entry_t *e = (mb2_mmap_entry_t *) entry;
                    if(e->len > MB2_UINT64_MAX - e->addr)
                        return 0;

                    boot_mmap_entry_t *out = &info->mmap[info->mmap_count++];
                    out->size = sizeof(*out) - sizeof(uint32_t);
                    out->addr_low = (uint32_t) e->addr;
                    out->addr_high = (uint32_t) (e->addr >> 32);
                    out->len_low = (uint32_t) e->len;
                    out->len_high = (uint32_t) (e->len >> 32);
                    out->type = e->type;

                    uint64_t region_end = e->addr + e->len;
                    if(e->type == 1 && e->addr < 0x1000000000ULL) {
                        if(region_end > 0x1000000000ULL)
                            region_end = 0x1000000000ULL;
                        if((region_end >> 10) > highest)
                            highest = region_end >> 10;
                    }
                }
                break;
            }

            case MB2_TAG_MODULE: {
                if(tag_size < sizeof(mb2_tag_module_t))
                    return 0;
                mb2_tag_module_t *mod = (mb2_tag_module_t *) tag;
                info->mod_count++;
                if(info->mod_end <= info->mod_start &&
                   mod->mod_end > mod->mod_start) {
                    info->mod_start = mod->mod_start;
                    info->mod_end = mod->mod_end;
                }
                break;
            }

            case MB2_TAG_CMDLINE: {
                const uint8_t *src = (const uint8_t *) tag + MB2_TAG_MIN_SIZE;
                uint32_t len = payload_size;
                if(len >= sizeof(info->cmdline))
                    len = sizeof(info->cmdline) - 1;
                memcpy(info->cmdline, src, len);
                info->cmdline[len] = 0;
                break;
            }

            case MB2_TAG_ACPI_OLD:
            case MB2_TAG_ACPI_NEW: {
                const uint8_t *src = (const uint8_t *) tag + MB2_TAG_MIN_SIZE;
                uint32_t len = payload_size;
                if(len > sizeof(info->rsdp))
                    len = sizeof(info->rsdp);
                if(len >= 20 && rsdp_checksum(src, 20) &&
                   (tag->type == MB2_TAG_ACPI_NEW || info->rsdp_len == 0)) {
                    if(tag->type == MB2_TAG_ACPI_NEW) {
                        if(len < 36 || src[15] < 2)
                            break;
                        uint32_t rsdp_len;
                        memcpy(&rsdp_len, src + 20, sizeof(rsdp_len));
                        if(rsdp_len < 36 || rsdp_len > len ||
                           !rsdp_checksum(src, rsdp_len))
                            break;
                        len = rsdp_len;
                    }
                    memcpy(info->rsdp, src, len);
                    info->rsdp_len = len;
                }
                break;
            }

            case MB2_TAG_FRAMEBUFFER: {
                if(tag_size < 32)
                    return 0;
                mb2_tag_framebuffer_t *fb = (mb2_tag_framebuffer_t *) tag;
                if(fb->width == 0 || fb->height == 0 || fb->pitch == 0 ||
                   fb->addr > MB2_UINT64_MAX - (uint64_t) fb->pitch * fb->height)
                    break;
                if(fb->fb_type == MB2_FRAMEBUFFER_TYPE_RGB) {
                    if(tag_size < sizeof(mb2_tag_framebuffer_t) ||
                       fb->red_size == 0 || fb->green_size == 0 || fb->blue_size == 0 ||
                       fb->red_position + fb->red_size > fb->bpp ||
                       fb->green_position + fb->green_size > fb->bpp ||
                       fb->blue_position + fb->blue_size > fb->bpp)
                        break;
                    info->fb_red_pos = fb->red_position;
                    info->fb_red_size = fb->red_size;
                    info->fb_green_pos = fb->green_position;
                    info->fb_green_size = fb->green_size;
                    info->fb_blue_pos = fb->blue_position;
                    info->fb_blue_size = fb->blue_size;
                } else if(fb->fb_type == MB2_FRAMEBUFFER_TYPE_INDEXED ||
                          fb->fb_type == MB2_FRAMEBUFFER_TYPE_EGA_TEXT) {
                    /* The kernel's current framebuffer path expects RGB pixels. */
                    break;
                } else {
                    break;
                }
                info->has_framebuffer = 1;
                info->fb_addr = fb->addr;
                info->fb_pitch = fb->pitch;
                info->fb_width = fb->width;
                info->fb_height = fb->height;
                info->fb_bpp = fb->bpp;
                info->fb_type = fb->fb_type;
                break;
            }
        }

        uint32_t step = (tag_size + 7U) & ~7U;
        if(step < tag_size || step > end - pos)
            return 0;
        pos += step;
    }

    if(!has_end || !has_mmap || info->mmap_count == 0)
        return 0;

    /* Without basic meminfo, use the usable low-memory map as a conservative fallback. */
    if(!has_meminfo)
        info->mem_lower = 640;
    if(highest > 1024 && highest - 1024 > info->mem_upper)
        info->mem_upper = (uint32_t) (highest - 1024);

    return 1;
}

int cmdline_get(const char *key, char *out, int len) {
    if(key == NULL || out == NULL || len <= 0)
        return 0;

    const char *s = get_boot_info()->cmdline;
    int klen = strlen((char *) key);
    if(klen == 0)
        return 0;

    while(*s) {
        while(*s == ' ')
            s++;
        const char *w = s;
        while(*s && *s != ' ')
            s++;
        if(strncmp((char *) w, (char *) key, klen) == 0 &&
           (w + klen == s || w[klen] == '=')) {
            int n = 0;
            if(w + klen < s && w[klen] == '=')
                for(const char *v = w + klen + 1; v < s && n < len - 1; v++)
                    out[n++] = *v;
            out[n] = 0;
            return 1;
        }
    }
    return 0;
}
