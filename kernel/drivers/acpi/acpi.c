/*
 * ACPI tables
 *
 *  - the loader hands over the RSDP (ACPI 2.0+, checked in boot/ubs.c); its XSDT
 *    lists the tables; the DSDT and the FACS are added from the FADT. Every
 *    checksum is verified
 *  - MADT: processors, I/O APICs, interrupt overrides; FADT: power management
 *    registers, reset register; MCFG: PCI Express configuration space; HPET
 *  - switching off: AML namespace \_S5 package (SLP_TYP) written to PM1a/PM1b
 *    control with SLP_EN; reset: the FADT reset register
 *
 * Tables below 4GB are read through the direct map, the others are mapped.
 */

#include <kmsg.h>
#include <shared/string.h>
#include <mm/mm.h>
#include <mm/kheap.h>
#include <mm/paging.h>
#include <boot_info.h>
#include <drivers/acpi.h>
#include <drivers/aml.h>
#include <drivers/io.h>
#include <drivers/pci.h>
#include <proc/info.h>

static acpi_info_t info;
static acpi_table_t tables[ACPI_MAX_TABLES];
static int ntables = 0;

acpi_info_t *acpi_get_info() {
    return &info;
}

int acpi_table_count() {
    return ntables;
}

acpi_table_t *acpi_table(int index) {
    return (index >= 0 && index < ntables) ? &tables[index] : NULL;
}

acpi_table_t *acpi_find(const char *name) {
    for(int i = 0; i < ntables; i++)
        if(strcmp(tables[i].name, name) == 0)
            return &tables[i];
    return NULL;
}

uint8_t *acpi_rsdp_data(uint32_t *len) {
    boot_info_t *bi = get_boot_info();
    *len = bi->has_rsdp ? sizeof(bi->rsdp) : 0;
    return bi->has_rsdp ? bi->rsdp : NULL;
}

/**
 * Kernel address of physical memory (the direct map covers the first 4GB)
 */
static uint8_t *phys_map(uint64_t phys, uint64_t len) {
    if(len > ~0ULL - phys)
        return NULL;
    if(phys + len <= 0x100000000ULL)
        return (uint8_t *) PHYS_TO_VIRT(phys);
    return (uint8_t *) vmm_map_mmio(phys, len, 0);
}

static uint8_t sum(const uint8_t *p, uint32_t len) {
    uint8_t s = 0;
    for(uint32_t i = 0; i < len; i++)
        s += p[i];
    return s;
}

/**
 * Adds a table (mapped, checksum verified). Repeated signatures get a number
 */
static acpi_table_t *add_table(uint64_t phys) {
    if(phys == 0 || ntables >= ACPI_MAX_TABLES)
        return NULL;
    for(int i = 0; i < ntables; i++)
        if(tables[i].phys == phys)
            return &tables[i];      // the DSDT can be listed twice (DSDT and X_DSDT)
    acpi_header_t *h = (acpi_header_t *) phys_map(phys, sizeof(acpi_header_t));
    if(h == NULL)
        return NULL;
    uint32_t len = h->length;
    int is_facs = (strncmp(h->signature, "FACS", 4) == 0);
    if(len < (is_facs ? 8u : sizeof(acpi_header_t)) || len > 16 * 1024 * 1024)
        return NULL;
    uint8_t *data = phys_map(phys, len);
    if(data == NULL)
        return NULL;
    acpi_table_t *t = &tables[ntables++];
    memset(t, 0, sizeof(*t));
    memcpy(t->name, h->signature, 4);
    t->name[4] = 0;
    for(int k = 0; k < 4; k++)
        if(t->name[k] < 32 || t->name[k] > 126)
            t->name[k] = '?';
    // Numbered copies: SSDT, SSDT2, SSDT3...
    int same = 0;
    for(int i = 0; i < ntables - 1; i++)
        if(strncmp(tables[i].name, t->name, 4) == 0)
            same++;
    if(same)
        snprintf(t->name + 4, 4, "%d", same + 1);
    t->phys = phys;
    t->data = data;
    t->length = len;
    t->checksum_ok = is_facs ? 1 : (sum(data, len) == 0);     // the FACS has no checksum
    return t;
}

/* ------------------------------------------------------------------------- */
/* Table parsing                                                             */
/* ------------------------------------------------------------------------- */

// A CPU of the MADT, once (x2APIC firmwares may list a CPU in both forms)
static void madt_add_cpu(uint32_t apic_id, int capacity) {
    for(int i = 0; i < info.ncpus; i++)
        if(info.cpu_apic_id[i] == apic_id)
            return;
    if(info.ncpus < capacity)
        info.cpu_apic_id[info.ncpus++] = apic_id;
}

static void parse_madt(acpi_table_t *t) {
    if(t->length < 44 || info.lapic_addr)
        return;
    uint8_t *p = t->data;
    /* CPU entries are at least eight bytes. Allocate once even if the table
     * contains a mix of Local APIC and Local x2APIC entries. */
    int capacity = (t->length - 44) / 8;
    if(capacity)
        info.cpu_apic_id = kmalloc((size_t) capacity * sizeof(*info.cpu_apic_id));
    if(!info.cpu_apic_id) {
        if(capacity)
            printk(KERN_WARNING "ACPI: no memory for MADT CPU entries\n");
        capacity = 0;
    }
    info.lapic_addr = *(uint32_t *) (p + 36);
    for(int i = 0; i < 16; i++) {
        info.isa_gsi[i] = i;
        info.isa_flags[i] = 0;
    }
    uint32_t off = 44;
    while(off + 2 <= t->length) {
        uint8_t type = p[off], len = p[off + 1];
        if(len < 2 || off + len > t->length)
            break;
        uint8_t *e = p + off;
        if(type == 0 && len >= 8) {             // processor local APIC
            // Only the enabled ones: real firmwares also list "online capable" slots
            // (bit 1) for CPUs that are not there
            uint32_t flags = *(uint32_t *) (e + 4);
            if((flags & 1) && e[3] != 0xFF)
                madt_add_cpu(e[3], capacity);
        } else if(type == 9 && len >= 16) {     // processor local x2APIC (x2APIC firmwares)
            uint32_t id = *(uint32_t *) (e + 4), flags = *(uint32_t *) (e + 8);
            if((flags & 1) && id != 0xFFFFFFFFU)
                madt_add_cpu(id, capacity);
        } else if(type == 1 && len >= 12 && info.nioapic < ACPI_MAX_IOAPIC) {   // I/O APIC
            info.ioapic_id[info.nioapic] = e[2];
            info.ioapic_addr[info.nioapic] = *(uint32_t *) (e + 4);
            info.ioapic_gsi[info.nioapic] = *(uint32_t *) (e + 8);
            info.nioapic++;
        } else if(type == 2 && len >= 10 && e[2] == 0 && e[3] < 16) {   // ISA interrupt override
            info.isa_gsi[e[3]] = *(uint32_t *) (e + 4);
            info.isa_flags[e[3]] = *(uint16_t *) (e + 8);
        }
        off += len;
    }
}

static uint32_t gas_io_port(acpi_gas_t *g) {
    return (g->space == 1 && g->address < 0x10000) ? (uint32_t) g->address : 0;
}

static void parse_fadt(acpi_table_t *t) {
    uint8_t *p = t->data;
    uint32_t len = t->length;
    if(len < 80)
        return;
    info.has_fadt = 1;
    info.sci_irq = *(uint16_t *) (p + 46);
    info.smi_cmd = *(uint32_t *) (p + 48);
    info.acpi_enable = p[52];
    info.acpi_disable = p[53];
    info.pm1a_cnt = *(uint32_t *) (p + 64);
    info.pm1b_cnt = *(uint32_t *) (p + 68);
    info.pm_timer = *(uint32_t *) (p + 76);
    if(len > 108)
        info.century = p[108];
    if(len >= 111)
        info.boot_arch = *(uint16_t *) (p + 109);
    if(len >= 116)
        info.fadt_flags = *(uint32_t *) (p + 112);
    if(len >= 129) {
        memcpy(&info.reset_reg, p + 116, sizeof(acpi_gas_t));
        info.reset_value = p[128];
        info.has_reset = (info.fadt_flags & (1 << 10)) && info.reset_reg.address;
    }
    // 64 bit versions of the registers (ACPI 2.0+), used when the old ones are 0
    if(len >= 196) {
        if(info.pm1a_cnt == 0)
            info.pm1a_cnt = gas_io_port((acpi_gas_t *) (p + 172));
        if(info.pm1b_cnt == 0)
            info.pm1b_cnt = gas_io_port((acpi_gas_t *) (p + 184));
    }
    if(len >= 220 && info.pm_timer == 0)
        info.pm_timer = gas_io_port((acpi_gas_t *) (p + 208));

    // DSDT and FACS are not in the XSDT: they are found here
    uint64_t dsdt = *(uint32_t *) (p + 40);
    if(len >= 148 && *(uint64_t *) (p + 140))
        dsdt = *(uint64_t *) (p + 140);
    uint64_t facs = *(uint32_t *) (p + 36);
    if(len >= 140 && *(uint64_t *) (p + 132))
        facs = *(uint64_t *) (p + 132);
    add_table(dsdt);
    add_table(facs);
}

static void parse_mcfg(acpi_table_t *t) {
    for(uint32_t off = 44; off + 16 <= t->length && info.necam < ACPI_MAX_ECAM; off += 16) {
        uint8_t *e = t->data + off;
        info.ecam_base[info.necam] = *(uint64_t *) e;
        info.ecam_segment[info.necam] = *(uint16_t *) (e + 8);
        info.ecam_start[info.necam] = e[10];
        info.ecam_end[info.necam] = e[11];
        info.necam++;
    }
}

/* Compatibility fallback for firmware using AML outside the current subset.
 * Only read a bounded, literal S5 package from a checksum-valid table. This
 * is still a heuristic, not a namespace evaluation. */
static int legacy_s5_integer(const uint8_t **p, const uint8_t *end, uint8_t *out) {
    if(*p == end)
        return 0;
    unsigned n;
    uint64_t v = 0;
    switch(*(*p)++) {
    case 0: *out = 0; return 1;
    case 1: *out = 1; return 1;
    case 0x0a: n = 1; break;
    case 0x0b: n = 2; break;
    case 0x0c: n = 4; break;
    case 0x0e: n = 8; break;
    default: return 0;
    }
    if((size_t)(end - *p) < n)
        return 0;
    for(unsigned i = 0; i < n; ++i)
        v |= (uint64_t)*(*p)++ << (8 * i);
    if(v > 7)
        return 0;
    *out = v;
    return 1;
}

static int find_s5(acpi_table_t *t) {
    const uint8_t *p = t->data + sizeof(acpi_header_t);
    const uint8_t *end = t->data + t->length;
    while(end - p >= 7) {
        const uint8_t *q = p++;
        if(*q++ != 0x08)
            continue;
        if(*q == '\\')
            ++q;
        if(end - q < 6 || memcmp(q, "_S5_", 4) || q[4] != 0x12)
            continue;
        q += 5;
        const uint8_t *start = q;
        unsigned lead = *q++, follow = lead >> 6;
        if((follow && (lead & 0x30)) || (size_t)(end - q) < follow)
            continue;
        size_t length = lead & (follow ? 15 : 63);
        for(unsigned i = 0; i < follow; ++i)
            length |= (size_t)*q++ << (4 + 8 * i);
        if(length <= (size_t)(q - start) || length > (size_t)(end - start))
            continue;
        const uint8_t *limit = start + length;
        if(*q++ < 2)
            continue;
        uint8_t a, b;
        if(legacy_s5_integer(&q, limit, &a) && legacy_s5_integer(&q, limit, &b)) {
            info.s5_a = a;
            info.s5_b = b;
            info.has_s5 = 1;
            return 1;
        }
    }
    return 0;
}

static void acpi_init_aml(void) {
    acpi_table_t *dsdt = acpi_find("DSDT");
    aml_reset(dsdt && dsdt->checksum_ok ? dsdt->data[8] : 2);
    /* DSDT precedes SSDTs regardless of their position in the XSDT. */
    for(unsigned pass = 0; pass < 2; ++pass) {
        for(int i = 0; i < ntables; ++i) {
            acpi_table_t *t = &tables[i];
            if(strncmp(t->name, pass ? "SSDT" : "DSDT", 4))
                continue;
            if(!t->checksum_ok) {
                ++info.aml_failed;
                continue;
            }
            struct aml_load_error error;
            if(t->length < sizeof(acpi_header_t)) {
                ++info.aml_failed;
                continue;
            }
            int rc = aml_load_diagnostic(t->data + sizeof(acpi_header_t),
                              t->length - sizeof(acpi_header_t), &error);
            if(rc) {
                ++info.aml_failed;
                printk(KERN_WARNING "ACPI: AML %s rejected (%d), table offset 0x%x, opcode 0x%x, scope %s\n",
                       t->name, rc, (unsigned)(error.offset + sizeof(acpi_header_t)),
                       error.opcode, error.scope);
            } else {
                ++info.aml_loaded;
                info.aml_deferred += error.deferred_blocks;
                if(error.deferred_blocks || error.deferred_regions || error.opaque_fields)
                    printk(KERN_WARNING "ACPI: AML %s partial: %u deferred blocks, %u deferred regions, %u opaque fields\n",
                           t->name,error.deferred_blocks,error.deferred_regions,error.opaque_fields);
            }
        }
    }
    info.aml_objects = aml_node_count();
    struct aml_value value;
    uint64_t a, b;
    if(!aml_evaluate("\\_S5_", NULL, 0, &value) &&
       !aml_package_integer(&value, 0, &a) &&
       !aml_package_integer(&value, 1, &b) && a <= 7 && b <= 7) {
        info.s5_a = a;
        info.s5_b = b;
        info.has_s5 = 1;
    }
    if(!info.has_s5 && (info.aml_failed || info.aml_deferred)) {
        /* Preserve shutdown on existing hardware while the interpreter is
         * incomplete. Do not use the heuristic if structured loading worked. */
        for(int i = 0; i < ntables && !info.has_s5; ++i)
            if(tables[i].checksum_ok &&
               (!strncmp(tables[i].name, "DSDT", 4) ||
                !strncmp(tables[i].name, "SSDT", 4)))
                find_s5(&tables[i]);
        if(info.has_s5)
            printk(KERN_WARNING "ACPI: using legacy S5 fallback\n");
    }
    printk("ACPI: AML subset: %u loaded, %u rejected, %u objects\n",
           info.aml_loaded, info.aml_failed, info.aml_objects);
}

void acpi_init() {
    memset(&info, 0, sizeof(info));
    if(!get_boot_info()->has_rsdp) {
        printk(KERN_WARNING "ACPI: the loader gave no RSDP\n");
        return;
    }
    acpi_rsdp_t *r = (acpi_rsdp_t *) get_boot_info()->rsdp;
    info.present = 1;
    info.revision = r->revision;
    memcpy(info.oem_id, r->oem_id, 6);
    info.oem_id[6] = 0;

    acpi_table_t *rt = add_table(r->xsdt_address);
    if(rt == NULL || !rt->checksum_ok || memcmp(rt->name, "XSDT", 4)) {
        printk(KERN_ERR "ACPI: the XSDT can't be read\n");
        info.present = 0;
        return;
    }
    int n = (rt->length - sizeof(acpi_header_t)) / 8;
    const uint8_t *list = rt->data + sizeof(acpi_header_t);
    for(int i = 0; i < n; i++) {
        uint64_t addr;
        memcpy(&addr, list + i * 8, 8);     // not aligned
        add_table(addr);
    }

    // Parse what the kernel uses (the FADT adds the DSDT and the FACS)
    for(int i = 0; i < ntables; i++) {
        acpi_table_t *t = &tables[i];
        if(!t->checksum_ok) {
            printk(KERN_WARNING "ACPI: %s has a wrong checksum\n", t->name);
            continue;
        }
        if(strcmp(t->name, "APIC") == 0)
            parse_madt(t);
        else if(strcmp(t->name, "FACP") == 0)
            parse_fadt(t);
        else if(strcmp(t->name, "MCFG") == 0)
            parse_mcfg(t);
        else if(strcmp(t->name, "HPET") == 0 && t->length >= 56) {
            info.has_hpet = 1;
            info.hpet_addr = *(uint64_t *) (t->data + 44);
        }
    }
    acpi_init_aml();

    printk("ACPI (%s): %d tables, %d CPU%s, %d I/O APIC%s%s\n", info.oem_id, ntables, info.ncpus, info.ncpus == 1 ? "" : "s", info.nioapic,
           info.nioapic == 1 ? "" : "s", info.necam ? ", PCI Express" : "");
}

/* ------------------------------------------------------------------------- */
/* Power                                                                     */
/* ------------------------------------------------------------------------- */

/**
 * Switches to ACPI mode (the firmware still owns the power registers otherwise)
 */
static void acpi_enable() {
    if(!info.pm1a_cnt || (inportw(info.pm1a_cnt) & 1))
        return;     // SCI_EN already set
    if(!info.smi_cmd || !info.acpi_enable)
        return;     // hardware reduced or always in ACPI mode
    outportb(info.smi_cmd, info.acpi_enable);
    for(int i = 0; i < 300 && !(inportw(info.pm1a_cnt) & 1); i++)
        for(volatile int k = 0; k < 100000; k++);
}

int acpi_poweroff() {
    if(!info.present || !info.has_s5 || !info.pm1a_cnt)
        return 0;
    acpi_enable();
    outportw(info.pm1a_cnt, (info.s5_a << 10) | (1 << 13));    // SLP_TYPa | SLP_EN
    if(info.pm1b_cnt)
        outportw(info.pm1b_cnt, (info.s5_b << 10) | (1 << 13));
    for(volatile int k = 0; k < 10000000; k++);
    return 0;
}

int acpi_reset() {
    if(!info.present || !info.has_reset)
        return 0;
    acpi_gas_t *g = &info.reset_reg;
    if(g->space == 1) {
        outportb((uint16_t) g->address, info.reset_value);
    } else if(g->space == 0) {
        volatile uint8_t *reg = phys_map(g->address, 1);
        if(reg)
            *reg = info.reset_value;
    } else if(g->space == 2) {
        // PCI configuration space: device in bits 32-47, function 16-31, offset 0-15
        pci_config_write8(0, 0, (g->address >> 32) & 0x1F, (g->address >> 16) & 7,
                          g->address & 0xFFFF, info.reset_value);
    }
    for(volatile int k = 0; k < 10000000; k++);
    return 0;
}

// The RSDP (at 0: a copy from the loader), then the tables: the files of /dev/acpi
void acpi_tables_list(info_buf_t *b) {
    uint32_t rsdp_len;
    if(acpi_rsdp_data(&rsdp_len)) {
        mx_firmware_table_record_t *r = info_next(b);
        if(r) {
            strcpy(r->name, "RSDP");
            r->address = 0;
            r->length = rsdp_len;
            r->checksum_ok = 1;             // else it would not have been taken
        }
    }
    for(int i = 0; i < ntables; i++) {
        mx_firmware_table_record_t *r = info_next(b);
        if(r == NULL)
            continue;
        strlcpy(r->name, tables[i].name, sizeof(r->name));
        r->address = tables[i].phys;
        r->length = tables[i].length;
        r->checksum_ok = (uint32_t) tables[i].checksum_ok;
    }
}
