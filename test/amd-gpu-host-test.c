/* Host-side tests: no device, no MMIO and no libc headers. */
#include "../kernel/drivers/video/amd/amd_internal.h"
#include <drivers/acpi.h>

#define CHECK(x) do { if(!(x)) return __LINE__; } while(0)

acpi_table_t *acpi_find(const char *name) {
    (void) name;
    return NULL;
}

static void put16(uint8_t *p, uint16_t v) {
    p[0] = v & 255U; p[1] = v >> 8;
}

static void put32(uint8_t *p, uint32_t v) {
    put16(p, (uint16_t) v); put16(p + 2, (uint16_t) (v >> 16));
}

static void atom_image(uint8_t *p) {
    p[0] = 0x55; p[1] = 0xaa;
    put16(p + 0x48, 0x50);
    put16(p + 0x50, 36);
    p[0x52] = 2; p[0x53] = 2;
    p[0x54] = 'A'; p[0x55] = 'T'; p[0x56] = 'O'; p[0x57] = 'M';
    put16(p + 0x50 + 30, 0x80);
    put16(p + 0x50 + 32, 0x90);
    put16(p + 0x80, 4);
    put16(p + 0x90, 6);
    put16(p + 0x94, 0xa0);
    put16(p + 0xa0, 4);
}

int main(void) {
    uint8_t rom[256] = {0};
    amd_atom_t atom;
    atom_image(rom);
    CHECK(amd_atom_parse(rom, sizeof(rom), &atom) == 0);
    CHECK(atom.format == 2 && atom.content == 2 && atom.data == 0x90);
    const uint8_t *table;
    uint16_t size;
    CHECK(amd_atom_data_table(&atom, 0, &table, &size) == 0);
    CHECK(table == rom + 0xa0 && size == 4);
    CHECK(amd_atom_data_table(&atom, 1, &table, &size) < 0);
    CHECK(amd_atom_parse(rom, 0x49, &atom) < 0 && !atom.image);
    CHECK(amd_atom_parse(rom, sizeof(rom), &atom) == 0);
    put16(rom + 0x94, 0xffff);
    CHECK(amd_atom_data_table(&atom, 0, &table, &size) < 0);
    put16(rom + 0x94, 0xa0);
    put16(rom + 0x90, 0xffff);
    CHECK(amd_atom_parse(rom, sizeof(rom), &atom) < 0);

    uint8_t vfct[76 + 28 + 256] = {0};
    vfct[0] = 'V'; vfct[1] = 'F'; vfct[2] = 'C'; vfct[3] = 'T';
    put32(vfct + 4, sizeof(vfct));
    put32(vfct + 52, 76);
    put32(vfct + 76, 3);
    put16(vfct + 76 + 12, 0x1002);
    put16(vfct + 76 + 14, 0x164c);
    put32(vfct + 76 + 24, 256);
    atom_image(vfct + 104);
    pci_dev_t dev = { .bus = 3, .vendor = 0x1002, .device = 0x164c,
                      .class_code = 3 };
    CHECK(amd_vfct_find(vfct, sizeof(vfct), &dev, &atom) == 1);
    CHECK(atom.image == vfct + 104);
    dev.bus = 4;
    CHECK(amd_vfct_find(vfct, sizeof(vfct), &dev, &atom) == 0 && !atom.image);
    dev.bus = 3; dev.segment = 1;
    CHECK(amd_vfct_find(vfct, sizeof(vfct), &dev, &atom) == 0);
    dev.segment = 0;
    put32(vfct + 76 + 24, 0xffffffffU);
    CHECK(amd_vfct_find(vfct, sizeof(vfct), &dev, &atom) < 0);
    put32(vfct + 76 + 24, 256);
    put32(vfct + 56, 100);
    CHECK(amd_vfct_find(vfct, sizeof(vfct), &dev, &atom) < 0);

    uint8_t fw[64] = {0};
    amd_fw_info_t info;
    put32(fw, sizeof(fw)); put32(fw + 4, 32);
    put16(fw + 8, 1); put16(fw + 12, 4);
    put32(fw + 16, 42); put32(fw + 20, 32); put32(fw + 24, 32);
    CHECK(amd_fw_parse(fw, sizeof(fw), &info) == 0);
    CHECK(info.version == 42 && info.payload_size == 32);
    CHECK(amd_fw_parse(fw, 31, &info) < 0 && !info.payload_size);
    put32(fw + 24, 28);
    CHECK(amd_fw_parse(fw, sizeof(fw), &info) < 0);
    put32(fw + 24, 32); put32(fw + 20, 0xffffffffU);
    CHECK(amd_fw_parse(fw, sizeof(fw), &info) < 0);

    const amd_asic_t *asic = amd_find_asic(&dev);
    CHECK(asic && asic->integrated && asic->memsize_reg == 0x378c);
    dev.device = 0x67df;
    asic = amd_find_asic(&dev);
    CHECK(asic && !asic->integrated && asic->memsize_reg == 0x5428);
    dev.device = 0xffff;
    CHECK(!amd_find_asic(&dev));
    return 0;
}
