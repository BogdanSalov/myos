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

/*
 * ACPI tables
 *
 *  - the RSDP comes from the UBS loader or is
 *    looked for in the BIOS areas (EBDA, 0xE0000-0xFFFFF)
 *  - the XSDT (or the RSDT on ACPI 1.0) lists the tables; the DSDT and the FACS
 *    are added from the FADT. Every checksum is verified
 *  - MADT: processors, I/O APICs, interrupt overrides; FADT: power management
 *    registers, reset register; MCFG: PCI Express configuration space; HPET
 *  - switching off: \_S5 package of the DSDT (SLP_TYP) written to PM1a/PM1b
 *    control with SLP_EN; reset: the FADT reset register
 *
 * Tables below 4GB are read through the direct map, the others are mapped.
 */

#include <arch/x86_64/hal.h>
#include <shared/string.h>
#include <mm/mm.h>
#include <mm/kheap.h>
#include <mm/paging.h>
#include <boot_info.h>
#include <drivers/acpi.h>
#include <drivers/io.h>
#include <drivers/pci.h>
#include <proc/info.h>

static acpi_info_t info;
static acpi_table_t tables[ACPI_MAX_TABLES];
static int ntables = 0;
static uint8_t rsdp_copy[36];
static uint32_t rsdp_len = 0;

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
    *len = rsdp_len;
    return rsdp_len ? rsdp_copy : NULL;
}

/**
 * Kernel address of physical memory (the direct map covers the first 4GB)
 */
static uint8_t *phys_map(uint64_t phys, uint64_t len) {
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
/* Finding the RSDP                                                          */
/* ------------------------------------------------------------------------- */

static int rsdp_valid(uint8_t *p) {
    if(memcmp(p, "RSD PTR ", 8) != 0 || sum(p, 20) != 0)
        return 0;
    acpi_rsdp_t *r = (acpi_rsdp_t *) p;
    if(r->revision >= 2 && (r->length < 36 || r->length > 36 + 64 || sum(p, 36) != 0))
        return 0;
    return 1;
}

static uint64_t rsdp_scan(uint64_t start, uint64_t len) {
    uint8_t *p = (uint8_t *) PHYS_TO_VIRT(start);
    for(uint64_t off = 0; off + 20 <= len; off += 16)
        if(rsdp_valid(p + off))
            return start + off;
    return 0;
}

static int find_rsdp() {
    boot_info_t *bi = get_boot_info();
    if(bi->rsdp_len >= 20 && rsdp_valid(bi->rsdp)) {
        memcpy(rsdp_copy, bi->rsdp, bi->rsdp_len);
        rsdp_len = bi->rsdp_len;
        info.rsdp_phys = 0;
        return 1;
    }
    // BIOS: the first KB of the EBDA, then the BIOS ROM area
    uint64_t ebda = (uint64_t) (*(uint16_t *) PHYS_TO_VIRT(0x40E)) << 4;
    uint64_t found = 0;
    if(ebda >= 0x80000 && ebda < 0xA0000)
        found = rsdp_scan(ebda, 1024);
    if(!found)
        found = rsdp_scan(0xE0000, 0x20000);
    if(!found)
        return 0;
    acpi_rsdp_t *r = (acpi_rsdp_t *) PHYS_TO_VIRT(found);
    rsdp_len = (r->revision >= 2) ? 36 : 20;
    memcpy(rsdp_copy, r, rsdp_len);
    info.rsdp_phys = found;
    return 1;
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
    info.legacy_pic = *(uint32_t *) (p + 40) & 1;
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

/**
 * Value of an AML integer at p (ZeroOp, OneOp, BytePrefix). Moves p after it
 */
static int aml_byte(uint8_t **p, uint8_t *end, uint8_t *out) {
    if(*p >= end)
        return 0;
    uint8_t op = **p;
    if(op == 0x00 || op == 0x01) {          // Zero, One
        *out = op;
        (*p)++;
        return 1;
    }
    if(op == 0x0A && *p + 1 < end) {        // BytePrefix
        *out = (*p)[1];
        *p += 2;
        return 1;
    }
    if(op == 0x0B && *p + 2 < end) {        // WordPrefix
        *out = (*p)[1];
        *p += 3;
        return 1;
    }
    if(op == 0x0C && *p + 4 < end) {        // DWordPrefix
        *out = (*p)[1];
        *p += 5;
        return 1;
    }
    return 0;
}

/**
 * Finds Name(_S5_, Package() {SLP_TYPa, SLP_TYPb, ...}) in an AML table
 */
static int find_s5(acpi_table_t *t) {
    uint8_t *p = t->data + sizeof(acpi_header_t);
    uint8_t *end = t->data + t->length;
    for(; p + 8 < end; p++) {
        if(memcmp(p, "_S5_", 4) != 0)
            continue;
        // NameOp before the name (directly or "\_S5_")
        if(!(p[-1] == 0x08 || (p[-1] == '\\' && p[-2] == 0x08)))
            continue;
        uint8_t *q = p + 4;
        if(*q != 0x12)                      // PackageOp
            continue;
        q++;
        q += ((*q >> 6) & 3) + 1;           // PkgLength: 1 to 4 bytes
        q++;                                // NumElements
        if(aml_byte(&q, end, &info.s5_a) && aml_byte(&q, end, &info.s5_b)) {
            info.has_s5 = 1;
            return 1;
        }
    }
    return 0;
}

void acpi_init() {
    memset(&info, 0, sizeof(info));
    if(!find_rsdp()) {
        printk(KERN_WARNING "ACPI: no RSDP found\n");
        return;
    }
    acpi_rsdp_t *r = (acpi_rsdp_t *) rsdp_copy;
    info.present = 1;
    info.revision = r->revision;
    memcpy(info.oem_id, r->oem_id, 6);
    info.oem_id[6] = 0;

    // The root table: XSDT (64 bit addresses) if there is one
    uint64_t root;
    int entry;
    if(r->revision >= 2 && rsdp_len >= 36 && r->xsdt_address) {
        root = r->xsdt_address;
        entry = 8;
        info.xsdt = 1;
    } else {
        root = r->rsdt_address;
        entry = 4;
    }
    info.root_phys = root;
    acpi_table_t *rt = add_table(root);
    if(rt == NULL) {
        printk(KERN_ERR "ACPI: the root table can't be read\n");
        info.present = 0;
        return;
    }
    int n = (rt->length - sizeof(acpi_header_t)) / entry;
    uint8_t *list = rt->data + sizeof(acpi_header_t);
    for(int i = 0; i < n; i++) {
        uint64_t addr = (entry == 8) ? *(uint64_t *) (list + i * 8) : *(uint32_t *) (list + i * 4);
        add_table(addr);
    }

    // Parse what the kernel uses (the FADT adds the DSDT and the FACS)
    for(int i = 0; i < ntables; i++) {
        acpi_table_t *t = &tables[i];
        if(!t->checksum_ok && strncmp(t->name, "FACS", 4) != 0)
            printk(KERN_WARNING "ACPI: %s has a wrong checksum\n", t->name);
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
    for(int i = 0; i < ntables && !info.has_s5; i++)
        if(strncmp(tables[i].name, "DSDT", 4) == 0 || strncmp(tables[i].name, "SSDT", 4) == 0)
            find_s5(&tables[i]);

    printk("ACPI %s (%s): %d tables, %d CPU%s, %d I/O APIC%s%s\n", r->revision >= 2 ? "2.0+" : "1.0",
           info.oem_id, ntables, info.ncpus, info.ncpus == 1 ? "" : "s", info.nioapic,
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

// The RSDP (at 0: the loader gave a copy), then the tables: the files of /dev/acpi
void acpi_tables_list(info_buf_t *b) {
    if(rsdp_len) {
        mx_firmware_table_record_t *r = info_next(b);
        if(r) {
            strcpy(r->name, "RSDP");
            r->address = info.rsdp_phys;
            r->length = rsdp_len;
            r->checksum_ok = 1;             // else it would not have been taken
        }
    }
    for(int i = 0; i < ntables; i++) {
        mx_firmware_table_record_t *r = info_next(b);
        if(r == NULL)
            continue;
        strncpy(r->name, tables[i].name, sizeof(r->name) - 1);
        r->address = tables[i].phys;
        r->length = tables[i].length;
        r->checksum_ok = (uint32_t) tables[i].checksum_ok;
    }
}
