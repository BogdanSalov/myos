#include "amd_internal.h"
#include <mm/kheap.h>
#include <shared/string.h>

/* GFX9.3 uses one MEC image. Do not upload a jump table as executable code.
 * Each PSP component gets its own page-aligned, read-only GART BO. */
static int component(amd_gpu_t *g,const uint8_t *image,uint32_t total,
                     uint32_t off,uint32_t len,uint32_t type,uint32_t version) {
    amd_gfx_firmware_t *f=&g->gfx_firmware;
    if(!len || ((off|len)&3U) || !amd_range(total,off,len) ||
       f->count>=AMD_GFX_FW_COMPONENTS)return -1;
    amd_gfx_fw_component_t *c=&f->item[f->count];
    if(amd_bo_alloc(g,&c->bo,len,AMD_GPU_PAGE,0)<0)return -1;
    f->count++;
    c->type=type;c->bytes=len;c->version=version;
    memcpy(c->bo.cpu,image+off,len);
    return amd_bo_gpu_address(g,&c->bo,0,len,&c->gpu_va);
}
static int cp(amd_gpu_t *g,const uint8_t *image,uint32_t n,
              const amd_fw_info_t *i,uint32_t type) {
    if(i->header_major!=1 || i->header_minor!=0 || amd_le32(image+4)<44)return -1;
    uint32_t words=i->payload_size/4,jt=amd_le32(image+36),sz=amd_le32(image+40);
    if(jt>words || sz>words-jt)return -1;
    if(type==4) {
        if(!jt || !sz || jt+sz!=words)return -1;
        if(component(g,image,n,i->payload_offset,jt*4,4,i->version)<0)return -1;
        return component(g,image,n,i->payload_offset+jt*4,sz*4,5,i->version);
    }
    return component(g,image,n,i->payload_offset,i->payload_size,type,i->version);
}
static int rlc(amd_gpu_t *g,const uint8_t *image,uint32_t n,const amd_fw_info_t *i) {
    uint32_t header=amd_le32(image+4);
    if(i->header_major!=2 || i->header_minor>1 || header<(i->header_minor?156U:104U))
        return -1;
    /* Four register-list arrays are metadata, not PSP executables. */
    for(unsigned off=72;off<104;off+=8){
        uint32_t len=amd_le32(image+off),pos=amd_le32(image+off+4);
        if(len && (pos<header || ((len|pos)&3U) || !amd_range(n,pos,len)))return -1;
    }
    if(component(g,image,n,i->payload_offset,i->payload_size,8,i->version)<0)return -1;
    if(i->header_minor){
        static const uint32_t types[]={22,20,21};
        for(unsigned j=0;j<3;j++){
            const uint8_t *p=image+108+16*j;
            uint32_t len=amd_le32(p+8),pos=amd_le32(p+12);
            if(len && (pos<header || component(g,image,n,pos,len,types[j],amd_le32(p))<0))return -1;
        }
    }
    return 0;
}
void amd_gfx_firmware_release(amd_gpu_t *g) {
    if(!g || g->hw_unsafe || g->gart.frozen || g->gfx_firmware.attempted)return;
    amd_gfx_firmware_t *f=&g->gfx_firmware;
    while(f->count){
        if(amd_bo_release(g,&f->item[f->count-1].bo)<0)return;
        f->item[--f->count]=(amd_gfx_fw_component_t){0};
    }
    *f=(amd_gfx_firmware_t){0};
}
int amd_gfx_firmware_stage(amd_gpu_t *g) {
    if(!g || !g->asic || g->asic->device!=AMD_DEVICE_LUCIENNE ||
       g->hw_unsafe || g->gart.frozen || g->prepare_state!=1 ||
       !g->gart_plan.valid || g->gfx_firmware.count || g->gfx_firmware.attempted)return -1;
    static const struct {const char *path;uint32_t type;} files[]={
        {"/config/firmware/amdgpu/renoir_ce.bin",3},
        {"/config/firmware/amdgpu/renoir_pfp.bin",2},
        {"/config/firmware/amdgpu/renoir_me.bin",1},
        {"/config/firmware/amdgpu/renoir_mec.bin",4},
        {"/config/firmware/amdgpu/renoir_rlc.bin",8}
    };
    enum amd_fw_state state=AMD_FW_VALID;
    for(unsigned j=0;j<sizeof(files)/sizeof(files[0]);j++){
        uint8_t *image;uint32_t n;amd_fw_info_t i;
        state=amd_firmware_read(files[j].path,&image,&n,&i);
        if(state!=AMD_FW_VALID)goto fail;
        int r=files[j].type==8?rlc(g,image,n,&i):cp(g,image,n,&i,files[j].type);
        kfree(image);
        if(r<0){state=AMD_FW_INVALID;goto fail;}
    }
    g->gfx_firmware.state=AMD_FW_VALID;g->gfx_firmware.ready=1;return 0;
fail:
    amd_gfx_firmware_release(g);g->gfx_firmware.state=state;return -1;
}
