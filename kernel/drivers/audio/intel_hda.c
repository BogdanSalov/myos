/* Intel High Definition Audio controller and codec discovery. */
#include <arch/x86_64/clock.h>
#include <drivers/intel_hda.h>
#include <drivers/mmio.h>
#include <drivers/pci.h>
#include <kmsg.h>

#define HDA_GCAP        0x00
#define HDA_VMIN        0x02
#define HDA_VMAJ        0x03
#define HDA_GCTL        0x08
#define HDA_WAKEEN      0x0c
#define HDA_STATESTS    0x0e
#define HDA_INTCTL      0x20
#define HDA_CORBCTL     0x4c
#define HDA_RIRBCTL     0x5c
#define HDA_ICOI        0x60
#define HDA_ICII        0x64
#define HDA_ICIS        0x68
#define HDA_BAR_MIN     0x6c

#define HDA_CRST        (1U << 0)
#define HDA_CODEC_MASK  0x7fffU
#define HDA_ICB         (1U << 0)
#define HDA_IRV         (1U << 1)
#define HDA_GET_PARAMETER       0xf00U
#define HDA_GET_CONFIG_DEFAULT  0xf1cU

#define HDA_PARAM_VENDOR_ID     0x00
#define HDA_PARAM_NODE_COUNT    0x04
#define HDA_PARAM_FUNCTION_TYPE 0x05
#define HDA_PARAM_WIDGET_CAPS   0x09
#define HDA_PARAM_PIN_CAPS      0x0c

#define HDA_AUDIO_FUNCTION      0x01
#define HDA_WIDGET_OUTPUT       0x00
#define HDA_WIDGET_PIN          0x04
#define HDA_PIN_OUTPUT_CAPABLE  (1U << 4)

#define PCI_CAP_PM      0x01
#define PCI_BAR0_REG    0x10
#define PCI_PMCSR       0x04
#define PCI_PM_STATE    0x0003U
#define PCI_PM_PME_EN   (1U << 8)
#define PCI_PM_PME_STS  (1U << 15)

static int hda_power_up(pci_dev_t *dev) {
    uint16_t pm = pci_find_cap(dev, PCI_CAP_PM);
    if(!pm)
        return 0;

    uint16_t reg = pm + PCI_PMCSR;
    uint16_t control = pci_config_read16(dev->segment, dev->bus, dev->dev, dev->func, reg);
    if(control == 0xffffU)
        return -1;
    if(!(control & PCI_PM_STATE))
        return 0;

    /* A D3hot function may lose its BAR registers when brought to D0. */
    uint32_t low = pci_config_read32(dev->segment, dev->bus, dev->dev, dev->func, PCI_BAR0_REG);
    uint32_t high = 0;
    if(dev->bar[0].type == PCI_BAR_MEM64)
        high = pci_config_read32(dev->segment, dev->bus, dev->dev, dev->func, PCI_BAR0_REG + 4);
    pci_config_write16(dev->segment, dev->bus, dev->dev, dev->func, reg,
                       control & ~(PCI_PM_STATE | PCI_PM_PME_EN | PCI_PM_PME_STS));
    mdelay(10);
    if(pci_config_read16(dev->segment, dev->bus, dev->dev, dev->func, reg) & PCI_PM_STATE)
        return -1;
    pci_config_write32(dev->segment, dev->bus, dev->dev, dev->func, PCI_BAR0_REG, low);
    if(dev->bar[0].type == PCI_BAR_MEM64)
        pci_config_write32(dev->segment, dev->bus, dev->dev, dev->func, PCI_BAR0_REG + 4, high);
    return 0;
}

static int hda_set_reset(volatile void *mmio, uint32_t crst) {
    /* The other global control bits can stay clear in polling mode. */
    mmio_write32(mmio, HDA_GCTL, crst);
    for(unsigned elapsed = 0; elapsed < 10000; elapsed += 10) {
        uint32_t control = mmio_read32(mmio, HDA_GCTL);
        if(control == 0xffffffffU)
            return -1;
        if((control & HDA_CRST) == crst)
            return 0;
        udelay(10);
    }
    return -1;
}

static int hda_reset(volatile void *mmio) {
    mmio_write32(mmio, HDA_INTCTL, 0);
    mmio_write16(mmio, HDA_WAKEEN, 0);
    if(mmio_read32(mmio, HDA_GCTL) & HDA_CRST)
        mmio_write16(mmio, HDA_STATESTS, HDA_CODEC_MASK);
    if(hda_set_reset(mmio, 0) < 0)
        return -1;
    mdelay(1); /* Hold link reset before releasing the codecs. */
    if(hda_set_reset(mmio, HDA_CRST) < 0)
        return -1;
    mdelay(2); /* Let codecs signal presence after the link leaves reset. */
    mmio_write8(mmio, HDA_CORBCTL, 0);
    mmio_write8(mmio, HDA_RIRBCTL, 0);
    return 0;
}

/* Send one immediate verb with the CORB and RIRB engines stopped. */
static int hda_read_verb(volatile void *mmio, unsigned address, unsigned node,
                         unsigned verb, unsigned payload, uint32_t *response) {
    if(mmio_read16(mmio, HDA_ICIS) & HDA_ICB)
        return -1;
    mmio_write16(mmio, HDA_ICIS, HDA_IRV); /* Clear the previous response (W1C). */
    mmio_write32(mmio, HDA_ICOI, (address << 28) | (node << 20) | (verb << 8) | payload);
    mmio_write16(mmio, HDA_ICIS, HDA_ICB);
    for(unsigned elapsed = 0; elapsed < 10000; elapsed += 10) {
        if((mmio_read16(mmio, HDA_ICIS) & (HDA_ICB | HDA_IRV)) == HDA_IRV) {
            *response = mmio_read32(mmio, HDA_ICII);
            mmio_write16(mmio, HDA_ICIS, HDA_IRV);
            return 0;
        }
        udelay(10);
    }
    return -1;
}

static int hda_parameter(volatile void *mmio, unsigned address, unsigned node,
                         unsigned parameter, uint32_t *value) {
    return hda_read_verb(mmio, address, node, HDA_GET_PARAMETER, parameter, value);
}

static int hda_child_nodes(volatile void *mmio, unsigned address, unsigned node,
                           unsigned *first, unsigned *end) {
    uint32_t value;
    if(hda_parameter(mmio, address, node, HDA_PARAM_NODE_COUNT, &value) < 0)
        return -1;
    *first = (value >> 16) & 0xffU;
    unsigned count = value & 0xffU;
    *end = *first + count;
    return (*end <= 256U && (*first != 0 || count == 0)) ? 0 : -1;
}

static int hda_discover_outputs(volatile void *mmio, unsigned address) {
    unsigned first_group, group_end;
    if(hda_child_nodes(mmio, address, 0, &first_group, &group_end) < 0)
        return -1;

    for(unsigned group = first_group; group < group_end; group++) {
        uint32_t type;
        if(hda_parameter(mmio, address, group, HDA_PARAM_FUNCTION_TYPE, &type) < 0)
            return -1;
        if((type & 0xffU) != HDA_AUDIO_FUNCTION)
            continue;

        unsigned first_node, node_end;
        if(hda_child_nodes(mmio, address, group, &first_node, &node_end) < 0)
            return -1;
        for(unsigned node = first_node; node < node_end; node++) {
            uint32_t caps;
            if(hda_parameter(mmio, address, node, HDA_PARAM_WIDGET_CAPS, &caps) < 0)
                return -1;
            unsigned widget_type = (caps >> 20) & 0xfU;
            if(widget_type == HDA_WIDGET_OUTPUT) {
                printk(KERN_INFO "intel-hda: codec %u group %u node 0x%02x output converter (%s)\n",
                       address, group, node, (caps & (1U << 9)) ? "digital" : "analog");
            } else if(widget_type == HDA_WIDGET_PIN) {
                uint32_t pin_caps, config;
                if(hda_parameter(mmio, address, node, HDA_PARAM_PIN_CAPS, &pin_caps) < 0)
                    return -1;
                if(!(pin_caps & HDA_PIN_OUTPUT_CAPABLE))
                    continue;
                if(hda_read_verb(mmio, address, node, HDA_GET_CONFIG_DEFAULT, 0, &config) < 0)
                    return -1;
                /* Port connectivity 01 means the pin has no physical connection. */
                if(config >> 30 != 1U)
                    printk(KERN_INFO "intel-hda: codec %u group %u node 0x%02x output pin (config=0x%08x)\n",
                           address, group, node, config);
            }
        }
    }
    return 0;
}

static int hda_probe(pci_dev_t *dev, const pci_id_t *id) {
    (void)id;
    const pci_bar_t *bar = &dev->bar[0];
    const char *failure = "BAR0 unavailable";
    if((bar->type != PCI_BAR_MEM32 && bar->type != PCI_BAR_MEM64) ||
       !bar->addr || bar->size < HDA_BAR_MIN)
        goto fail;
    failure = "cannot enter D0";
    if(hda_power_up(dev) < 0)
        goto fail;
    failure = "cannot disable PCI bus mastering";
    if(pci_disable_busmaster(dev) < 0)
        goto fail;
    failure = "cannot map BAR0";
    volatile void *mmio = pci_map_bar(dev, 0, 0);
    if(!mmio)
        goto fail;
    failure = "invalid HD Audio version";
    unsigned major = mmio_read8(mmio, HDA_VMAJ);
    unsigned minor = mmio_read8(mmio, HDA_VMIN);
    if(major != 1 || minor == 0xffU)
        goto fail;
    failure = "link reset timed out";
    if(hda_reset(mmio) < 0)
        goto fail;

    unsigned capabilities = mmio_read16(mmio, HDA_GCAP);
    unsigned codecs = mmio_read16(mmio, HDA_STATESTS) & HDA_CODEC_MASK;
    unsigned identified = 0;
    for(unsigned address = 0; address < 15; address++) {
        if(!(codecs & (1U << address)))
            continue;
        uint32_t codec_id;
        if(hda_parameter(mmio, address, 0, HDA_PARAM_VENDOR_ID, &codec_id) < 0 ||
           (codec_id >> 16) == 0 || (codec_id >> 16) == 0xffffU) {
            printk(KERN_WARNING "intel-hda: %04x:%02x:%02x.%x codec %u did not return a valid ID\n",
                   dev->segment, dev->bus, dev->dev, dev->func, address);
            continue;
        }
        identified++;
        printk(KERN_INFO "intel-hda: %04x:%02x:%02x.%x codec %u %04x:%04x\n",
               dev->segment, dev->bus, dev->dev, dev->func,
               address, codec_id >> 16, codec_id & 0xffffU);
        if(hda_discover_outputs(mmio, address) < 0)
            printk(KERN_WARNING "intel-hda: %04x:%02x:%02x.%x codec %u topology incomplete\n",
                   dev->segment, dev->bus, dev->dev, dev->func, address);
    }
    mmio_write16(mmio, HDA_STATESTS, codecs);
    printk(KERN_INFO "intel-hda: %04x:%02x:%02x.%x [%04x:%04x] ready, HDA %u.%u, "
           "streams in=%u out=%u bidi=%u, codec mask=0x%04x, identified=%u\n",
           dev->segment, dev->bus, dev->dev, dev->func, dev->vendor, dev->device,
           major, minor, (capabilities >> 8) & 0xfU, (capabilities >> 12) & 0xfU,
           (capabilities >> 3) & 0x1fU, codecs, identified);
    return 0;

fail:
    printk(KERN_WARNING "intel-hda: %04x:%02x:%02x.%x [%04x:%04x] probe failed: %s\n",
           dev->segment, dev->bus, dev->dev, dev->func, dev->vendor, dev->device, failure);
    return -1;
}

static const pci_id_t hda_ids[] = {
    {0x8086, PCI_ANY_ID, 0x04, 0x03, PCI_ANY_CLASS, 1},
    PCI_ID_END,
};

static pci_driver_t hda_driver = {
    .name = "intel-hda",
    .ids = hda_ids,
    .probe = hda_probe,
};

void intel_hda_init(void) {
    pci_register_driver(&hda_driver);
}
