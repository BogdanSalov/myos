#include "util.h"

/*
 * acpi [-v] [-t TABLE] [-x TABLE] [-d DIR]   ACPI tables of the firmware
 *   (nothing)   summary (processors, interrupt controllers, PCI Express, power)
 *               and the list of tables
 *   -v          every table in detail
 *   -t TABLE    one table in detail (FACP, APIC, MCFG, HPET, DSDT, SSDT2...)
 *   -x TABLE    one table in hexadecimal, as the firmware wrote it
 *   -d DIR      copies every table to DIR/<TABLE>.dat (acpi -d /tmp)
 * The list comes from the kernel (MX_INFO_FIRMWARE_TABLES), the tables from /dev/acpi
 */

#define HEADER  36u     // signature, length, revision, checksum, OEM, creator

typedef struct {
    const mx_firmware_table_record_t *info;
    uint8_t *data;
    uint32_t length;
} table_t;

static mx_firmware_table_record_t *tables;
static uint32_t ntables;

// The fields are where the specification put them, aligned or not
static uint16_t u16(const uint8_t *p) {
    return p[0] | p[1] << 8;
}

static uint32_t u32(const uint8_t *p) {
    return u16(p) | (uint32_t) u16(p + 2) << 16;
}

static uint64_t u64(const uint8_t *p) {
    return u32(p) | (uint64_t) u32(p + 4) << 32;
}

static const struct {
    const char *sig;
    const char *text;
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
    {NULL, NULL}
};

static const char *description(const char *signature) {
    for(int i = 0; descriptions[i].sig; i++)
        if(strncmp(descriptions[i].sig, signature, 4) == 0)
            return descriptions[i].text;
    return "";
}

static const mx_firmware_table_record_t *find(const char *name) {
    for(uint32_t i = 0; i < ntables; i++)
        if(strcmp(tables[i].name, name) == 0)
            return &tables[i];
    return NULL;
}

// Reads a whole table; -1: there is none, or it can't be read (said)
static int load(const char *name, table_t *t) {
    char path[64];
    snprintf(path, sizeof(path), "/dev/acpi/%s", name);
    t->info = find(name);
    if(t->info == NULL) {
        fprintf(stderr, "acpi: no table %s\n", name);
        return -1;
    }
    // Room for the fixed part of every table: a shorter one ends with zeros
    t->data = calloc(1, t->info->length + 256);
    long n = t->data ? read_file(path, t->data, t->info->length) : -1;
    if(n < 0) {
        fail("acpi", path);
        return -1;
    }
    t->length = (uint32_t) n;
    return 0;
}

static const char *gas_space(uint8_t s) {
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

static void print_gas(const char *name, const uint8_t *p) {
    uint64_t address = u64(p + 4);
    if(address == 0)
        return;
    printf("  %-22s %s 0x%lx (%u bits)\n", name, gas_space(p[0]), (unsigned long) address, p[1]);
}

static void print_header(const table_t *tb) {
    const uint8_t *p = tb->data;
    printf("Table:          %s\n", tb->info->name);
    const char *d = description(tb->info->name);
    if(*d)
        printf("Description:    %s\n", d);
    printf("Address:        0x%lx\n", (unsigned long) tb->info->address);
    printf("Length:         %u bytes\n", tb->length);
    if(strncmp(tb->info->name, "FACS", 4) == 0) {
        if(tb->length >= 24) {
            printf("Hardware signature: 0x%x\n", u32(p + 8));
            printf("Waking vector:  0x%x\n", u32(p + 12));
        }
        return;
    }
    char creator[5];
    for(int i = 0; i < 4; i++)
        creator[i] = p[28 + i] >= 32 && p[28 + i] < 127 ? p[28 + i] : '?';
    creator[4] = 0;
    printf("Revision:       %u\n", p[8]);
    printf("Checksum:       0x%02x (%s)\n", p[9], tb->info->checksum_ok ? "valid" : "WRONG");
    printf("OEM:            %.6s %.8s rev 0x%x\n", (const char *) p + 10, (const char *) p + 16, u32(p + 24));
    printf("Creator:        %s rev 0x%x\n", creator, u32(p + 32));
}

static void print_madt(const table_t *tb) {
    const uint8_t *p = tb->data;
    printf("Local APIC:     0x%x\n", u32(p + 36));
    printf("Flags:          0x%x%s\n", u32(p + 40), (u32(p + 40) & 1) ? " (8259 PICs present)" : "");
    printf("Entries:\n");
    static const char *polarity[] = {"bus default", "active high", "reserved", "active low"};
    static const char *trigger[] = {"bus default", "edge", "reserved", "level"};
    uint32_t off = 44;
    while(off + 2 <= tb->length) {
        uint8_t type = p[off], len = p[off + 1];
        if(len < 2 || off + len > tb->length)
            break;
        const uint8_t *e = p + off;
        uint16_t f16 = (len >= 10) ? u16(e + 8) : 0;
        switch(type) {
            case 0: {
                uint32_t fl = u32(e + 4);
                printf("  CPU            processor %u, APIC id %u, %s\n", e[2], e[3],
                       (fl & 1) ? "enabled" : (fl & 2) ? "can be enabled" : "disabled");
                break;
            }
            case 1:
                printf("  I/O APIC       id %u at 0x%x, interrupts from %u\n", e[2], u32(e + 4), u32(e + 8));
                break;
            case 2:
                printf("  Override       IRQ %u -> GSI %u, %s, %s\n", e[3], u32(e + 4),
                       polarity[f16 & 3], trigger[(f16 >> 2) & 3]);
                break;
            case 3:
                printf("  NMI source     GSI %u\n", u32(e + 4));
                break;
            case 4:
                printf("  Local APIC NMI processor %s%u, LINT%u\n", e[2] == 0xFF ? "all " : "", e[2] == 0xFF ? 0 : e[2], e[5]);
                break;
            case 5:
                printf("  APIC address   0x%lx (64 bit)\n", (unsigned long) u64(e + 4));
                break;
            case 9:
                printf("  CPU (x2APIC)   x2APIC id %u, %s\n", u32(e + 4), (u32(e + 8) & 1) ? "enabled" : "disabled");
                break;
            default:
                printf("  type %u         (%u bytes)\n", type, len);
                break;
        }
        off += len;
    }
}

static void print_fadt(const table_t *tb) {
    const uint8_t *p = tb->data;
    uint32_t len = tb->length;
    static const char *profiles[] = {"unspecified", "desktop", "mobile", "workstation", "enterprise server",
                               "SOHO server", "appliance PC", "performance server", "tablet"};
    if(len > 45)
        printf("PM profile:     %s\n", p[45] < 9 ? profiles[p[45]] : "other");
    printf("SCI interrupt:  %u\n", u16(p + 46));
    printf("SMI command:    0x%x (enable 0x%x, disable 0x%x)\n", u32(p + 48), p[52], p[53]);
    printf("PM1a event:     0x%x\n", u32(p + 56));
    printf("PM1a control:   0x%x\n", u32(p + 64));
    if(u32(p + 68))
        printf("PM1b control:   0x%x\n", u32(p + 68));
    printf("PM timer:       0x%x\n", u32(p + 76));
    printf("GPE0 block:     0x%x (%u bytes)\n", u32(p + 80), p[92]);
    printf("DSDT:           0x%x\n", u32(p + 40));
    printf("FACS:           0x%x\n", u32(p + 36));
    if(len > 108)
        printf("RTC century:    %s\n", p[108] ? "yes" : "no");
    if(len >= 111) {
        uint16_t ba = u16(p + 109);
        printf("Boot arch:      0x%x%s%s%s%s%s\n", ba, (ba & 1) ? " legacy-devices" : "", (ba & 2) ? " 8042" : "",
               (ba & 4) ? " no-VGA" : "", (ba & 8) ? " no-MSI" : "", (ba & 16) ? " no-ASPM" : "");
    }
    if(len >= 116) {
        uint32_t f = u32(p + 112);
        printf("Flags:          0x%x%s%s%s%s%s\n", f, (f & 1) ? " WBINVD" : "", (f & (1 << 4)) ? " power-button-device" : "",
               (f & (1 << 10)) ? " reset-register" : "", (f & (1 << 20)) ? " hardware-reduced" : "",
               (f & (1 << 21)) ? " low-power-S0" : "");
    }
    if(len >= 129) {
        print_gas("Reset register:", p + 116);
        printf("Reset value:    0x%x\n", p[128]);
    }
    if(len >= 148) {
        printf("X_FACS:         0x%lx\n", (unsigned long) u64(p + 132));
        printf("X_DSDT:         0x%lx\n", (unsigned long) u64(p + 140));
    }
    if(len >= 244) {
        printf("Extended registers:\n");
        print_gas("PM1a event", p + 148);
        print_gas("PM1b event", p + 160);
        print_gas("PM1a control", p + 172);
        print_gas("PM1b control", p + 184);
        print_gas("PM2 control", p + 196);
        print_gas("PM timer", p + 208);
        print_gas("GPE0", p + 220);
        print_gas("GPE1", p + 232);
    }
}

static void print_mcfg(const table_t *tb) {
    for(uint32_t off = 44; off + 16 <= tb->length; off += 16) {
        const uint8_t *e = tb->data + off;
        uint64_t base = u64(e);
        uint32_t buses = e[11] - e[10] + 1;
        printf("ECAM:           0x%lx, segment %u, buses %u-%u (%u MB)\n", (unsigned long) base,
               u16(e + 8), e[10], e[11], buses);
    }
}

static void print_hpet(const table_t *tb) {
    if(tb->length < 56)
        return;
    const uint8_t *p = tb->data;
    uint32_t id = u32(p + 36);
    printf("Hardware id:    0x%x (vendor 0x%04x, revision %u)\n", id, id >> 16, id & 0xFF);
    printf("Comparators:    %u\n", ((id >> 8) & 0x1F) + 1);
    printf("Counter:        %u bits\n", (id & (1 << 13)) ? 64 : 32);
    printf("Legacy routing: %s\n", (id & (1 << 15)) ? "yes" : "no");
    print_gas("Address:", p + 40);
    printf("Number:         %u\n", p[52]);
    printf("Minimum tick:   %u\n", u16(p + 53));
}

static void print_rsdt(const table_t *tb, int entry) {
    int n = (tb->length - HEADER) / entry;
    printf("Entries:        %d\n", n);
    for(int i = 0; i < n; i++) {
        const uint8_t *e = tb->data + HEADER + i * entry;
        uint64_t a = (entry == 8) ? u64(e) : u32(e);
        char sig[5] = "????";
        for(uint32_t k = 0; k < ntables; k++)
            if(tables[k].address == a)
                memcpy(sig, tables[k].name, 4);
        printf("  0x%lx  %s\n", (unsigned long) a, sig);
    }
}

static void print_rsdp(const table_t *tb) {
    const uint8_t *p = tb->data;
    printf("ACPI:           %s (RSDP revision %u)\n", p[15] >= 2 ? "2.0 or later" : "1.0", p[15]);
    printf("OEM:            %.6s\n", (const char *) p + 9);
    if(tb->info->address)
        printf("RSDP:           0x%lx (BIOS area)\n", (unsigned long) tb->info->address);
    else
        printf("RSDP:           copy from the bootloader (UBS)\n");
    if(p[15] >= 2 && u64(p + 24))
        printf("Root table:     XSDT at 0x%lx\n", (unsigned long) u64(p + 24));
    else
        printf("Root table:     RSDT at 0x%x\n", u32(p + 16));
}

/**
 * A table: its header and, of the known ones, the contents
 */
static int show_table(const char *name) {
    table_t t, *tb = &t;
    if(load(name, tb) < 0)
        return 1;
    if(strcmp(name, "RSDP") == 0) {
        print_rsdp(tb);
        return 0;
    }
    if(tb->length < HEADER) {
        fprintf(stderr, "acpi: %s is too short\n", name);
        return 1;
    }
    print_header(tb);
    if(strcmp(name, "APIC") == 0)
        print_madt(tb);
    else if(strcmp(name, "FACP") == 0)
        print_fadt(tb);
    else if(strcmp(name, "MCFG") == 0)
        print_mcfg(tb);
    else if(strcmp(name, "HPET") == 0)
        print_hpet(tb);
    else if(strcmp(name, "XSDT") == 0)
        print_rsdt(tb, 8);
    else if(strcmp(name, "RSDT") == 0)
        print_rsdt(tb, 4);
    else if(strncmp(name, "DSDT", 4) == 0 || strncmp(name, "SSDT", 4) == 0)
        printf("AML code:       %u bytes (not interpreted)\n", tb->length - HEADER);
    return 0;
}

/**
 * What matters of the tables: processors, interrupts, PCI Express, power
 */
static int show_summary(void) {
    static const char *const names[] = {"RSDP", "APIC", "MCFG", "HPET", "FACP"};
    static void (*const print[])(const table_t *) = {print_rsdp, print_madt, print_mcfg, print_hpet, print_fadt};
    for(int i = 0; i < 5; i++) {
        table_t t;
        if(find(names[i]) == NULL)
            continue;
        if(load(names[i], &t) < 0)
            return 1;
        print[i](&t);
        free(t.data);
    }
    return 0;
}

static void show_list(void) {
    printf("\nTable  Address             Length Sum Description\n");
    for(uint32_t i = 0; i < ntables; i++) {
        const mx_firmware_table_record_t *t = &tables[i];
        printf("%-6s 0x%016lx %7u %s %s\n", t->name, (unsigned long) t->address, t->length,
               t->checksum_ok ? "ok " : "BAD", description(t->name));
    }
}

static int hex_table(const char *name) {
    table_t t;
    if(load(name, &t) < 0)
        return 1;
    hex_dump(t.data, t.length, 0);
    printf("%u bytes\n", t.length);
    return 0;
}

/**
 * Copies /dev/acpi/<table> to dir/<table>.dat
 */
static int dump_all(const char *dir) {
    int count = 0;
    for(uint32_t i = 0; i < ntables; i++) {
        char path[300];
        table_t t;
        if(load(tables[i].name, &t) < 0)
            continue;
        snprintf(path, sizeof(path), "%s/%s.dat", dir, tables[i].name);
        FILE *f = fopen(path, "wb");
        int ok = f && fwrite(t.data, 1, t.length, f) == t.length;
        if((f && fclose(f) != 0) || !ok) {
            fail("acpi", path);
        } else {
            printf("%-8s %6u bytes -> %s\n", tables[i].name, t.length, path);
            count++;
        }
        free(t.data);
    }
    printf("%d tables copied\n", count);
    return (uint32_t) count != ntables;
}

int main(int argc, char **argv) {
    int verbose = argc == 2 && strcmp(argv[1], "-v") == 0;
    int one = argc == 3 && argv[1][0] == '-' && argv[1][1] && strchr("txd", argv[1][1]) && !argv[1][2];
    if(argc > 1 && !verbose && !one) {
        fprintf(stderr, "usage: acpi [-v] [-t TABLE] [-x TABLE] [-d DIR]\n");
        return 2;
    }
    tables = system_list(MX_INFO_FIRMWARE_TABLES, &ntables);
    if(tables == NULL) {
        fail("acpi", "tables");
        return 1;
    }
    if(ntables == 0) {
        printf("ACPI:           not found\n");
        return 1;
    }
    if(one)
        return argv[1][1] == 't' ? show_table(argv[2]) : argv[1][1] == 'x' ? hex_table(argv[2]) : dump_all(argv[2]);
    if(!verbose) {
        int r = show_summary();
        show_list();
        return r;
    }
    int r = 0;
    for(uint32_t i = 0; i < ntables; i++) {
        if(i)
            printf("\n");
        r |= show_table(tables[i].name);
    }
    return r;
}
