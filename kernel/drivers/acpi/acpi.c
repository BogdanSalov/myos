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
#include <fs/textbuf.h>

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

static const struct {
    char *sig;
    char *text;
} descriptions[] = {
    {"RSDP", "Root System Description Pointer"},
    {"RSDT", "Root System Description Table (32 bit)"},
    {"XSDT", "Extended System Description Table (64 bit)"},
    {"FACP", "Fixed ACPI Description Table (FADT): power management"},
    {"APIC", "Multiple APIC Description Table (MADT): processors, interrupt controllers"},
    {"DSDT", "Differentiated System Description Table (AML code)"},
    {"SSDT", "Secondary System Description Table (AML code)"},
    {"FACS", "Firmware ACPI Control Structure"},
    {"MCFG", "PCI Express memory mapped configuration space"},
    {"HPET", "High Precision Event Timer"},
    {"WAET", "Windows ACPI Emulated devices Table"},
    {"BGRT", "Boot Graphics Resource Table (boot logo)"},
    {"SRAT", "System Resource Affinity Table (NUMA)"},
    {"SLIT", "System Locality Information Table (NUMA distances)"},
    {"DMAR", "DMA Remapping (Intel VT-d IOMMU)"},
    {"IVRS", "I/O Virtualization Reporting (AMD IOMMU)"},
    {"TPM2", "Trusted Platform Module 2.0"},
    {"FPDT", "Firmware Performance Data Table"},
    {"LPIT", "Low Power Idle Table"},
    {"SPCR", "Serial Port Console Redirection"},
    {"DBG2", "Debug Port Table 2"},
    {"BERT", "Boot Error Record Table"},
    {"EINJ", "Error Injection Table"},
    {"ERST", "Error Record Serialization Table"},
    {"HEST", "Hardware Error Source Table"},
    {"MSDM", "Microsoft Data Management (Windows license key)"},
    {"UEFI", "UEFI ACPI data table"},
    {"VFCT", "AMD video BIOS table"},
    {"ASF!", "Alert Standard Format"},
    {"BOOT", "Simple Boot Flag"},
    {"SBST", "Smart Battery Specification Table"},
    {"ECDT", "Embedded Controller Boot Resources"},
    {"CRAT", "Component Resource Attribute Table (AMD)"},
    {"PCCT", "Platform Communications Channel"},
    {"NHLT", "Non HD Audio Link Table (microphones)"},
    {"SSDT", "Secondary System Description Table"},
    {NULL, NULL}
};

const char *acpi_table_description(const char *signature) {
    for(int i = 0; descriptions[i].sig; i++)
        if(strncmp(descriptions[i].sig, signature, 4) == 0)
            return descriptions[i].text;
    return "";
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

/* ------------------------------------------------------------------------- */
/* Text for /proc/acpi                                                       */
/* ------------------------------------------------------------------------- */

static char *gas_space(uint8_t s) {
    switch(s) {
        case 0: return "memory";
        case 1: return "I/O";
        case 2: return "PCI config";
        case 3: return "embedded controller";
        case 4: return "SMBus";
        case 0x7F: return "functional fixed hardware";
        default: return "other";
    }
}

static void text_gas(textbuf_t *t, char *name, uint8_t *p) {
    acpi_gas_t *g = (acpi_gas_t *) p;
    if(g->address == 0)
        return;
    tb_printf(t, "  %-22s %s 0x%lx (%u bits)\n", name, gas_space(g->space), (unsigned long) g->address, g->bit_width);
}

static void text_header(textbuf_t *t, acpi_table_t *tb) {
    tb_printf(t, "Table:          %s\n", tb->name);
    const char *d = acpi_table_description(tb->name);
    if(*d)
        tb_printf(t, "Description:    %s\n", d);
    tb_printf(t, "Address:        0x%lx\n", (unsigned long) tb->phys);
    tb_printf(t, "Length:         %u bytes\n", tb->length);
    if(strncmp(tb->name, "FACS", 4) == 0) {
        if(tb->length >= 24) {
            tb_printf(t, "Hardware signature: 0x%x\n", *(uint32_t *) (tb->data + 8));
            tb_printf(t, "Waking vector:  0x%x\n", *(uint32_t *) (tb->data + 12));
        }
        return;
    }
    acpi_header_t *h = (acpi_header_t *) tb->data;
    char oem[7], oemt[9], creator[5];
    memcpy(oem, h->oem_id, 6);
    oem[6] = 0;
    memcpy(oemt, h->oem_table_id, 8);
    oemt[8] = 0;
    memcpy(creator, &h->creator_id, 4);
    creator[4] = 0;
    for(int i = 0; i < 4; i++)
        if(creator[i] < 32 || creator[i] > 126)
            creator[i] = '?';
    tb_printf(t, "Revision:       %u\n", h->revision);
    tb_printf(t, "Checksum:       0x%02x (%s)\n", h->checksum, tb->checksum_ok ? "valid" : "WRONG");
    tb_printf(t, "OEM:            %s %s rev 0x%x\n", oem, oemt, h->oem_revision);
    tb_printf(t, "Creator:        %s rev 0x%x\n", creator, h->creator_revision);
}

static void text_madt(textbuf_t *t, acpi_table_t *tb) {
    uint8_t *p = tb->data;
    tb_printf(t, "Local APIC:     0x%x\n", *(uint32_t *) (p + 36));
    tb_printf(t, "Flags:          0x%x%s\n", *(uint32_t *) (p + 40), (*(uint32_t *) (p + 40) & 1) ? " (8259 PICs present)" : "");
    tb_printf(t, "Entries:\n");
    static char *polarity[] = {"bus default", "active high", "reserved", "active low"};
    static char *trigger[] = {"bus default", "edge", "reserved", "level"};
    uint32_t off = 44;
    while(off + 2 <= tb->length) {
        uint8_t type = p[off], len = p[off + 1];
        if(len < 2 || off + len > tb->length)
            break;
        uint8_t *e = p + off;
        uint16_t f16 = (len >= 10) ? *(uint16_t *) (e + 8) : 0;
        switch(type) {
            case 0: {
                uint32_t fl = *(uint32_t *) (e + 4);
                tb_printf(t, "  CPU            processor %u, APIC id %u, %s\n", e[2], e[3],
                          (fl & 1) ? "enabled" : (fl & 2) ? "can be enabled" : "disabled");
                break;
            }
            case 1:
                tb_printf(t, "  I/O APIC       id %u at 0x%x, interrupts from %u\n", e[2], *(uint32_t *) (e + 4), *(uint32_t *) (e + 8));
                break;
            case 2:
                tb_printf(t, "  Override       IRQ %u -> GSI %u, %s, %s\n", e[3], *(uint32_t *) (e + 4),
                          polarity[f16 & 3], trigger[(f16 >> 2) & 3]);
                break;
            case 3:
                tb_printf(t, "  NMI source     GSI %u\n", *(uint32_t *) (e + 4));
                break;
            case 4:
                tb_printf(t, "  Local APIC NMI processor %s%u, LINT%u\n", e[2] == 0xFF ? "all " : "", e[2] == 0xFF ? 0 : e[2], e[5]);
                break;
            case 5:
                tb_printf(t, "  APIC address   0x%lx (64 bit)\n", (unsigned long) *(uint64_t *) (e + 4));
                break;
            case 9:
                tb_printf(t, "  CPU (x2APIC)   x2APIC id %u, %s\n", *(uint32_t *) (e + 4), (*(uint32_t *) (e + 8) & 1) ? "enabled" : "disabled");
                break;
            default:
                tb_printf(t, "  type %u         (%u bytes)\n", type, len);
                break;
        }
        off += len;
    }
}

static void text_fadt(textbuf_t *t, acpi_table_t *tb) {
    uint8_t *p = tb->data;
    uint32_t len = tb->length;
    static char *profiles[] = {"unspecified", "desktop", "mobile", "workstation", "enterprise server",
                               "SOHO server", "appliance PC", "performance server", "tablet"};
    if(len > 45)
        tb_printf(t, "PM profile:     %s\n", p[45] < 9 ? profiles[p[45]] : "other");
    tb_printf(t, "SCI interrupt:  %u\n", *(uint16_t *) (p + 46));
    tb_printf(t, "SMI command:    0x%x (enable 0x%x, disable 0x%x)\n", *(uint32_t *) (p + 48), p[52], p[53]);
    tb_printf(t, "PM1a event:     0x%x\n", *(uint32_t *) (p + 56));
    tb_printf(t, "PM1a control:   0x%x\n", *(uint32_t *) (p + 64));
    if(*(uint32_t *) (p + 68))
        tb_printf(t, "PM1b control:   0x%x\n", *(uint32_t *) (p + 68));
    tb_printf(t, "PM timer:       0x%x\n", *(uint32_t *) (p + 76));
    tb_printf(t, "GPE0 block:     0x%x (%u bytes)\n", *(uint32_t *) (p + 80), p[92]);
    tb_printf(t, "DSDT:           0x%x\n", *(uint32_t *) (p + 40));
    tb_printf(t, "FACS:           0x%x\n", *(uint32_t *) (p + 36));
    if(len > 108)
        tb_printf(t, "RTC century:    %s\n", p[108] ? "yes" : "no");
    if(len >= 111) {
        uint16_t ba = *(uint16_t *) (p + 109);
        tb_printf(t, "Boot arch:      0x%x%s%s%s%s%s\n", ba, (ba & 1) ? " legacy-devices" : "", (ba & 2) ? " 8042" : "",
                  (ba & 4) ? " no-VGA" : "", (ba & 8) ? " no-MSI" : "", (ba & 16) ? " no-ASPM" : "");
    }
    if(len >= 116) {
        uint32_t f = *(uint32_t *) (p + 112);
        tb_printf(t, "Flags:          0x%x%s%s%s%s%s\n", f, (f & 1) ? " WBINVD" : "", (f & (1 << 4)) ? " power-button-device" : "",
                  (f & (1 << 10)) ? " reset-register" : "", (f & (1 << 20)) ? " hardware-reduced" : "",
                  (f & (1 << 21)) ? " low-power-S0" : "");
    }
    if(len >= 129) {
        text_gas(t, "Reset register:", p + 116);
        tb_printf(t, "Reset value:    0x%x\n", p[128]);
    }
    if(len >= 148) {
        tb_printf(t, "X_FACS:         0x%lx\n", (unsigned long) *(uint64_t *) (p + 132));
        tb_printf(t, "X_DSDT:         0x%lx\n", (unsigned long) *(uint64_t *) (p + 140));
    }
    if(len >= 244) {
        tb_printf(t, "Extended registers:\n");
        text_gas(t, "PM1a event", p + 148);
        text_gas(t, "PM1b event", p + 160);
        text_gas(t, "PM1a control", p + 172);
        text_gas(t, "PM1b control", p + 184);
        text_gas(t, "PM2 control", p + 196);
        text_gas(t, "PM timer", p + 208);
        text_gas(t, "GPE0", p + 220);
        text_gas(t, "GPE1", p + 232);
    }
}

static void text_mcfg(textbuf_t *t, acpi_table_t *tb) {
    for(uint32_t off = 44; off + 16 <= tb->length; off += 16) {
        uint8_t *e = tb->data + off;
        uint64_t base = *(uint64_t *) e;
        uint32_t buses = e[11] - e[10] + 1;
        tb_printf(t, "ECAM:           0x%lx, segment %u, buses %u-%u (%u MB)\n", (unsigned long) base,
                  *(uint16_t *) (e + 8), e[10], e[11], buses);
    }
}

static void text_hpet(textbuf_t *t, acpi_table_t *tb) {
    if(tb->length < 56)
        return;
    uint8_t *p = tb->data;
    uint32_t id = *(uint32_t *) (p + 36);
    tb_printf(t, "Hardware id:    0x%x (vendor 0x%04x, revision %u)\n", id, id >> 16, id & 0xFF);
    tb_printf(t, "Comparators:    %u\n", ((id >> 8) & 0x1F) + 1);
    tb_printf(t, "Counter:        %u bits\n", (id & (1 << 13)) ? 64 : 32);
    tb_printf(t, "Legacy routing: %s\n", (id & (1 << 15)) ? "yes" : "no");
    text_gas(t, "Address:", p + 40);
    tb_printf(t, "Number:         %u\n", p[52]);
    tb_printf(t, "Minimum tick:   %u\n", *(uint16_t *) (p + 53));
}

static void text_rsdt(textbuf_t *t, acpi_table_t *tb, int entry) {
    int n = (tb->length - sizeof(acpi_header_t)) / entry;
    tb_printf(t, "Entries:        %d\n", n);
    for(int i = 0; i < n; i++) {
        uint8_t *e = tb->data + sizeof(acpi_header_t) + i * entry;
        uint64_t a = (entry == 8) ? *(uint64_t *) e : *(uint32_t *) e;
        char sig[5] = "????";
        for(int k = 0; k < ntables; k++)
            if(tables[k].phys == a)
                memcpy(sig, tables[k].data, 4);
        tb_printf(t, "  0x%lx  %s\n", (unsigned long) a, sig);
    }
}

/**
 * Text of table index (header and, for the tables the kernel knows, their content)
 */
void acpi_text_table(textbuf_t *t, int index) {
    acpi_table_t *tb = acpi_table(index);
    if(tb == NULL)
        return;
    text_header(t, tb);
    if(strcmp(tb->name, "APIC") == 0)
        text_madt(t, tb);
    else if(strcmp(tb->name, "FACP") == 0)
        text_fadt(t, tb);
    else if(strcmp(tb->name, "MCFG") == 0)
        text_mcfg(t, tb);
    else if(strcmp(tb->name, "HPET") == 0)
        text_hpet(t, tb);
    else if(strcmp(tb->name, "XSDT") == 0)
        text_rsdt(t, tb, 8);
    else if(strcmp(tb->name, "RSDT") == 0)
        text_rsdt(t, tb, 4);
    else if(strncmp(tb->name, "DSDT", 4) == 0 || strncmp(tb->name, "SSDT", 4) == 0)
        tb_printf(t, "AML code:       %u bytes (not interpreted)\n", tb->length - (uint32_t) sizeof(acpi_header_t));
}

/**
 * One line per table
 */
void acpi_text_list(textbuf_t *t) {
    for(int i = 0; i < ntables; i++) {
        acpi_table_t *tb = &tables[i];
        tb_printf(t, "%-6s 0x%016lx %7u %s %s\n", tb->name, (unsigned long) tb->phys, tb->length,
                  tb->checksum_ok ? "ok " : "BAD", acpi_table_description(tb->name));
    }
}

/**
 * Summary: RSDP, what the kernel found, how it switches off and resets
 */
void acpi_text_info(textbuf_t *t) {
    if(!info.present) {
        tb_printf(t, "ACPI:           not found\n");
        return;
    }
    acpi_rsdp_t *r = (acpi_rsdp_t *) rsdp_copy;
    tb_printf(t, "ACPI:           %s (RSDP revision %u)\n", r->revision >= 2 ? "2.0 or later" : "1.0", r->revision);
    tb_printf(t, "OEM:            %s\n", info.oem_id);
    if(info.rsdp_phys)
        tb_printf(t, "RSDP:           0x%lx (BIOS area)\n", (unsigned long) info.rsdp_phys);
    else
        tb_printf(t, "RSDP:           copy from the bootloader (UBS)\n");
    tb_printf(t, "Root table:     %s at 0x%lx\n", info.xsdt ? "XSDT" : "RSDT", (unsigned long) info.root_phys);
    tb_printf(t, "Tables:         %d\n", ntables);
    tb_printf(t, "CPUs:           %d (APIC ids", info.ncpus);
    for(int i = 0; i < info.ncpus; i++)
        tb_printf(t, " %u", info.cpu_apic_id[i]);
    tb_printf(t, ")\n");
    tb_printf(t, "Local APIC:     0x%x\n", info.lapic_addr);
    for(int i = 0; i < info.nioapic; i++)
        tb_printf(t, "I/O APIC:       id %u at 0x%x, GSI %u+\n", info.ioapic_id[i], info.ioapic_addr[i], info.ioapic_gsi[i]);
    tb_printf(t, "8259 PICs:      %s\n", info.legacy_pic ? "yes" : "no");
    for(int i = 0; i < info.necam; i++)
        tb_printf(t, "PCIe ECAM:      0x%lx, segment %u, buses %u-%u\n", (unsigned long) info.ecam_base[i],
                  info.ecam_segment[i], info.ecam_start[i], info.ecam_end[i]);
    if(info.has_hpet)
        tb_printf(t, "HPET:           0x%lx\n", (unsigned long) info.hpet_addr);
    if(info.has_fadt) {
        tb_printf(t, "SCI interrupt:  %u\n", info.sci_irq);
        tb_printf(t, "PM timer:       0x%x\n", info.pm_timer);
        tb_printf(t, "Power off:      %s", info.has_s5 && info.pm1a_cnt ? "ACPI S5" : "not possible with ACPI");
        if(info.has_s5)
            tb_printf(t, " (SLP_TYP %u/%u, PM1a control 0x%x)", info.s5_a, info.s5_b, info.pm1a_cnt);
        tb_printf(t, "\n");
        if(info.has_reset)
            tb_printf(t, "Reset:          ACPI reset register (%s 0x%lx = 0x%x)\n", gas_space(info.reset_reg.space),
                      (unsigned long) info.reset_reg.address, info.reset_value);
        else
            tb_printf(t, "Reset:          keyboard controller / port 0xCF9\n");
        tb_printf(t, "Hardware:       %s%s%s\n", (info.fadt_flags & (1 << 20)) ? "hardware reduced ACPI" : "full ACPI",
                  (info.boot_arch & 2) ? ", 8042 keyboard controller" : "",
                  (info.boot_arch & 1) ? ", legacy ISA devices" : "");
    }
}
