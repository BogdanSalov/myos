// UBS 1.0 CHP consumer for the bundled x86-64 UEFI producer.
#include <boot_info.h>
#include <shared/string.h>
#include <arch/x86_64/memory_layout.h>

enum {
    ROOT_SIZE = 72,
    RECORD_SIZE = 24,
    HANDOFF_LIMIT = 256 * 1024,
    RDR = 5,
    FRAMEBUFFER = 10,
    VELDAN_RSDP = 0x80005641,
    MYOS_ARGUMENTS = 0x80004d59,
    MYOS_GPU_TMR = 0x80004d54,
    MYOS_MEMORY = 0x80004d4d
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

static int add_ram(boot_info_t *info, const uint8_t *record) {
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
       info->ram_count == BOOT_RAM_MAX)
        return 0;
    for(unsigned i = 0; i < info->ram_count; ++i) {
        const ram_range_t *other = &info->ram[i];
        if(base < other->base + other->size && other->base < base + length)
            return 0;
    }
    info->ram[info->ram_count++] = (ram_range_t){ .base = base, .size = length };
    info->ram_kb += length >> 10;
    return 1;
}

static unsigned memory_class(uint32_t type, uint16_t reservation) {
    if(reservation) return 3;
    switch(type) {
    case 7: return 1;
    case 1: case 2: return 3;
    case 3: case 4: case 5: case 6: return 4;
    case 9: case 10: return 2;
    case 14: return 5;
    case 11: return 6;
    case 8: return 7;
    case 0: case 12: case 13: case 15: return 8;
    default: return 0;
    }
}
static int decode_memory(boot_info_t *info,const uint8_t *record,uint32_t size) {
    if(info->has_memory_inventory || size<40 || le32(record+16)!=0x4d4d0001 ||
       le16(record+28)!=40 || le16(record+30) || le64(record+32)) return 0;
    uint32_t n=le32(record+24);
    if(!n || n>BOOT_MEMORY_MAX || size!=40+n*40) return 0;
    uint64_t end=0;
    for(uint32_t i=0;i<n;i++) {
        const uint8_t *p=record+40+i*40;
        uint64_t base=le64(p),len=le64(p+8);
        uint32_t type=le32(p+24);
        uint16_t cls=le16(p+28),res=le16(p+30),flags=le16(p+32);
        unsigned expected=res?BOOT_MEMORY_LOADER_RESERVED:(type==7?BOOT_MEMORY_ALLOCATOR:0);
        if(!len || ((base|len)&4095) || len>~0ULL-base || base<end ||
           res>12 || cls!=memory_class(type,res) || flags!=expected ||
           le16(p+34) || le32(p+36)) return 0;
        info->memory[i]=(boot_memory_range_t){.base=base,.size=len,.attributes=le64(p+16),
            .type=type,.classification=cls,.reservation=res,.flags=flags};
        end=base+len;
    }
    info->memory_count=n;
    info->has_memory_inventory=1;
    return 1;
}
static int memory_covers(const boot_info_t *info,uint64_t base,uint64_t size,uint32_t type,
                         uint16_t required,uint16_t forbidden) {
    if(!info->has_memory_inventory || !size || size>~0ULL-base) return 0;
    uint64_t end=base+size, at=base;
    for(uint32_t i=0;i<info->memory_count && at<end;i++) {
        const boot_memory_range_t *r=&info->memory[i];
        uint64_t next=r->base+r->size;
        if(next<=at) continue;
        if(r->base>at || r->type!=type || (r->flags&required)!=required || (r->flags&forbidden))
            return 0;
        at=next;
    }
    return at>=end;
}
int boot_memory_covers(uint64_t base,uint64_t size,uint32_t type,uint16_t required,uint16_t forbidden) {
    return memory_covers(get_boot_info(),base,size,type,required,forbidden);
}
static int overlaps(uint64_t a,uint64_t n,uint64_t b,uint64_t m) {
    return n && m && (a<=b ? b-a<n : a-b<m);
}
/* VT-d RMRR must be reserved or EFI runtime according to firmware. Runtime
 * is reported separately, not automatically safe to map into a driver domain.
 * NVS may also be nonallocatable, but is not by itself requester authority. */
enum boot_dma_memory boot_memory_dma_evidence(uint64_t base,uint64_t size) {
    const boot_info_t *b=get_boot_info();
    if(!size || ((base|size)&4095) || size>~0ULL-base) return BOOT_DMA_INVALID;
    if(overlaps(base,size,0,KERNEL_SPACE_END)) return BOOT_DMA_CONFLICT;
    if(b->has_framebuffer && overlaps(base,size,b->fb_addr,(uint64_t)b->fb_pitch*b->fb_height))
        return BOOT_DMA_CONFLICT;
    if(b->gpu_tmr.valid && overlaps(base,size,b->gpu_tmr.physical,b->gpu_tmr.size))
        return BOOT_DMA_CONFLICT;
    for(uint32_t i=0;i<b->ram_count;i++)
        if(overlaps(base,size,b->ram[i].base,b->ram[i].size)) return BOOT_DMA_CONFLICT;
    if(!b->has_memory_inventory) return BOOT_DMA_UNREPORTED;
    uint64_t end=base+size,at=base;
    int runtime=0;
    for(uint32_t i=0;i<b->memory_count && at<end;i++) {
        const boot_memory_range_t *r=&b->memory[i];
        uint64_t next=r->base+r->size;
        if(next<=at) continue;
        if(r->base>at) return BOOT_DMA_UNREPORTED;
        if(r->flags || r->reservation) return BOOT_DMA_CONFLICT;
        if(r->type==5 || r->type==6 || (r->attributes&(1ULL<<63))) {
            /* Runtime code is not a suitable DMA buffer; record it as
             * conflicting, even when the firmware sets EFI_MEMORY_RUNTIME. */
            if(r->type!=6 && r->type!=0 && r->type!=10) return BOOT_DMA_CONFLICT;
            runtime=1;
        } else if(r->type!=0 && r->type!=10) return BOOT_DMA_CONFLICT;
        at=next;
    }
    if(at<end) return BOOT_DMA_UNREPORTED;
    return runtime?BOOT_DMA_RUNTIME:BOOT_DMA_RESERVED;
}
/* RDRs remain the only allocator ownership grants; require exact agreement
 * between the observational inventory and the union of allocatable RDRs. */
static int inventory_agrees(const boot_info_t *info) {
    if(!info->has_memory_inventory) return 1; /* legacy loader */
    uint64_t observed=0, granted=0;
    for(uint32_t i=0;i<info->memory_count;i++) {
        const boot_memory_range_t *r=&info->memory[i];
        if(r->flags&BOOT_MEMORY_ALLOCATOR) {
            if(r->size>~0ULL-observed) return 0;
            observed+=r->size;
        }
    }
    for(uint32_t i=0;i<info->ram_count;i++) {
        const ram_range_t *r=&info->ram[i];
        if(!memory_covers(info,r->base,r->size,7,BOOT_MEMORY_ALLOCATOR,BOOT_MEMORY_LOADER_RESERVED) ||
           r->size>~0ULL-granted) return 0;
        granted+=r->size;
    }
    return observed==granted;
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
            if(size < 136 || !add_ram(info, record))
                return 0;
        } else if(type == FRAMEBUFFER) {
            if(fb || size != 80)
                return 0;
            fb = record;
        } else if(type == VELDAN_RSDP) {
            if(info->has_rsdp || size != 60 || memcmp(record + 24, "RSD PTR ", 8) ||
               record[39] < 2 || le32(record + 44) != 36 ||
               !checksum(record + 24, 20) || !checksum(record + 24, 36))
                return 0;
            memcpy(info->rsdp, record + 24, 36);
            info->has_rsdp = 1;
        } else if(type == MYOS_MEMORY) {
            if(flags || !decode_memory(info,record,size)) return 0;
        } else if(type == MYOS_GPU_TMR) {
            /* Optional vendor record v1, exact 64-byte wire format.
             * Only a producer with device-specific ownership knowledge
             * may emit it; bundled UEFI producer intentionally does not. */
            if(flags || info->gpu_tmr.valid || size != 64 ||
               le32(record+28)!=3 || le64(record+56))
                return 0;
            uint64_t off=le64(record+32),pa=le64(record+40),n=le64(record+48);
            if(n!=0x400000ULL || ((off|pa)&(n-1)) || !pa ||
               off>~(uint64_t)0-n || pa>~(uint64_t)0-n)
                return 0;
            info->gpu_tmr=(boot_gpu_tmr_t){.segment=le16(record+24),
                .bus=record[26],.devfn=record[27],.offset=off,
                .physical=pa,.size=n,.valid=1};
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
    if(offset != total || required != 0x5e || !info->ram_count || !inventory_agrees(info))
        return 0;
    if(info->gpu_tmr.valid) {
        const boot_gpu_tmr_t *t=&info->gpu_tmr;
        for(unsigned i=0;i<info->ram_count;i++) {
            const ram_range_t *r=&info->ram[i];
            if(t->physical<r->base+r->size && r->base<t->physical+t->size)return 0;
        }
    }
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
