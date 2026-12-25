#include "util.h"

/*
 * lspci [-n] [-v] [-k] [-x|-xxx|-xxxx] [-t] [-s bus:dev.fn]   PCI and PCI Express devices
 *   -n      numbers only (no vendor and device names)
 *   -v      everything the kernel knows: BARs, interrupts, capabilities (MSI,
 *           MSI-X, PCI Express link), extended capabilities
 *   -x      configuration space in hexadecimal: 64 bytes, -xxx 256, -xxxx 4096
 *   -k      the kernel driver of each device
 *   -t      tree of the buses and bridges
 *   -s      only the devices whose address ends with this text ("01.1", "00:1f")
 * The data comes from /proc/pci (text) and /dev/pci (configuration space)
 */

typedef struct {
    char addr[16];          // "0000:00:01.1"
    char name[16];          // file name in /proc/pci and /dev/pci: "00:01.1"
    unsigned vendor, device, class_code, revision, irq;
    int secondary;          // bridges: the bus behind it (-1: not a bridge)
    char class_name[64];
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

static unsigned hexval(char **p) {
    return (unsigned) parse_hex(p);
}

/**
 * Reads /proc/pci/devices. Returns the number of devices, -1 on error
 */
static int load(pcidev_t *list, int max) {
    static char text[16384];
    if(read_text("/proc/pci/devices", text, sizeof(text)) < 0)
        return -1;
    int n = 0;
    char *p = text;
    while(*p && n < max) {
        pcidev_t *d = &list[n];
        memset(d, 0, sizeof(*d));
        int k = 0;
        while(*p && *p != ' ' && k < 15)
            d->addr[k++] = *p++;
        // Segment 0 is not shown in the names
        strcpy(d->name, strncmp(d->addr, "0000:", 5) == 0 ? d->addr + 5 : d->addr);
        p++;
        d->vendor = hexval(&p);
        p++;
        d->device = hexval(&p);
        p++;
        d->class_code = hexval(&p);
        p++;
        d->revision = hexval(&p);
        p++;
        d->irq = parse_dec(&p);
        p++;
        if(*p == '-') {
            d->secondary = -1;
            p += 2;
        } else {
            d->secondary = parse_dec(&p);
        }
        p++;
        k = 0;
        while(*p && *p != '\n' && k < 63)
            d->class_name[k++] = *p++;
        if(*p == '\n')
            p++;
        n++;
    }
    return n;
}

static int matches(pcidev_t *d) {
    if(filter == NULL)
        return 1;
    int n = strlen(d->addr), f = strlen(filter);
    return n >= f && strcmp(d->addr + n - f, filter) == 0;
}

static void print_line(pcidev_t *d) {
    printf("%s %s: ", d->name, d->class_name);
    char *v = numeric ? NULL : vendor_name(d->vendor);
    char *dn = numeric ? NULL : device_name(d->vendor, d->device);
    if(v)
        printf("%s ", v);
    if(dn)
        printf("%s ", dn);
    else if(v)
        printf("device %04x ", d->device);
    printf("[%04x:%04x]", d->vendor, d->device);
    if(d->revision)
        printf(" (rev %02x)", d->revision);
    printf("\n");
}

static void print_details(pcidev_t *d) {
    static char text[16384], path[64];
    snprintf(path, sizeof(path), "/proc/pci/%s", d->name);
    if(read_text(path, text, sizeof(text)) < 0) {
        fail("lspci", path);
        return;
    }
    // Indent every line
    char *p = text;
    while(*p) {
        char *nl = strchr(p, '\n');
        if(nl)
            *nl = 0;
        printf("\t%s\n", p);
        if(!nl)
            break;
        p = nl + 1;
    }
}

static void print_driver(pcidev_t *d) {
    static char text[16384], path[64];
    snprintf(path, sizeof(path), "/proc/pci/%s", d->name);
    if(read_text(path, text, sizeof(text)) < 0)
        return;
    char *p = text;
    while(*p && strncmp(p, "Driver:", 7) != 0) {
        p = strchr(p, '\n');
        if(p == NULL)
            return;
        p++;
    }
    if(*p == 0)
        return;
    p += 7;
    while(*p == ' ')
        p++;
    char *nl = strchr(p, '\n');
    if(nl)
        *nl = 0;
    if(strcmp(p, "none") != 0)
        printf("\tKernel driver in use: %s\n", p);
}

static void print_hex(pcidev_t *d) {
    static unsigned char buf[4096];
    static char path[64];
    snprintf(path, sizeof(path), "/dev/pci/%s", d->name);
    long want = (hex >= 4) ? 4096 : (hex >= 3) ? 256 : 64;
    long n = read_file(path, buf, want);
    if(n < 0) {
        fail("lspci", path);
        return;
    }
    hex_dump(buf, n, 0);
    if(n < want)
        printf("(the configuration space has %ld bytes: no PCI Express)\n", n);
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
        // "0000:00:01.1": the bus is after the segment
        char *b = d->addr + 5;
        unsigned dbus = parse_hex(&b);
        if((int) dbus != bus)
            continue;
        for(int k = 0; k < depth; k++)
            printf("    ");
        printf("+-%s %s", d->name + 3, d->class_name);
        char *v = vendor_name(d->vendor);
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
    static pcidev_t list[256];
    int n = load(list, 256);
    if(n < 0) {
        fail("lspci", "/proc/pci/devices");
        return 1;
    }
    // In address order (bridges are walked depth first)
    for(int i = 0; i < n; i++)
        for(int j = i + 1; j < n; j++)
            if(strcmp(list[j].addr, list[i].addr) < 0) {
                pcidev_t t = list[i];
                list[i] = list[j];
                list[j] = t;
            }
    if(tree) {
        static int seen[256];
        printf("PCI buses (%d devices)\n", n);
        for(int b = 0; b < 256; b++) {
            // Buses not behind a bridge: roots (host bridges)
            int found = 0, behind = 0;
            for(int i = 0; i < n; i++) {
                char *p = list[i].addr + 5;
                if((int) parse_hex(&p) == b)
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
