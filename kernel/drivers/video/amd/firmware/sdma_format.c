#include "amd_internal.h"

/* SDMA v1.0/v1.1 header. Jump-table offsets and sizes are DWORDs.
 * Validate containment before staging. No claim of signature verification. */
int amd_sdma_fw_parse(const uint8_t *data,uint32_t size,amd_fw_info_t *out) {
    if(!out)return -1;
    *out=(amd_fw_info_t){0};
    amd_fw_info_t info;
    if(amd_fw_parse(data,size,&info)<0 || info.header_major!=1 ||
       info.header_minor>1 || info.ip_major!=4 ||
       amd_le32(data+4)<(info.header_minor ? 52U:48U))
        return -1;
    uint32_t words=info.payload_size/4;
    info.feature_version=amd_le32(data+32);
    info.change_version=amd_le32(data+36);
    info.jt_offset=amd_le32(data+40);
    info.jt_size=amd_le32(data+44);
    if(info.jt_offset>words || info.jt_size>words-info.jt_offset)return -1;
    if(info.header_minor && amd_le32(data+48)>size-info.payload_offset-info.payload_size)
        return -1;
    *out=info;
    return 0;
}
