#include "util.h"

/*
 * lspci [-n] [-v] [-k] [-x|-xxx|-xxxx] [-t] [-s bus:dev.fn]   PCI and PCI Express devices
 *   -n      numbers only (no vendor and device names)
 *   -v      everything about a device: BARs, interrupts, capabilities (MSI,
 *           MSI-X, PCI Express link), extended capabilities
 *   -x      configuration space in hexadecimal: 64 bytes, -xxx 256, -xxxx 4096
 *   -k      the kernel driver of each device
 *   -t      tree of the buses and bridges
 *   -s      only the devices whose address ends with this text ("01.1", "00:1f")
 * The devices come from the kernel (MX_INFO_DEVICES), what they say about
 * themselves from their configuration space (/dev/pci)
 */

typedef struct {
    char name[16];          // "00:01.1", the file name in /dev/pci
    int bus;
    int secondary;          // bridges: the bus behind it (-1: not a bridge)
    const mx_device_info_t *info;
    const char *class_name;
    long config_size;       // how much of config could be read
    uint8_t config[4096];
} pcidev_t;

static const struct {
    unsigned id;
    char *name;
} vendors[] = {
    {0x8086, "Intel Corporation"}, {0x8087, "Intel Corporation"}, {0x1022, "Advanced Micro Devices (AMD)"},
    {0x1002, "AMD/ATI"}, {0x10de, "NVIDIA Corporation"}, {0x1af4, "Red Hat (virtio)"}, {0x1b36, "Red Hat (QEMU)"},
    {0x1234, "QEMU/Bochs"}, {0x15ad, "VMware"}, {0x80ee, "InnoTek (VirtualBox)"}, {0x1414, "Microsoft (Hyper-V)"},
    {0x10ec, "Realtek Semiconductor"}, {0x14e4, "Broadcom"}, {0x168c, "Qualcomm Atheros"}, {0x17cb, "Qualcomm"},
    {0x1969, "Qualcomm Atheros"}, {0x144d, "Samsung Electronics"}, {0x1c5c, "SK hynix"}, {0x15b7, "Sandisk / WD"},
    {0x1987, "Phison"}, {0x126f, "Silicon Motion"}, {0x1e0f, "KIOXIA"}, {0x2646, "Kingston"}, {0x1cc1, "ADATA"},
    {0x1b4b, "Marvell"}, {0x1912, "Renesas"}, {0x1106, "VIA Technologies"}, {0x1039, "Silicon Integrated Systems"},
    {0x1180, "Ricoh"}, {0x1217, "O2 Micro"}, {0x197b, "JMicron"}, {0x1b21, "ASMedia"}, {0x10b5, "PLX Technology"},
    {0x1013, "Cirrus Logic"}, {0x5333, "S3 Graphics"}, {0x106b, "Apple"}, {0x1d0f, "Amazon"}, {0x1ae0, "Google"},
    {0x1000, "Broadcom / LSI"}, {0x9005, "Adaptec"}, {0x103c, "Hewlett-Packard"}, {0x1028, "Dell"},
    {0x104c, "Texas Instruments"}, {0x11ab, "Marvell"}, {0x1283, "ITE"}, {0x1095, "Silicon Image"},
    {0x1fc9, "Tehuti"}, {0x15b3, "Mellanox"}, {0x19e5, "Huawei"}, {0x1d17, "Zhaoxin"}, {0x0000, NULL}
};

static const struct {
    unsigned vendor, device;
    char *name;
} names[] = {
    {0x8086, 0x1237, "440FX - 82441FX PMC [Natoma]"}, {0x8086, 0x7000, "82371SB PIIX3 ISA [Natoma/Triton II]"},
    {0x8086, 0x7010, "82371SB PIIX3 IDE [Natoma/Triton II]"}, {0x8086, 0x7020, "82371SB PIIX3 USB"},
    {0x8086, 0x7113, "82371AB/EB/MB PIIX4 ACPI"}, {0x8086, 0x100e, "82540EM Gigabit Ethernet (e1000)"},
    {0x8086, 0x10d3, "82574L Gigabit Ethernet (e1000e)"}, {0x8086, 0x29c0, "82G33/G31/P35/P31 DRAM controller (Q35)"},
    {0x8086, 0x2918, "82801IB (ICH9) LPC interface"}, {0x8086, 0x2922, "82801IR/IO/IH (ICH9) 6 port SATA (AHCI)"},
    {0x8086, 0x2930, "82801I (ICH9) SMBus"}, {0x8086, 0x293e, "82801I (ICH9) HD Audio"},
    {0x8086, 0x2934, "82801I (ICH9) USB UHCI #1"}, {0x8086, 0x293a, "82801I (ICH9) USB2 EHCI #1"},
    {0x8086, 0x2668, "82801FB (ICH6) HD Audio"}, {0x8086, 0x24cd, "82801DB (ICH4) USB2 EHCI"},
    {0x1234, 0x1111, "Bochs/QEMU standard VGA"}, {0x1b36, 0x000d, "QEMU xHCI host controller"},
    {0x1b36, 0x0001, "QEMU PCI-PCI bridge"}, {0x1b36, 0x000c, "QEMU PCIe root port"}, {0x1b36, 0x0010, "QEMU NVM Express"},
    {0x1b36, 0x0100, "QXL paravirtual graphics"}, {0x1af4, 0x1000, "virtio network"}, {0x1af4, 0x1001, "virtio block"},
    {0x1af4, 0x1002, "virtio memory balloon"}, {0x1af4, 0x1003, "virtio console"}, {0x1af4, 0x1004, "virtio SCSI"},
    {0x1af4, 0x1005, "virtio RNG"}, {0x1af4, 0x1041, "virtio 1.0 network"}, {0x1af4, 0x1042, "virtio 1.0 block"},
    {0x1af4, 0x1050, "virtio 1.0 GPU"}, {0x1af4, 0x1052, "virtio 1.0 input"}, {0x80ee, 0xbeef, "VirtualBox graphics"},
    {0x80ee, 0xcafe, "VirtualBox guest service"}, {0x15ad, 0x0405, "SVGA II adapter"}, {0x10ec, 0x8139, "RTL-8100/8101L/8139"},
    {0x10ec, 0x8168, "RTL8111/8168/8411 Gigabit Ethernet"}, {0, 0, NULL}
};

static const struct {
    uint8_t cls, sub;       // sub 0xFF: any
    int progif;             // -1: any
    const char *name;
} class_names[] = {
    {0x00, 0x01, -1, "VGA compatible unclassified device"},
    {0x01, 0x00, -1, "SCSI storage controller"},
    {0x01, 0x01, -1, "IDE interface"},
    {0x01, 0x02, -1, "Floppy disk controller"},
    {0x01, 0x04, -1, "RAID bus controller"},
    {0x01, 0x05, -1, "ATA controller"},
    {0x01, 0x06, 0x01, "SATA controller (AHCI)"},
    {0x01, 0x06, -1, "SATA controller"},
    {0x01, 0x07, -1, "Serial attached SCSI controller"},
    {0x01, 0x08, 0x02, "NVMe controller"},
    {0x01, 0x08, -1, "Non-volatile memory controller"},
    {0x01, 0xFF, -1, "Mass storage controller"},
    {0x02, 0x00, -1, "Ethernet controller"},
    {0x02, 0x80, -1, "Network controller"},
    {0x02, 0xFF, -1, "Network controller"},
    {0x03, 0x00, -1, "VGA compatible controller"},
    {0x03, 0x01, -1, "XGA controller"},
    {0x03, 0x02, -1, "3D controller"},
    {0x03, 0xFF, -1, "Display controller"},
    {0x04, 0x00, -1, "Multimedia video controller"},
    {0x04, 0x01, -1, "Multimedia audio controller"},
    {0x04, 0x03, -1, "Audio device (HD Audio)"},
    {0x04, 0xFF, -1, "Multimedia controller"},
    {0x05, 0x00, -1, "RAM memory"},
    {0x05, 0xFF, -1, "Memory controller"},
    {0x06, 0x00, -1, "Host bridge"},
    {0x06, 0x01, -1, "ISA bridge"},
    {0x06, 0x04, -1, "PCI bridge"},
    {0x06, 0x07, -1, "CardBus bridge"},
    {0x06, 0x80, -1, "Bridge"},
    {0x06, 0xFF, -1, "Bridge"},
    {0x07, 0x00, -1, "Serial controller"},
    {0x07, 0x01, -1, "Parallel controller"},
    {0x07, 0x03, -1, "Modem"},
    {0x07, 0xFF, -1, "Communication controller"},
    {0x08, 0x00, -1, "PIC"},
    {0x08, 0x01, -1, "DMA controller"},
    {0x08, 0x02, -1, "Timer"},
    {0x08, 0x03, -1, "RTC"},
    {0x08, 0x05, -1, "SD host controller"},
    {0x08, 0x06, -1, "IOMMU"},
    {0x08, 0xFF, -1, "System peripheral"},
    {0x09, 0x00, -1, "Keyboard controller"},
    {0x09, 0x02, -1, "Mouse controller"},
    {0x09, 0xFF, -1, "Input device controller"},
    {0x0B, 0xFF, -1, "Processor"},
    {0x0C, 0x00, -1, "FireWire (IEEE 1394)"},
    {0x0C, 0x03, 0x00, "USB controller (UHCI)"},
    {0x0C, 0x03, 0x10, "USB controller (OHCI)"},
    {0x0C, 0x03, 0x20, "USB controller (EHCI, USB 2.0)"},
    {0x0C, 0x03, 0x30, "USB controller (xHCI, USB 3)"},
    {0x0C, 0x03, 0x40, "USB4 host controller"},
    {0x0C, 0x03, -1, "USB controller"},
    {0x0C, 0x05, -1, "SMBus"},
    {0x0C, 0x80, -1, "Serial bus controller"},
    {0x0C, 0xFF, -1, "Serial bus controller"},
    {0x0D, 0xFF, -1, "Wireless controller"},
    {0x0E, 0xFF, -1, "Intelligent controller"},
    {0x0F, 0xFF, -1, "Satellite communication controller"},
    {0x10, 0xFF, -1, "Encryption controller"},
    {0x11, 0xFF, -1, "Signal processing controller"},
    {0x12, 0xFF, -1, "Processing accelerator"},
    {0x13, 0xFF, -1, "Non-essential instrumentation"},
    {0xFF, 0xFF, -1, "Unassigned class"},
};

static const char *pci_class_name(uint8_t class_code, uint8_t subclass, uint8_t progif) {
    for(unsigned i = 0; i < sizeof(class_names) / sizeof(class_names[0]); i++) {
        if(class_names[i].cls != class_code)
            continue;
        if(class_names[i].sub != 0xFF && class_names[i].sub != subclass)
            continue;
        if(class_names[i].progif >= 0 && class_names[i].progif != progif)
            continue;
        return class_names[i].name;
    }
    return "Unknown device";
}

static int numeric = 0, verbose = 0, hex = 0, tree = 0, kernel_drv = 0;
static char *filter = NULL;

static char *vendor_name(unsigned id) {
    for(int i = 0; vendors[i].name; i++)
        if(vendors[i].id == id)
            return vendors[i].name;
    return NULL;
}

static char *device_name(unsigned vendor, unsigned device) {
    for(int i = 0; names[i].name; i++)
        if(names[i].vendor == vendor && names[i].device == device)
            return names[i].name;
    return NULL;
}

// The configuration space: bytes that could not be read are 0xFF, like missing ones of a device
static uint8_t r8(const pcidev_t *d, int off) {
    return off < d->config_size ? d->config[off] : 0xFF;
}

static uint16_t r16(const pcidev_t *d, int off) {
    return r8(d, off) | r8(d, off + 1) << 8;
}

static uint32_t r32(const pcidev_t *d, int off) {
    return r16(d, off) | (uint32_t) r16(d, off + 2) << 16;
}

static int by_address(const void *a, const void *b) {
    return strcmp(((const pcidev_t *) a)->name, ((const pcidev_t *) b)->name);
}

// The PCI devices in address order: their number, -1 on error (errno)
static int load(pcidev_t **list) {
    uint32_t count;
    mx_device_info_t *info = system_list(MX_INFO_DEVICES, &count);
    if(info == NULL || (*list = calloc(count + 1, sizeof(pcidev_t))) == NULL)
        return -1;
    int n = 0;
    for(uint32_t i = 0; i < count; i++) {
        if(info[i].bus != MX_BUS_PCI)
            continue;
        pcidev_t *d = &(*list)[n++];
        const mx_pci_id_t *id = &info[i].pci;
        char path[40];
        d->info = &info[i];
        snprintf(d->name, sizeof(d->name), "%.15s", prog_name(info[i].name));
        d->bus = id->bus;
        d->class_name = pci_class_name(id->class_code, id->subclass, id->progif);
        snprintf(path, sizeof(path), "/dev/%s", info[i].name);
        d->config_size = read_file(path, d->config, id->config_size);
        d->secondary = (r8(d, 0x0E) & 0x7F) == 1 ? r8(d, 0x19) : -1;
    }
    qsort(*list, n, sizeof(pcidev_t), by_address);
    return n;
}

static int matches(pcidev_t *d) {
    if(filter == NULL)
        return 1;
    int n = strlen(d->name), f = strlen(filter);
    return n >= f && strcmp(d->name + n - f, filter) == 0;
}

static void print_line(pcidev_t *d) {
    const mx_pci_id_t *id = &d->info->pci;
    printf("%s %s: ", d->name, d->class_name);
    char *v = numeric ? NULL : vendor_name(id->vendor);
    char *dn = numeric ? NULL : device_name(id->vendor, id->device);
    if(v)
        printf("%s ", v);
    if(dn)
        printf("%s ", dn);
    else if(v)
        printf("device %04x ", id->device);
    printf("[%04x:%04x]", id->vendor, id->device);
    if(id->revision)
        printf(" (rev %02x)", id->revision);
    printf("\n");
}

static void size_text(char *out, int len, uint64_t s) {
    if(s >= (1ULL << 30) && !(s & ((1ULL << 30) - 1)))
        snprintf(out, len, "%lu GB", (unsigned long) (s >> 30));
    else if(s >= (1 << 20) && !(s & ((1 << 20) - 1)))
        snprintf(out, len, "%lu MB", (unsigned long) (s >> 20));
    else if(s >= 1024 && !(s & 1023))
        snprintf(out, len, "%lu KB", (unsigned long) (s >> 10));
    else
        snprintf(out, len, "%lu bytes", (unsigned long) s);
}

static const char *pcie_speed(int s) {
    static const char *speeds[] = {"?", "2.5 GT/s", "5 GT/s", "8 GT/s", "16 GT/s", "32 GT/s", "64 GT/s"};
    return (s >= 1 && s <= 6) ? speeds[s] : "?";
}

static void print_caps(const pcidev_t *d) {
    if(!(r16(d, 0x06) & (1 << 4)))
        return;
    printf("\tCapabilities:\n");
    uint8_t ptr = r8(d, (r8(d, 0x0E) & 0x7F) == 2 ? 0x14 : 0x34) & 0xFC;
    for(int n = 0; ptr >= 0x40 && n < 48; n++) {
        uint8_t id = r8(d, ptr);
        switch(id) {
            case 0x01: {
                uint16_t pmc = r16(d, ptr + 2);
                uint16_t csr = r16(d, ptr + 4);
                printf("\t  [%02x] Power management: version %u, now D%u, supports D0%s%s D3", ptr, pmc & 7,
                       csr & 3, (pmc & (1 << 9)) ? " D1" : "", (pmc & (1 << 10)) ? " D2" : "");
                if(pmc >> 11)
                    printf(", wake (PME) from%s%s%s%s%s", (pmc & (1 << 11)) ? " D0" : "", (pmc & (1 << 12)) ? " D1" : "",
                           (pmc & (1 << 13)) ? " D2" : "", (pmc & (1 << 14)) ? " D3hot" : "", (pmc & (1 << 15)) ? " D3cold" : "");
                printf("\n");
                break;
            }
            case 0x05: {
                uint16_t ctl = r16(d, ptr + 2);
                printf("\t  [%02x] MSI: %s, %u vector%s (enabled %u), %s%s\n", ptr, (ctl & 1) ? "enabled" : "disabled",
                       1 << ((ctl >> 1) & 7), ((ctl >> 1) & 7) ? "s" : "", 1 << ((ctl >> 4) & 7),
                       (ctl & (1 << 7)) ? "64 bit" : "32 bit", (ctl & (1 << 8)) ? ", per vector masking" : "");
                break;
            }
            case 0x10: {
                uint16_t cap = r16(d, ptr + 2);
                static const char *types[] = {"endpoint", "legacy endpoint", "?", "?", "root port", "upstream switch port",
                                        "downstream switch port", "PCIe to PCI bridge", "PCI to PCIe bridge",
                                        "root complex integrated endpoint", "root complex event collector"};
                int type = (cap >> 4) & 0xF;
                printf("\t  [%02x] PCI Express %u: %s", ptr, cap & 0xF, type <= 10 ? types[type] : "?");
                if(type != 9 && type != 10) {
                    uint32_t lcap = r32(d, ptr + 0x0C);
                    uint16_t lsta = r16(d, ptr + 0x12);
                    printf(", link %s x%u (max %s x%u)", pcie_speed(lsta & 0xF), (lsta >> 4) & 0x3F,
                           pcie_speed(lcap & 0xF), (lcap >> 4) & 0x3F);
                }
                uint32_t dcap = r32(d, ptr + 4);
                printf(", max payload %u bytes\n", 128 << (dcap & 7));
                break;
            }
            case 0x11: {
                uint16_t ctl = r16(d, ptr + 2);
                uint32_t table = r32(d, ptr + 4);
                uint32_t pba = r32(d, ptr + 8);
                printf("\t  [%02x] MSI-X: %s, %u vectors, table BAR%u+0x%x, pending bits BAR%u+0x%x\n", ptr,
                       (ctl & (1 << 15)) ? "enabled" : "disabled", (ctl & 0x7FF) + 1, table & 7, table & ~7u,
                       pba & 7, pba & ~7u);
                break;
            }
            case 0x09:
                printf("\t  [%02x] Vendor specific (%u bytes)\n", ptr, r8(d, ptr + 2));
                break;
            case 0x0D:
                printf("\t  [%02x] Bridge subsystem: %04x:%04x\n", ptr, r16(d, ptr + 4), r16(d, ptr + 6));
                break;
            case 0x12:
                printf("\t  [%02x] SATA index/data pair\n", ptr);
                break;
            case 0x13:
                printf("\t  [%02x] Advanced features\n", ptr);
                break;
            case 0x03:
                printf("\t  [%02x] VPD (vital product data)\n", ptr);
                break;
            case 0x0A:
                printf("\t  [%02x] Debug port\n", ptr);
                break;
            case 0x0E:
                printf("\t  [%02x] AGP 8x\n", ptr);
                break;
            default:
                printf("\t  [%02x] capability 0x%02x\n", ptr, id);
                break;
        }
        ptr = r8(d, ptr + 1) & 0xFC;
    }
}

static void print_ext_caps(const pcidev_t *d) {
    if(d->config_size <= 0x100)
        return;
    uint16_t off = 0x100;
    uint32_t h = r32(d, off);
    if(h == 0 || h == 0xFFFFFFFF)
        return;
    static const struct { uint16_t id; const char *name; } ext[] = {
        {0x01, "Advanced Error Reporting"}, {0x02, "Virtual Channel"}, {0x03, "Device serial number"},
        {0x04, "Power budgeting"}, {0x0B, "Vendor specific"}, {0x0D, "Access control services"},
        {0x0E, "Alternative routing ID"}, {0x0F, "Address translation services"},
        {0x10, "SR-IOV"}, {0x13, "Page request"}, {0x15, "Resizable BAR"}, {0x17, "TPH requester"},
        {0x18, "Latency tolerance reporting"}, {0x19, "Secondary PCI Express"}, {0x1E, "L1 PM substates"},
        {0x1F, "Precision time measurement"}, {0x25, "Data link feature"}, {0x26, "Physical layer 16 GT/s"},
        {0x27, "Lane margining"}, {0, NULL}
    };
    printf("\tExtended capabilities:\n");
    for(int n = 0; n < 64 && off >= 0x100; n++) {
        h = r32(d, off);
        if(h == 0 || h == 0xFFFFFFFF)
            break;
        uint16_t id = h & 0xFFFF;
        const char *name = "?";
        for(int i = 0; ext[i].name; i++)
            if(ext[i].id == id)
                name = ext[i].name;
        printf("\t  [%03x] %s (id 0x%04x, version %u)\n", off, name, id, (h >> 16) & 0xF);
        off = (h >> 20) & 0xFFC;
    }
}

static void print_details(const pcidev_t *d) {
    const mx_pci_id_t *id = &d->info->pci;
    int type = r8(d, 0x0E) & 0x7F, pin = r8(d, 0x3D);
    printf("\tAddress:        %04x:%02x:%02x.%x\n", id->segment, id->bus, id->dev, id->func);
    printf("\tVendor:         0x%04x\n", id->vendor);
    printf("\tDevice:         0x%04x\n", id->device);
    printf("\tClass:          %02x.%02x.%02x %s\n", id->class_code, id->subclass, id->progif,
           pci_class_name(id->class_code, id->subclass, id->progif));
    printf("\tRevision:       0x%02x\n", id->revision);
    printf("\tDriver:         %s\n", d->info->driver[0] ? d->info->driver : "none");
    static const char *headers[] = {"device", "PCI-to-PCI bridge", "CardBus bridge"};
    printf("\tHeader:         type %u (%s)%s\n", type, type < 3 ? headers[type] : "?",
           (r8(d, 0x0E) & 0x80) ? ", multifunction" : "");
    if(id->subsys_vendor || id->subsys_id)
        printf("\tSubsystem:      %04x:%04x\n", id->subsys_vendor, id->subsys_id);
    uint16_t cmd = r16(d, 0x04), sta = r16(d, 0x06);
    printf("\tCommand:        0x%04x%s%s%s%s%s\n", cmd, (cmd & 1) ? " I/O" : "", (cmd & 2) ? " memory" : "",
           (cmd & 4) ? " bus-master" : "", (cmd & (1 << 8)) ? " SERR" : "", (cmd & (1 << 10)) ? " INTx-disabled" : "");
    printf("\tStatus:         0x%04x%s%s%s%s\n", sta, (sta & (1 << 3)) ? " interrupt" : "",
           (sta & (1 << 4)) ? " capabilities" : "", (sta & (1 << 5)) ? " 66MHz" : "",
           (sta & 0xF900) ? " errors" : "");
    if(pin)
        printf("\tInterrupt:      pin %c, line %u\n", 'A' + pin - 1, r8(d, 0x3C));
    else
        printf("\tInterrupt:      none\n");
    for(int i = 0; i < 6; i++) {
        const mx_resource_t *r = &d->info->resource[i];
        if(r->type == MX_RESOURCE_NONE)
            continue;
        char s[24];
        size_text(s, sizeof(s), r->size);
        if(r->type == MX_RESOURCE_IO)
            printf("\tBAR%d:           I/O ports 0x%lx, %s\n", i, (unsigned long) r->addr, s);
        else
            printf("\tBAR%d:           memory %s at 0x%lx, %s%s%s\n", i, (r32(d, 0x10 + i * 4) & 6) == 4 ? "64 bit" : "32 bit",
                   (unsigned long) r->addr, s, (r->flags & MX_RESOURCE_PREFETCH) ? ", prefetchable" : "",
                   r->addr == 0 ? ", not assigned" : "");
    }
    if(type == 0 && r32(d, 0x30))
        printf("\tExpansion ROM:  0x%x%s\n", r32(d, 0x30) & ~0x7FFu, (r32(d, 0x30) & 1) ? " (enabled)" : "");
    if(type == 1) {
        printf("\tBuses:          primary %u, secondary %u, subordinate %u\n", r8(d, 0x18), d->secondary, r8(d, 0x1A));
        uint16_t mb = r16(d, 0x20), ml = r16(d, 0x22);
        if(ml >= mb)
            printf("\tMemory window:  0x%x-0x%x\n", (uint32_t) (mb & 0xFFF0) << 16, ((uint32_t) (ml & 0xFFF0) << 16) | 0xFFFFF);
        uint8_t ib = r8(d, 0x1C), il = r8(d, 0x1D);
        if(il >= ib)
            printf("\tI/O window:     0x%x-0x%x\n", (ib & 0xF0) << 8, ((il & 0xF0) << 8) | 0xFFF);
    }
    printf("\tConfig space:   %s\n", id->config_size > 256 ? "4096 bytes (PCI Express, ECAM)" : "256 bytes (I/O ports)");
    print_caps(d);
    print_ext_caps(d);
}

static void print_driver(pcidev_t *d) {
    if(d->info->driver[0])
        printf("\tDriver in use: %s\n", d->info->driver);
}

static void print_hex(pcidev_t *d) {
    long want = (hex >= 4) ? 4096 : (hex >= 3) ? 256 : 64;
    if(d->config_size < 0) {
        printf("(the configuration space can't be read)\n");
        return;
    }
    hex_dump(d->config, d->config_size < want ? d->config_size : want, 0);
    if(d->config_size < want)
        printf("(the configuration space has %ld bytes: no PCI Express)\n", d->config_size);
}

/**
 * Tree: the devices of a bus, with the buses behind bridges inside them
 */
static void print_tree(pcidev_t *list, int n, int bus, int depth, int *seen) {
    if(bus < 0 || bus > 255 || seen[bus])
        return;
    seen[bus] = 1;
    for(int i = 0; i < n; i++) {
        pcidev_t *d = &list[i];
        if(d->bus != bus)
            continue;
        for(int k = 0; k < depth; k++)
            printf("    ");
        printf("+-%s %s", d->name + 3, d->class_name);
        char *v = vendor_name(d->info->pci.vendor);
        if(v && !numeric)
            printf(" (%s)", v);
        if(d->secondary >= 0)
            printf(" -> bus %02x", d->secondary);
        printf("\n");
        if(d->secondary >= 0)
            print_tree(list, n, d->secondary, depth + 1, seen);
    }
}

int main(int argc, char **argv) {
    for(int i = 1; i < argc; i++) {
        char *a = argv[i];
        if(strcmp(a, "-s") == 0 && i + 1 < argc) {
            filter = argv[++i];
            continue;
        }
        if(a[0] != '-') {
            fprintf(stderr, "usage: lspci [-n] [-v] [-k] [-x|-xxx|-xxxx] [-t] [-s bus:dev.fn]\n");
            return 2;
        }
        for(char *o = a + 1; *o; o++) {
            if(*o == 'n')
                numeric = 1;
            else if(*o == 'v')
                verbose = 1;
            else if(*o == 'x')
                hex++;
            else if(*o == 't')
                tree = 1;
            else if(*o == 'k')
                kernel_drv = 1;
        }
    }
    pcidev_t *list;
    int n = load(&list);
    if(n < 0) {
        fail("lspci", "devices");
        return 1;
    }
    if(tree) {
        static int seen[256];
        printf("PCI buses (%d devices)\n", n);
        for(int b = 0; b < 256; b++) {
            // Buses not behind a bridge: roots (host bridges)
            int found = 0, behind = 0;
            for(int i = 0; i < n; i++) {
                if(list[i].bus == b)
                    found = 1;
                if(list[i].secondary == b)
                    behind = 1;
            }
            if(found && !behind && !seen[b]) {
                printf("[bus %02x]\n", b);
                print_tree(list, n, b, 1, seen);
            }
        }
        return 0;
    }
    int shown = 0;
    for(int i = 0; i < n; i++) {
        pcidev_t *d = &list[i];
        if(!matches(d))
            continue;
        shown++;
        print_line(d);
        if(kernel_drv && !verbose)
            print_driver(d);
        if(verbose)
            print_details(d);
        if(hex)
            print_hex(d);
        if(verbose || hex)
            printf("\n");
    }
    if(filter && shown == 0) {
        fprintf(stderr, "lspci: no device %s\n", filter);
        return 1;
    }
    return 0;
}
