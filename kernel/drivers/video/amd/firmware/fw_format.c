#include "amd_internal.h"

/* Common AMD firmware header, 32 bytes. Structural validation only:
 * block-specific headers, CRC/authentication and upload are future stages. */
int amd_fw_parse(const uint8_t *data, uint32_t size, amd_fw_info_t *out) {
    if(!out)
        return -1;
    *out = (amd_fw_info_t) {0};
    if(!data || size < 32 || amd_le32(data) != size)
        return -1;
    uint32_t header = amd_le32(data + 4), len = amd_le32(data + 20),
             off = amd_le32(data + 24);
    if(header < 32 || header > size || !amd_le16(data + 8) ||
       !len || off < header || !amd_range(size, off, len) ||
       (off & 3U) || (len & 3U))
        return -1;
    *out = (amd_fw_info_t) { .version = amd_le32(data + 16),
        .payload_size = len, .payload_offset = off,
        .header_major = amd_le16(data + 8), .header_minor = amd_le16(data + 10),
        .ip_major = amd_le16(data + 12), .ip_minor = amd_le16(data + 14) };
    return 0;
}
