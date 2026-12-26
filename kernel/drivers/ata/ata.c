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

#include <arch/x86_64/timer.h>
#include <drivers/pci.h>
#include <arch/x86_64/gdt.h>
#include <arch/x86_64/idt.h>
#include <arch/x86_64/hal.h>
#include <drivers/device.h>
#include <drivers/video.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <fs/fat.h>

static ata_drives_t ata_info;
volatile uint8_t ata_irq_done = 0;

static device_t dev_info[4];

// Reads and writes go through this buffer (the device's iobuf)
static char ata_buffer[512];
// The drives share the controller state and the buffer: one request at a time
static mutex_t ata_io_lock = MUTEX_INIT;

static char *ata_dev_read(device_t *dev, uint32_t lba);
static int ata_flush(device_t *dev);

static int ata_dev_write(device_t *dev, uint32_t lba);

static void ata_irq(struct regs *r) {
    (void) r;
    ata_irq_done++;
}

// The IDE controller (legacy ports): shown as taken in lspci -k and /proc/pci
static int ata_probe(pci_dev_t *d, const pci_id_t *id) {
    (void) d;
    (void) id;
    return 0;
}

static const pci_id_t ata_ids[] = {
    PCI_CLASS_ID(0x01, 0x01, PCI_ANY_CLASS),
    PCI_ID_END
};

static pci_driver_t ata_driver = {
    .name = "ata",
    .ids = ata_ids,
    .probe = ata_probe,
};

void ata_init() {
    pci_register_driver(&ata_driver);
    install_ir(46, IDT_GATE_KERNEL, GDT_KERNEL_CODE, &ata_irq);
    install_ir(47, IDT_GATE_KERNEL, GDT_KERNEL_CODE, &ata_irq);
    irq_set_name(46, "IDE (primary)");
    irq_set_name(47, "IDE (secondary)");
    ata_info_fill(&ata_info.primary_master, 1, ATA_PRIMARY_DATA, ATA_PRIMARY_ERR, ATA_PRIMARY_SECTORS, ATA_PRIMARY_LBA_LOW, ATA_PRIMARY_LBA_MID, ATA_PRIMARY_LBA_HIGH, ATA_PRIMARY_DRIVE_SEL, ATA_PRIMARY_STATUS, ATA_PRIMARY_IRQ);
    ata_info_fill(&ata_info.primary_slave, 0, ATA_PRIMARY_DATA, ATA_PRIMARY_ERR, ATA_PRIMARY_SECTORS, ATA_PRIMARY_LBA_LOW, ATA_PRIMARY_LBA_MID, ATA_PRIMARY_LBA_HIGH, ATA_PRIMARY_DRIVE_SEL, ATA_PRIMARY_STATUS, ATA_PRIMARY_IRQ);
    ata_info_fill(&ata_info.secondary_master, 1, ATA_SECONDARY_DATA, ATA_SECONDARY_ERR, ATA_SECONDARY_SECTORS, ATA_SECONDARY_LBA_LOW, ATA_SECONDARY_LBA_MID, ATA_SECONDARY_LBA_HIGH, ATA_SECONDARY_DRIVE_SEL, ATA_SECONDARY_STATUS, ATA_SECONDARY_IRQ);
    ata_info_fill(&ata_info.secondary_slave, 0, ATA_SECONDARY_DATA, ATA_SECONDARY_ERR, ATA_SECONDARY_SECTORS, ATA_SECONDARY_LBA_LOW, ATA_SECONDARY_LBA_MID, ATA_SECONDARY_LBA_HIGH, ATA_SECONDARY_DRIVE_SEL, ATA_SECONDARY_STATUS, ATA_SECONDARY_IRQ);
    ata_info.cur_hdd = ata_info.primary_master;
    
    // One device per drive: hda = primary master, hdb = primary slave,
    // hdc = secondary master, hdd = secondary slave
    drive_t *drives[4] = { &ata_info.primary_master, &ata_info.primary_slave,
                           &ata_info.secondary_master, &ata_info.secondary_slave };
    for(int i = 0; i < 4; i++) {
        if(drives[i]->present == 1) {
            dev_info[i].id = i;
            dev_info[i].type = 1;
            strcpy(dev_info[i].mount, "hd");
            dev_info[i].mount[2] = i + 'a';
            dev_info[i].mount[3] = 0;
            dev_info[i].read = ata_dev_read;
            dev_info[i].write = ata_dev_write;
            dev_info[i].flush = ata_flush;
            dev_info[i].iobuf = ata_buffer;
            dev_info[i].io_lock = &ata_io_lock;
            dev_info[i].priv = drives[i];
            dev_info[i].type = DEV_ATA;
            dev_info[i].sectors = drives[i]->lba_mode ? drives[i]->total_sectors_48 : drives[i]->total_sectors_28;
            strcpy(dev_info[i].model, drives[i]->model);
            device_register(&dev_info[i]);
        }
    }
}

void ata_wait_for_irq() {
    while(ata_irq_done == 0);
    ata_irq_done = 0;
}

void ata_info_fill(drive_t *drive, int type, uint32_t data, uint32_t err, uint32_t sect, uint32_t lba_low, uint32_t lba_mid, uint32_t lba_high, uint32_t sel, uint32_t status, uint32_t irq) {
    drive->type = type;
    drive->data_reg = data;
    drive->err_reg = err;
    drive->sectors_reg = sect;
    drive->lba_low_reg = lba_low;
    drive->lba_mid_reg = lba_mid;
    drive->lba_high_reg = lba_high;
    drive->sel_reg = sel;
    drive->status_reg = status;
    drive->irq_num = irq;
    identify(drive);
}

void identify(drive_t *drive) {
    if(drive->type == 1)
        outportb(drive->sel_reg, 0xA0);
    else
        outportb(drive->sel_reg, 0xB0);
    outportb(drive->lba_low_reg, 0);
    outportb(drive->lba_mid_reg, 0);
    outportb(drive->lba_high_reg, 0);
    outportb(drive->status_reg, ATA_IDENTIFY);
    if(inportb(drive->status_reg) == 0) {
        drive->present = NULL;
    } else {
        if((inportb(drive->lba_mid_reg) != 0) || (inportb(drive->lba_high_reg) != 0)) {
            drive->present = NULL;
        } else {
            while((inportb(drive->status_reg) & 0x80) != 0);
            // Wait for DRQ (0x08) or ERR (0x01)
            while(((inportb(drive->status_reg) & 0x8) == 0) && ((inportb(drive->status_reg) & 0x1) == 0));
            if(inportb(drive->status_reg) & 0x1) {
                drive->present = NULL;
            } else {
                drive->present = 1;
                uint16_t id[256];
                for(int i = 0; i < 256; i++)
                    id[i] = inportw(drive->data_reg);
                // Word 83 bit 10: LBA48 supported
                drive->lba_mode = (id[83] & 0x400) ? 1 : 0;
                drive->total_sectors_28 = id[60] | ((uint32_t) id[61] << 16);
                drive->total_sectors_48 = id[100] | ((uint64_t) id[101] << 16) |
                                          ((uint64_t) id[102] << 32) | ((uint64_t) id[103] << 48);
                // Model: words 27-46, two characters per word (high byte first)
                for(int k = 0; k < 20; k++) {
                    drive->model[k * 2] = id[27 + k] >> 8;
                    drive->model[k * 2 + 1] = id[27 + k] & 0xFF;
                }
                drive->model[40] = 0;
                for(int k = 39; k >= 0 && drive->model[k] == ' '; k--)
                    drive->model[k] = 0;
            }
        }
    }
}

void delay_400ns() {
    for(int i = 0; i < 4; i++)
        inportb(ata_info.cur_hdd.status_reg);
}

/**
 * Waits until the drive is not busy; with want_drq also until it's ready to transfer data
 * Returns 0 on error or timeout
 */
static int ata_wait(drive_t *drive, int want_drq) {
    for(uint32_t timeout = 10000000; timeout; timeout--) {
        uint8_t status = inportb(drive->status_reg);
        if(status & 0x80)       // BSY
            continue;
        if(status & 0x21)       // ERR or DF
            return 0;
        if(!want_drq || (status & 0x08))
            return 1;
    }
    return 0;
}

/**
 * Selects the drive and sets the address of a one sector transfer.
 * LBA28 reaches 128GB; sectors after that use LBA48 (if the drive has it).
 * Returns 1 for LBA48, 0 for LBA28, -1 if the sector can't be reached
 */
static int ata_setup(drive_t *drive, uint32_t lba) {
    int lba48 = (lba >= 0x0FFFFFFF);
    if(lba48 && !drive->lba_mode)
        return -1;
    for(int i = 0; i < 4; i++)
        inportb(drive->status_reg);
    if(lba48) {
        // 0x40 = LBA mode, master; 0x50 = LBA mode, slave
        outportb(drive->sel_reg, drive->type == 1 ? 0x40 : 0x50);
        for(int i = 0; i < 4; i++)
            inportb(drive->status_reg);     // 400ns delay after selecting the drive
        outportb(drive->err_reg, 0x00);
        // High bytes first (sector count 15:8, LBA 47:24), then the low ones
        outportb(drive->sectors_reg, 0);
        outportb(drive->lba_low_reg, (uint8_t) (lba >> 24));
        outportb(drive->lba_mid_reg, 0);
        outportb(drive->lba_high_reg, 0);
        outportb(drive->sectors_reg, 1);
        outportb(drive->lba_low_reg, (uint8_t) lba);
        outportb(drive->lba_mid_reg, (uint8_t) (lba >> 8));
        outportb(drive->lba_high_reg, (uint8_t) (lba >> 16));
        return 1;
    }
    // 0xE0 = LBA mode, master; 0xF0 = LBA mode, slave
    outportb(drive->sel_reg, (drive->type == 1 ? 0xE0 : 0xF0) | ((lba >> 24) & 0x0F));
    for(int i = 0; i < 4; i++)
        inportb(drive->status_reg);         // 400ns delay after selecting the drive
    outportb(drive->err_reg, 0x00);
    outportb(drive->sectors_reg, 1);
    outportb(drive->lba_low_reg, (uint8_t) lba);
    outportb(drive->lba_mid_reg, (uint8_t) (lba >> 8));
    outportb(drive->lba_high_reg, (uint8_t) (lba >> 16));
    return 0;
}

static char *ata_read(drive_t *drive, uint32_t lba) {
    char *buf = ata_buffer;
    if(!ata_wait(drive, 0))
        return NULL;
    int mode = ata_setup(drive, lba);
    if(mode < 0)
        return NULL;
    outportb(drive->status_reg, mode ? ATA_READ_SECTORS_EXT : ATA_READ_SECTORS);
    for(int i = 0; i < 4; i++)
        inportb(drive->status_reg);
    
    // Poll the status register (not the data register, reading it consumes data)
    if(!ata_wait(drive, 1))
        return NULL;
    for(int i = 0; i < 256; i++)
        *(uint16_t *) (buf + i * 2) = inportw(drive->data_reg);
    return buf;
}

/**
 * Writes ata_buffer to a sector (it may stay in the drive's cache)
 */
static int ata_write(drive_t *drive, uint32_t lba) {
    if(!ata_wait(drive, 0))
        return -1;
    int mode = ata_setup(drive, lba);
    if(mode < 0)
        return -1;
    outportb(drive->status_reg, mode ? ATA_WRITE_SECTORS_EXT : ATA_WRITE_SECTORS);
    for(int i = 0; i < 4; i++)
        inportb(drive->status_reg);
    if(!ata_wait(drive, 1))
        return -1;
    for(int i = 0; i < 256; i++)
        outportw(drive->data_reg, *(uint16_t *) (ata_buffer + i * 2));
    if(!ata_wait(drive, 0))
        return -1;
    return 1;
}

static int ata_flush(device_t *dev) {
    drive_t *drive = (drive_t *) dev->priv;
    if(!ata_wait(drive, 0))
        return -EIO;
    int mode = ata_setup(drive, 0);
    if(mode < 0)
        return -EIO;
    outportb(drive->status_reg, mode ? ATA_CACHE_FLUSH_EXT : ATA_CACHE_FLUSH);
    for(int i = 0; i < 4; i++)
        inportb(drive->status_reg);
    return ata_wait(drive, 0) ? 0 : -EIO;
}

char *ata_read_sector(uint32_t lba) {
    return ata_read(&ata_info.primary_master, lba);
}

int ata_write_sector(uint32_t lba) {
    return ata_write(&ata_info.primary_master, lba);
}

// Block device functions: the drive is in dev->priv
static char *ata_dev_read(device_t *dev, uint32_t lba) {
    return ata_read((drive_t *) dev->priv, lba);
}

static int ata_dev_write(device_t *dev, uint32_t lba) {
    return ata_write((drive_t *) dev->priv, lba);
}
