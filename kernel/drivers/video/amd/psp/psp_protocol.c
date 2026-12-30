#include "amd_psp_queue.h"
#include "amd_memory.h"

static void put32(uint8_t *p, uint32_t v) {
    for(unsigned i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (i * 8));
}
static int address(uint64_t va, uint64_t size, uint64_t align) {
    return va && size && !(va & (align - 1)) && va <= AMD_GFX9_MC_MASK &&
           size - 1 <= AMD_GFX9_MC_MASK - va;
}
/* PSP GPCOM wire format. No pointer casts or implicit struct padding. */
int amd_psp_encode_ip_fw(uint8_t *cmd,uint32_t size,uint64_t fw_va,
                         uint32_t fw_size,uint32_t type) {
    /* PSP12 whitelist: CP, RLC and SDMA components only. */
    if(!cmd || size < AMD_PSP_CMD_BYTES ||
       !((type>=1 && type<=6) || (type>=8 && type<=10) ||
         (type>=20 && type<=22)) ||
       !address(fw_va, fw_size, AMD_GPU_PAGE) || (fw_size & 3U))
        return -1;
    for(unsigned i = 0; i < AMD_PSP_CMD_BYTES; i++) cmd[i] = 0;
    put32(cmd, AMD_PSP_CMD_BYTES);
    put32(cmd + 4, 1); /* buffer version */
    put32(cmd + 8, 6); /* LOAD_IP_FW */
    put32(cmd + 28, (uint32_t)fw_va);
    put32(cmd + 32, (uint32_t)(fw_va >> 32));
    put32(cmd + 36, fw_size);
    put32(cmd + 40, type);
    return 0;
}
int amd_psp_encode_load(uint8_t *cmd,uint32_t size,uint64_t fw_va,
                        uint32_t fw_size,unsigned engine) {
    return engine>1?-1:amd_psp_encode_ip_fw(cmd,size,fw_va,fw_size,9U+engine);
}
int amd_psp_encode_frame(uint8_t *frame, uint32_t size, uint64_t cmd_va,
                          uint64_t fence_va, uint32_t fence) {
    if(!frame || size < AMD_PSP_FRAME_BYTES || !fence ||
       !address(cmd_va, AMD_PSP_CMD_BYTES, AMD_GPU_PAGE) ||
       !address(fence_va, 4, 4))
        return -1;
    for(unsigned i = 0; i < AMD_PSP_FRAME_BYTES; i++) frame[i] = 0;
    put32(frame, (uint32_t)cmd_va);
    put32(frame + 4, (uint32_t)(cmd_va >> 32));
    put32(frame + 8, AMD_PSP_CMD_BYTES);
    put32(frame + 12, (uint32_t)fence_va);
    put32(frame + 16, (uint32_t)(fence_va >> 32));
    put32(frame + 20, fence);
    /* VMID 0, ordinary kernel frame, all reserved bytes zero. */
    return 0;
}

/* SETUP_TMR is encoded only, not submitted. The caller must establish
 * actual ownership, placement and protection of the TMR first. */
int amd_psp_encode_tmr(uint8_t *cmd,uint32_t size,uint64_t va,uint64_t pa,uint32_t bytes) {
    if(!cmd || size<AMD_PSP_CMD_BYTES || bytes!=AMD_PSP_TMR_BYTES ||
       !address(va,bytes,AMD_PSP_TMR_ALIGNMENT) ||
       !address(pa,bytes,AMD_PSP_TMR_ALIGNMENT))return -1;
    for(unsigned i=0;i<AMD_PSP_CMD_BYTES;i++)cmd[i]=0;
    put32(cmd,AMD_PSP_CMD_BYTES);
    put32(cmd+4,1);put32(cmd+8,5);
    put32(cmd+28,(uint32_t)va);put32(cmd+32,(uint32_t)(va>>32));
    put32(cmd+36,bytes);put32(cmd+40,2); /* virtual + physical */
    put32(cmd+44,(uint32_t)pa);put32(cmd+48,(uint32_t)(pa>>32));
    return 0;
}
static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}
int amd_psp_decode_response(const uint8_t *cmd,uint32_t size,amd_psp_response_t *out) {
    if(!out)return -1;
    *out=(amd_psp_response_t){0};
    if(!cmd || size<AMD_PSP_CMD_BYTES || get32(cmd)!=AMD_PSP_CMD_BYTES ||
       get32(cmd+4)!=1)return -1;
    const uint8_t *p=cmd+AMD_PSP_RESPONSE_OFFSET;
    out->status=get32(p);
    out->fw_addr=((uint64_t)get32(p+12)<<32)|get32(p+8);
    out->tmr_size=get32(p+16);
    out->attestation_va=((uint64_t)get32(p+68)<<32)|get32(p+64);
    return out->status?-1:0;
}
/* PSP ring WPTR units are DWORDs, unlike SDMA's byte registers. */
int amd_psp_frame_slot(uint32_t wptr,uint32_t *offset,uint32_t *next) {
    const uint32_t ring_dw=AMD_PSP_RING_BYTES/4,frame_dw=AMD_PSP_FRAME_BYTES/4;
    if(!offset || !next || wptr>=ring_dw || wptr%frame_dw)return -1;
    *offset=wptr*4;*next=(wptr+frame_dw)%ring_dw;
    return 0;
}

int amd_psp_encode_query(uint8_t *cmd,uint32_t size) {
    if(!cmd || size<AMD_PSP_CMD_BYTES)return -1;
    for(unsigned i=0;i<AMD_PSP_CMD_BYTES;i++)cmd[i]=0;
    put32(cmd,AMD_PSP_CMD_BYTES);put32(cmd+4,1);
    put32(cmd+8,AMD_PSP_CMD_QUERY_ATTESTATION);
    return 0;
}

int amd_psp_encode_destroy_tmr(uint8_t *cmd,uint32_t size){
    if(!cmd || size<AMD_PSP_CMD_BYTES)return -1;
    for(unsigned i=0;i<AMD_PSP_CMD_BYTES;i++)cmd[i]=0;
    put32(cmd,AMD_PSP_CMD_BYTES);put32(cmd+4,1);put32(cmd+8,AMD_PSP_CMD_DESTROY_TMR);
    return 0;
}
