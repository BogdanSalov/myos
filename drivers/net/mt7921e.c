/*
 * MediaTek MT7921E (PCIe) bring-up.
 *
 * Stage 7: PCI discovery, device ownership, WFSYS reset, WFDMA setup,
 * polled MCU transport and Connac2 patch/RAM firmware download.
 */
#include <types.h>
#include <drivers/pci.h>
#include <drivers/mmio.h>
#include <drivers/dma_mem.h>
#include <drivers/net/mt7921e.h>
#include <drivers/net/mt7921e_fw.h>
#include <drivers/net/mt7921e_dma.h>
#include <drivers/net/mt7921e_mcu.h>
#include <lib/string.h>
#include <net/netdev.h>
#include <kmsg.h>

#define MTK_VENDOR_ID       0x14C3
#define MT7921E_DEVICE_ID   0x7961
#define MT7921E_ALT_ID      0x0608
#define PCI_CAP_EXP         0x10

static const pci_id_t mt7921e_ids[] = {
    PCI_DEVICE_ID(MTK_VENDOR_ID, MT7921E_DEVICE_ID),
    PCI_DEVICE_ID(MTK_VENDOR_ID, MT7921E_ALT_ID),
    PCI_ID_END
};

static volatile uint8_t *mt7921e_mmio;
static pci_dev_t *mt7921e_pci_device;
static mt7921e_mcu_capabilities_t mt7921e_capabilities;
static int mt7921e_ready;

static const char *pcie_speed_name(unsigned speed) {
    switch(speed) {
        case 1: return "2.5 GT/s";
        case 2: return "5.0 GT/s";
        case 3: return "8.0 GT/s";
        case 4: return "16.0 GT/s";
        case 5: return "32.0 GT/s";
        default: return "unknown";
    }
}

static int mt7921e_probe(pci_dev_t *dev, const pci_id_t *id) {
    (void) id;

    pci_bar_t *bar = &dev->bar[0];
    if((bar->type != PCI_BAR_MEM32 && bar->type != PCI_BAR_MEM64) ||
       bar->addr == 0 || bar->size < MT7921E_DMA_REQUIRED_MMIO_SIZE) {
        printk(KERN_ERR "mt7921e: %02x:%02x.%x BAR0 is invalid or too small "
               "(need at least 0x%lx bytes)\n",
               dev->bus, dev->dev, dev->func,
               (unsigned long) MT7921E_DMA_REQUIRED_MMIO_SIZE);
        return -1;
    }

    uint16_t pcie = pci_find_cap(dev, PCI_CAP_EXP);
    if(pcie == 0) {
        printk(KERN_ERR "mt7921e: %02x:%02x.%x has no PCI Express capability\n",
               dev->bus, dev->dev, dev->func);
        return -1;
    }

    uint16_t link = pci_config_read16(dev->segment, dev->bus, dev->dev,
                                      dev->func, (uint16_t) (pcie + 0x12));
    unsigned speed = link & 0xF;
    unsigned width = (link >> 4) & 0x3F;

    void *mmio = pci_map_bar(dev, 0, 0);
    if(mmio == NULL) {
        printk(KERN_ERR "mt7921e: unable to map BAR0 at 0x%lx (%lu bytes)\n",
               (unsigned long) bar->addr, (unsigned long) bar->size);
        return -1;
    }

    if(mt7921e_power_init(mmio, (size_t) bar->size) < 0) {
        printk(KERN_ERR "mt7921e: device ownership or WFSYS initialization failed\n");
        return -1;
    }

    if(mt7921e_dma_prepare(mmio, (size_t) bar->size) < 0) {
        printk(KERN_ERR "mt7921e: WFDMA pre-firmware preparation failed\n");
        mt7921e_power_release(mmio, (size_t) bar->size);
        return -1;
    }
    mt7921e_mmio = (volatile uint8_t *) mmio;

    if(mt7921e_dma_reset() < 0) {
        printk(KERN_ERR "mt7921e: WFDMA/DMASHDL reset failed\n");
        mt7921e_mmio = NULL;
        mt7921e_dma_release();
        mt7921e_power_release(mmio, (size_t) bar->size);
        return -1;
    }

    mt7921e_pci_device = dev;

    printk(KERN_INFO "mt7921e: detected PCIe adapter %02x:%02x.%x [%04x:%04x], "
           "BAR0 0x%lx (%lu bytes), link %s x%u\n",
           dev->bus, dev->dev, dev->func, dev->vendor, dev->device,
           (unsigned long) bar->addr, (unsigned long) bar->size,
           pcie_speed_name(speed), width);
    printk(KERN_INFO "mt7921e: BAR0 mapped; WFDMA rings and prefetch prepared; "
           "bus mastering and DMA engine remain disabled\n");
    return 0;
}

static pci_driver_t mt7921e_driver = {
    .name = "mt7921e",
    .ids = mt7921e_ids,
    .probe = mt7921e_probe,
};

static void mt7921e_bringup_failed(const char *stage) {
    printk(KERN_ERR "mt7921e: initialization failed at %s\n", stage);
    if(mt7921e_dma_is_prepared()) {
        if(mt7921e_dma_stop() < 0) {
            printk(KERN_ERR "mt7921e: DMA did not quiesce; retaining rings and bus mastering\n");
            return;
        }
        if(mt7921e_pci_device)
            (void) pci_disable_busmaster(mt7921e_pci_device);
        mt7921e_dma_release();
    } else if(mt7921e_pci_device) {
        (void) pci_disable_busmaster(mt7921e_pci_device);
    }
    if(mt7921e_mmio && mt7921e_pci_device) {
        (void) mt7921e_power_release((volatile void *) mt7921e_mmio,
                                    (size_t) mt7921e_pci_device->bar[0].size);
        mt7921e_mmio = NULL;
    }
}

void mt7921e_firmware_init(void) {
    if(mt7921e_mmio == NULL || mt7921e_pci_device == NULL)
        return;
    if(mt7921e_firmware_load() < 0) {
        printk(KERN_WARNING "mt7921e: firmware files missing or invalid; expected /config/firmware/mediatek\n");
        return;
    }

    const mt7921e_firmware_t *fw = mt7921e_firmware_get();
    printk(KERN_INFO "mt7921e: firmware images ready (%lu + %lu bytes)\n",
           (unsigned long) fw->patch.size,
           (unsigned long) fw->ram.size);

    if(pci_enable_busmaster(mt7921e_pci_device) < 0) {
        mt7921e_bringup_failed("PCI bus mastering");
        return;
    }
    if(mt7921e_dma_start() < 0) {
        mt7921e_bringup_failed("WFDMA start");
        return;
    }
    if(mt7921e_firmware_download() < 0) {
        mt7921e_bringup_failed("firmware download or N9 readiness");
        return;
    }
    if(mt7921e_mcu_get_capabilities(&mt7921e_capabilities) < 0) {
        mt7921e_bringup_failed("GET_NIC_CAPAB");
        return;
    }

    mt7921e_ready = 1;
    printk(KERN_INFO "mt7921e: firmware ready; MAC %02x:%02x:%02x:%02x:%02x:%02x, "
           "%u spatial stream(s), HT=%u VHT=%u HE=%u 5GHz=%u\n",
           mt7921e_capabilities.mac_address[0],
           mt7921e_capabilities.mac_address[1],
           mt7921e_capabilities.mac_address[2],
           mt7921e_capabilities.mac_address[3],
           mt7921e_capabilities.mac_address[4],
           mt7921e_capabilities.mac_address[5],
           mt7921e_capabilities.spatial_streams,
           mt7921e_capabilities.ht, mt7921e_capabilities.vht,
           mt7921e_capabilities.he, mt7921e_capabilities.band_5ghz);
}

int mt7921e_is_ready(void) {
    return mt7921e_ready;
}

int mt7921e_get_capabilities(mt7921e_mcu_capabilities_t *capabilities) {
    if(!mt7921e_ready || capabilities == NULL)
        return -1;
    memcpy(capabilities, &mt7921e_capabilities, sizeof(*capabilities));
    return 0;
}

static void mt7921e_event_timer(uint64_t now_ns) {
    (void) now_ns;
    if(mt7921e_ready)
        (void) mt7921e_mcu_poll_events(8);
}

void mt7921e_init(void) {
    int found = pci_register_driver(&mt7921e_driver);
    net_timer_register(mt7921e_event_timer);
    printk(KERN_INFO "mt7921e: bound %d PCI device(s)\\n", found);
}
