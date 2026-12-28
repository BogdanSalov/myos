#include "amd_internal.h"

/* Validate a common ATOM table header and its complete declared extent. */
static int table_at(const uint8_t *image, uint32_t size, uint16_t off,
                    uint16_t minimum, uint16_t *len) {
    if(!off || !amd_range(size, off, 4))
        return -1;
    uint16_t n = amd_le16(image + off);
    if(n < minimum || !amd_range(size, off, n))
        return -1;
    *len = n;
    return 0;
}

int amd_atom_parse(const uint8_t *image, uint32_t size, amd_atom_t *out) {
    if(!out)
        return -1;
    *out = (amd_atom_t) {0};
    if(!image || size < 0x4a || image[0] != 0x55 || image[1] != 0xaa)
        return -1;
    uint16_t rom = amd_le16(image + 0x48), len;
    if(table_at(image, size, rom, 34, &len) < 0)
        return -1;
    const uint8_t *h = image + rom;
    int atom = h[4] == 'A' && h[5] == 'T' && h[6] == 'O' && h[7] == 'M';
    int mota = h[4] == 'M' && h[5] == 'O' && h[6] == 'T' && h[7] == 'A';
    if(!atom && !mota)
        return -1;
    uint16_t commands = amd_le16(h + 30), data = amd_le16(h + 32);
    if(table_at(image, size, data, 4, &len) < 0 || ((len - 4) & 1))
        return -1;
    if(commands && (table_at(image, size, commands, 4, &len) < 0 ||
                    ((len - 4) & 1)))
        return -1;
    *out = (amd_atom_t) { .image = image, .size = size, .rom = rom,
        .commands = commands, .data = data, .format = h[2], .content = h[3] };
    return 0;
}

int amd_atom_data_table(const amd_atom_t *atom, unsigned index,
                        const uint8_t **table, uint16_t *size) {
    uint16_t master;
    if(!atom || !atom->image || !table || !size ||
       table_at(atom->image, atom->size, atom->data, 4, &master) < 0 ||
       ((master - 4) & 1) || index >= (unsigned) ((master - 4) / 2))
        return -1;
    uint16_t off = amd_le16(atom->image + atom->data + 4 + index * 2);
    if(table_at(atom->image, atom->size, off, 4, size) < 0)
        return -1;
    *table = atom->image + off;
    return 0;
}
