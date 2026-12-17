// UBS 1.0 CHP consumer for the bundled x86-64 UEFI producer.
#include <boot_info.h>
#include <shared/string.h>

enum {
    ROOT_SIZE = 72,
    RECORD_SIZE = 24,
    HANDOFF_LIMIT = 256 * 1024,
    RDR = 5,
    FRAMEBUFFER = 10,
    VELDAN_RSDP = 0x80005641,
    MYOS_ARGUMENTS = 0x80004d59
};

static uint16_t le16(const uint8_t *p) {
    return p[0] | (uint16_t)p[1] << 8;
}

static uint32_t le32(const uint8_t *p) {
    return le16(p) | (uint32_t)le16(p + 2) << 16;
}

static uint64_t le64(const uint8_t *p) {
    return le32(p) | (uint64_t)le32(p + 4) << 32;
}

static int checksum(const uint8_t *bytes, unsigned count) {
    uint8_t sum = 0;
    for(unsigned i = 0; i < count; ++i)
        sum += bytes[i];
    return sum == 0;
}

static int add_ram(boot_info_t *info, const uint8_t *record, uint64_t *total_kb) {
    // Only exclusively transferred, kernel-owned physical RAM with ALLOCATE.
    if(le16(record + 32) != 1 || le16(record + 34) != 1 ||
       le16(record + 36) != 1 || le16(record + 38) != 1 ||
       le16(record + 56) != 1 || le16(record + 58) != 2 ||
       (le32(record + 60) & 0x1b) != 0x1b || le16(record + 64) != 0 ||
       le16(record + 66) != 2 || le16(record + 70) != 5 || le64(record + 72))
        return 1;

    uint64_t base = le64(record + 40);
    uint64_t length = le64(record + 48);
    if(!length || ((base | length) & 4095) || base + length < base ||
       info->mmap_count == BOOT_MMAP_MAX)
        return 0;
    for(unsigned i = 0; i < info->mmap_count; ++i) {
        const boot_mmap_entry_t *other = &info->mmap[i];
        uint64_t start = (uint64_t)other->addr_high << 32 | other->addr_low;
        uint64_t size = (uint64_t)other->len_high << 32 | other->len_low;
        if(base < start + size && start < base + length)
            return 0;
    }
    info->mmap[info->mmap_count++] = (boot_mmap_entry_t){
        .size = sizeof(boot_mmap_entry_t) - sizeof(uint32_t),
        .addr_low = (uint32_t)base, .addr_high = base >> 32,
        .len_low = (uint32_t)length, .len_high = length >> 32, .type = 1
    };
    *total_kb += length >> 10;
    return 1;
}

static int decode_framebuffer(boot_info_t *info, const uint8_t *fb, const uint8_t *resource) {
    // The bundled producer describes an identity-mapped GOP resource.
    if(!resource || le16(resource + 34) != 1 || le16(resource + 36) != 3 ||
       le16(resource + 38) != 1 || (le32(resource + 60) & 3) != 3)
        return 0;
    uint64_t base = le64(resource + 40), size = le64(resource + 48);
    uint64_t offset = le64(fb + 40);
    uint32_t width = le32(fb + 48), height = le32(fb + 52), pitch = le32(fb + 56);
    uint64_t extent = (uint64_t)pitch * height;
    if(!base || !width || !height || (uint64_t)width * 4 > pitch ||
       base + size < base || offset > size || extent > size - offset)
        return 0;

    uint32_t masks[] = { le32(fb + 60), le32(fb + 64), le32(fb + 68) };
    uint8_t positions[3], widths[3];
    uint32_t used = 0;
    for(unsigned i = 0; i < 3; ++i) {
        if(!masks[i] || (used & masks[i]))
            return 0;
        positions[i] = __builtin_ctz(masks[i]);
        uint32_t value = masks[i] >> positions[i];
        widths[i] = 0;
        for(uint32_t bits = value; bits; bits >>= 1)
            ++widths[i];
        if(widths[i] > 8 || value != (1U << widths[i]) - 1)
            return 0;
        used |= masks[i];
    }
    info->has_framebuffer = 1;
    info->fb_type = BOOT_FRAMEBUFFER_RGB;
    info->fb_bpp = 32;
    info->fb_addr = base + offset;
    info->fb_width = width;
    info->fb_height = height;
    info->fb_pitch = pitch;
    info->fb_red_pos = positions[0];
    info->fb_green_pos = positions[1];
    info->fb_blue_pos = positions[2];
    info->fb_red_size = widths[0];
    info->fb_green_size = widths[1];
    info->fb_blue_size = widths[2];
    return 1;
}

int ubs_parse(const void *root, boot_info_t *info) {
    static const uint8_t signature[] = { 'U', 'B', 'S', 0, 13, 10, 26, 10 };
    const uint8_t *bytes = root;
    memset(info, 0, sizeof(*info));
    if(!bytes || memcmp(bytes, signature, sizeof(signature)) ||
       le32(bytes + 8) != 1 || le32(bytes + 12) != ROOT_SIZE ||
       le64(bytes + 24) != ROOT_SIZE || le32(bytes + 44) != 1 ||
       le32(bytes + 48) != 1 || le32(bytes + 52) != 0x10001 ||
       le32(bytes + 56) != 0x10001 || le32(bytes + 60) != 1 ||
       le32(bytes + 64) != 1 || le32(bytes + 68) != 1)
        return 0;
    uint64_t total = le64(bytes + 16);
    uint32_t count = le32(bytes + 40);
    if(total < ROOT_SIZE || total > HANDOFF_LIMIT ||
       le64(bytes + 32) != total - ROOT_SIZE || count > (total - ROOT_SIZE) / RECORD_SIZE)
        return 0;

    const uint8_t *fb = NULL;
    uint64_t total_kb = 0;
    uint32_t required = 0;
    int have_args = 0;
    uint64_t offset = ROOT_SIZE;
    for(uint32_t i = 0; i < count; ++i) {
        if(total - offset < RECORD_SIZE)
            return 0;
        const uint8_t *record = bytes + offset;
        uint32_t type = le32(record), size = le32(record + 12);
        uint16_t flags = le16(record + 10);
        if(size < RECORD_SIZE || size > total - offset || le32(record + 4) != 1 ||
           le16(record + 8) != RECORD_SIZE || flags > 1 ||
           !le32(record + 16) || le32(record + 20))
            return 0;
        if((type >= 1 && type <= 4) || type == 6) {
            if(!flags || (required & (1U << type)))
                return 0;
            required |= 1U << type;
        } else if(type == RDR) {
            if(size < 136 || !add_ram(info, record, &total_kb))
                return 0;
        } else if(type == FRAMEBUFFER) {
            if(fb || size != 80)
                return 0;
            fb = record;
        } else if(type == VELDAN_RSDP) {
            if(info->rsdp_len || size != 60 || memcmp(record + 24, "RSD PTR ", 8) ||
               record[39] < 2 || le32(record + 44) != 36 ||
               !checksum(record + 24, 20) || !checksum(record + 24, 36))
                return 0;
            memcpy(info->rsdp, record + 24, 36);
            info->rsdp_len = 36;
        } else if(type == MYOS_ARGUMENTS) {
            if(have_args || size - RECORD_SIZE >= sizeof(info->cmdline))
                return 0;
            have_args = 1;
            for(uint32_t j = RECORD_SIZE; j < size; ++j)
                if(record[j] < ' ' || record[j] > '~')
                    return 0;
            memcpy(info->cmdline, record + RECORD_SIZE, size - RECORD_SIZE);
        } else if(type == 7 || (flags && !(type >= 8 && type <= 13))) {
            return 0;
        }
        offset += size;
        if(i + 1 < count) {
            uint64_t next = (offset + 7) & ~7ULL;
            if(next > total)
                return 0;
            while(offset < next)
                if(bytes[offset++])
                    return 0;
        }
    }
    if(offset != total || required != 0x5e || !info->mmap_count)
        return 0;
    info->mem_upper = total_kb > 0xffffffffU ? 0xffffffffU : total_kb;
    if(fb) {
        for(offset = ROOT_SIZE; offset < total;) {
            const uint8_t *record = bytes + offset;
            if(le32(record) == RDR && le64(record + 24) == le64(fb + 32))
                return decode_framebuffer(info, fb, record);
            offset = (offset + le32(record + 12) + 7) & ~7ULL;
        }
        return 0;
    }
    return 1;
}
