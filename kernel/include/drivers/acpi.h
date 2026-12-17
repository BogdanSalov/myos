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

#ifndef ACPI_H
#define ACPI_H

#include <types.h>
#include <fs/textbuf.h>

/*
 * ACPI: the tables the firmware leaves in memory (no AML interpreter: only the
 * \_S5 package is read from the DSDT, to switch the computer off)
 */

typedef struct {
    char signature[8];          // "RSD PTR "
    uint8_t checksum;           // first 20 bytes
    char oem_id[6];
    uint8_t revision;           // 0: ACPI 1.0, 2: ACPI 2.0+
    uint32_t rsdt_address;
    uint32_t length;            // ACPI 2.0+
    uint64_t xsdt_address;
    uint8_t ext_checksum;       // whole structure
    uint8_t reserved[3];
} __attribute__((packed)) acpi_rsdp_t;

typedef struct {
    char signature[4];
    uint32_t length;
    uint8_t revision;
    uint8_t checksum;
    char oem_id[6];
    char oem_table_id[8];
    uint32_t oem_revision;
    uint32_t creator_id;
    uint32_t creator_revision;
} __attribute__((packed)) acpi_header_t;

// Generic address structure: a register in memory, I/O space or PCI config space
typedef struct {
    uint8_t space;              // 0 memory, 1 I/O, 2 PCI configuration
    uint8_t bit_width;
    uint8_t bit_offset;
    uint8_t access_size;
    uint64_t address;
} __attribute__((packed)) acpi_gas_t;

#define ACPI_MAX_TABLES 64

typedef struct {
    char name[8];               // signature, numbered if repeated: SSDT, SSDT2...
    uint64_t phys;
    uint8_t *data;              // mapped
    uint32_t length;
    int checksum_ok;
} acpi_table_t;

#define ACPI_MAX_CPUS   64
#define ACPI_MAX_IOAPIC 8
#define ACPI_MAX_ECAM   8

// What the kernel learned from the tables
typedef struct {
    int present;
    uint8_t revision;           // of the RSDP
    char oem_id[7];
    uint64_t rsdp_phys;         // 0: the copy provided by the loader
    uint64_t root_phys;         // XSDT or RSDT
    int xsdt;

    // MADT
    uint32_t lapic_addr;
    int ncpus;
    uint8_t cpu_apic_id[ACPI_MAX_CPUS];
    int nioapic;
    uint8_t ioapic_id[ACPI_MAX_IOAPIC];
    uint32_t ioapic_addr[ACPI_MAX_IOAPIC];
    uint32_t ioapic_gsi[ACPI_MAX_IOAPIC];
    int legacy_pic;             // the 8259 PICs are there too (PC-AT compatible)
    uint32_t isa_gsi[16];       // ISA IRQ -> global system interrupt (overrides)
    uint16_t isa_flags[16];     // MPS INTI flags: polarity (bits 0-1), trigger (bits 2-3)

    // FADT
    int has_fadt;
    uint16_t sci_irq;
    uint32_t smi_cmd;
    uint8_t acpi_enable, acpi_disable;
    uint32_t pm1a_cnt, pm1b_cnt;    // I/O ports (0: none)
    uint32_t pm_timer;
    uint16_t boot_arch;             // IA-PC boot architecture flags
    uint32_t fadt_flags;
    acpi_gas_t reset_reg;
    uint8_t reset_value;
    int has_reset;
    uint8_t century;                // RTC register with the century (0: none)

    // \_S5 in the DSDT: values for PM1a/PM1b SLP_TYP to switch off
    int has_s5;
    uint8_t s5_a, s5_b;

    // MCFG: PCI Express configuration space (ECAM)
    int necam;
    uint64_t ecam_base[ACPI_MAX_ECAM];
    uint16_t ecam_segment[ACPI_MAX_ECAM];
    uint8_t ecam_start[ACPI_MAX_ECAM], ecam_end[ACPI_MAX_ECAM];

    // HPET
    int has_hpet;
    uint64_t hpet_addr;
} acpi_info_t;

void acpi_init();
acpi_info_t *acpi_get_info();
int acpi_table_count();
acpi_table_t *acpi_table(int index);
acpi_table_t *acpi_find(const char *name);
const char *acpi_table_description(const char *signature);
uint8_t *acpi_rsdp_data(uint32_t *len);
int acpi_poweroff();            // returns only if it didn't work
int acpi_reset();

// Text of /proc/acpi/info, /proc/acpi/tables and /proc/acpi/<table>
void acpi_text_info(textbuf_t *t);
void acpi_text_list(textbuf_t *t);
void acpi_text_table(textbuf_t *t, int index);

#endif
