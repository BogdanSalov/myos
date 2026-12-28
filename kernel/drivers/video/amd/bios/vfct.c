#include "amd_internal.h"
#include <drivers/acpi.h>

#define VFCT_HEADER 76U
#define VFCT_IMAGE_HEADER 28U

/* Return 1 for a matching valid image, 0 if absent, -1 for malformed input.
 * VFCT has no segment field; only trust entries for PCI segment zero.
 */
int amd_vfct_find(const uint8_t *data, uint32_t size, const pci_dev_t *dev,
                  amd_atom_t *out) {
    if(!dev || !out)
        return -1;
    *out = (amd_atom_t) {0};
    if(dev->segment)
        return 0;
    if(!data || size < VFCT_HEADER || data[0] != 'V' || data[1] != 'F' ||
       data[2] != 'C' || data[3] != 'T' || amd_le32(data + 4) != size)
        return -1;
    uint32_t off = amd_le32(data + 52), lib = amd_le32(data + 56);
    uint32_t end = size;
    if(lib) {
        if(lib < VFCT_HEADER || lib > size)
            return -1;
        end = lib;
    }
    if(!off)
        return 0;
    if(off < VFCT_HEADER || off > end)
        return -1;
    int result = 0;
    amd_atom_t found = {0};
    while(off < end) {
        if(!amd_range(end, off, VFCT_IMAGE_HEADER))
            return -1;
        const uint8_t *h = data + off;
        uint32_t len = amd_le32(h + 24);
        off += VFCT_IMAGE_HEADER;
        if(!amd_range(end, off, len))
            return -1;
        if(len && amd_le32(h) == dev->bus && amd_le32(h + 4) == dev->dev &&
           amd_le32(h + 8) == dev->func && amd_le16(h + 12) == dev->vendor &&
           amd_le16(h + 14) == dev->device) {
            if(result || amd_atom_parse(data + off, len, &found) < 0)
                return -1;
            result = 1;
        }
        off += len;
    }
    if(result)
        *out = found;
    return result;
}

void amd_bios_discover(amd_gpu_t *gpu) {
    gpu->atom = (amd_atom_t) {0};
    acpi_table_t *t = acpi_find("VFCT");
    if(!t) {
        gpu->bios_state = AMD_BIOS_ABSENT;
        return;
    }
    int result = t->checksum_ok ?
        amd_vfct_find(t->data, t->length, gpu->dev, &gpu->atom) : -1;
    gpu->bios_state = result > 0 ? AMD_BIOS_VALID :
                      result < 0 ? AMD_BIOS_INVALID : AMD_BIOS_ABSENT;
    if(result <= 0)
        gpu->atom = (amd_atom_t) {0};
}
