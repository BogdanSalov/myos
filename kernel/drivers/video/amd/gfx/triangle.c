#include "amd_internal.h"
#include <drivers/dma_mem.h>

/* gfx90c vertex/fragment shader text emitted by LLVM 19 from the adjacent
 * triangle_shaders.ll (individual entrypoints). No scratch or descriptors.
 * VS uses v0 vertex ID, five VGPRs; PS exports a constant RGBA color. */
static const uint32_t vs_code[]={
    0x7e0402ffU,0x3f400000U,0x7d940081U,0x00060480U,0x7e0802ffU,
    0xbf400000U,0x7d9a0080U,0x00060704U,0x7d980082U,0x7e020280U,
    0x00000902U,0x7e0402f2U,0xc40008cfU,0x02010003U,0xbf810000U
};
static const uint32_t ps_code[]={
    0x7e000280U,0x7e0202f2U,0xc400180fU,0x01000001U,0xbf810000U
};
/* Only fixed driver-owned graphics state, no arbitrary command submission.
 * Register numbers are relative to the GFX9 context/SH/UCONFIG windows. */
static int emit(amd_pm4_t *p,unsigned op,const uint32_t *v,unsigned n){
    if(!p || !p->words || !n || p->used>p->capacity || n+1>p->capacity-p->used)return -1;
    p->words[p->used++]=0xc0000000U|((n-1)<<16)|(op<<8);
    for(unsigned i=0;i<n;i++)p->words[p->used++]=v[i];
    return 0;
}
static int reg(amd_pm4_t *p,unsigned op,uint32_t offset,uint32_t value){
    const uint32_t v[]={offset,value};return emit(p,op,v,2);
}
int amd_pm4_triangle(amd_pm4_t *p,const amd_gpuvm_t *vm,uint64_t vs,uint64_t ps,
                     uint64_t color,uint64_t fence){
    if(!p || !vm || ((vs|ps|color)&255U) || (fence&7U) ||
       amd_gpuvm_validate_range(vm,vs,sizeof(vs_code),AMD_GPUVM_READ|AMD_GPUVM_EXEC)<0 ||
       amd_gpuvm_validate_range(vm,ps,sizeof(ps_code),AMD_GPUVM_READ|AMD_GPUVM_EXEC)<0 ||
       amd_gpuvm_validate_range(vm,color,AMD_TRIANGLE_BYTES,AMD_GPUVM_WRITE)<0 ||
       amd_gpuvm_validate_range(vm,fence,8,AMD_GPUVM_WRITE)<0)return -1;
    unsigned old=p->used;
    /* Fresh instruction/scalar/texture cache state before shader fetch. */
    const uint32_t acquire[]={0x28c40000U,0xffffffffU,0xffffffU,0,0,10};
    if(emit(p,0x58,acquire,6)<0)goto fail;
#define CT(r,v) do{if(reg(p,0x69,r,v)<0)goto fail;}while(0)
#define SH(r,v) do{if(reg(p,0x76,r,v)<0)goto fail;}while(0)
#define UC(r,v) do{if(reg(p,0x79,r,v)<0)goto fail;}while(0)
    /* Disable depth, stencil, blending, MSAA, DCC and other render targets.
     * Single linear 2D RGBA8 surface: 64 pixels x 4 bytes = 256B pitch. */
    CT(0x000,0);CT(0x003,0);CT(0x00e,0);CT(0x00f,0);
    CT(0x200,0);CT(0x203,0);CT(0x1e0,0);
    CT(0x202,0x00cc0010U);CT(0x08e,15);CT(0x08f,15);
    CT(0x318,(uint32_t)(color>>8));CT(0x319,(uint32_t)(color>>40));
    CT(0x31a,(63U<<14)|63U);CT(0x31b,0);
    CT(0x31c,(10U<<2)|(1U<<15)|(1U<<17));CT(0x31d,1U<<28);
    CT(0x1e8,63); /* GFX9 CB_MRT0_EPITCH: pitch minus one */
    CT(0x31e,0);CT(0x31f,0);CT(0x320,0);CT(0x321,0);CT(0x322,0);
    CT(0x325,0);CT(0x326,0);
    /* Viewport: x/y scale and offset = 32.0; z range 0..1. */
    CT(0x00c,0);CT(0x00d,0x00400040U);CT(0x080,0);
    CT(0x081,0x80000000U);CT(0x082,0x00400040U);
    CT(0x090,0x80000000U);CT(0x091,0x00400040U);
    CT(0x094,0x80000000U);CT(0x095,0x00400040U);
    CT(0x0b4,0);CT(0x0b5,0x3f800000U);
    CT(0x10f,0x42000000U);CT(0x110,0x42000000U);
    CT(0x111,0x42000000U);CT(0x112,0x42000000U);
    CT(0x113,0x3f800000U);CT(0x114,0);
    CT(0x204,1U<<19);CT(0x205,0);CT(0x206,0x43fU);CT(0x207,0);
    CT(0x290,0);CT(0x292,2);CT(0x293,0);CT(0x2d5,0);
    CT(0x2f8,0);CT(0x30e,0xffffffffU);CT(0x30f,0xffffffffU);
    CT(0x2fa,0x3f800000U);CT(0x2fb,0x3f800000U);
    CT(0x2fc,0x3f800000U);CT(0x2fd,0x3f800000U);
    /* Vertex / pixel shader resource metadata from LLVM. */
    SH(0x46,0xffffU);SH(0x47,0);SH(0x07,0xffffU);
    SH(0x48,(uint32_t)(vs>>8));SH(0x49,(uint32_t)(vs>>40));
    SH(0x4a,0x2f0001U);SH(0x4b,0);
    SH(0x08,(uint32_t)(ps>>8));SH(0x09,(uint32_t)(ps>>40));
    SH(0x0a,0x2f0000U);SH(0x0b,0);
    CT(0x1b1,0);CT(0x1b3,1);CT(0x1b4,1);CT(0x1b6,0);
    CT(0x1c3,4);CT(0x1c4,0);CT(0x1c5,9);
    /* VGT primitive type: triangle list; no index or vertex buffer. */
    UC(0x242,4);UC(0x24b,0);
    /* VGT_MAX/MIN_VTX_INDX, INDX_OFFSET: the reset maximum is 0, which
     * clamps all three vertices to the first one. */
    UC(0x248,0xffffffffU);UC(0x249,0);UC(0x24a,0);
    const uint32_t instances[]={1},draw[]={3,2};
    if(emit(p,0x2f,instances,1)<0 || emit(p,0x2d,draw,2)<0 ||
       amd_pm4_release64(p,fence,1)<0 || amd_pm4_pad(p,8)<0)goto fail;
#undef CT
#undef SH
#undef UC
    return 0;
fail:
    p->used=old;return -1;
}

/* A fence is not proof of rasterization. Count only exact GPU-produced
 * RGBA bytes, require an interior pixel, untouched corners, and area
 * compatible with a 48x48 triangle (expected 1152 pixels). */
int amd_triangle_verify(const volatile uint32_t *pixels,unsigned *red,unsigned *bad){
    if(!pixels || !red || !bad)return -1;
    *red=*bad=0;
    for(unsigned y=0;y<64;y++)for(unsigned x=0;x<64;x++){
        uint32_t p=pixels[y*64+x];
        /* Pixel centers at half-integers. Allow a one-pixel edge
         * tolerance, but require the entire strict interior and
         * forbid writes outside the expanded triangle. */
        int dx=(int)(2*x+1)-64, yy=(int)(2*y+1);
        if(dx<0)dx=-dx;
        int edge=112-yy-2*dx;
        int inside=yy>=18 && yy<=110 && edge>=4;
        int outside=yy<14 || yy>114 || edge< -4;
        if(p==0xff0000ffU){(*red)++;if(outside)(*bad)++;}
        else if(p || inside)(*bad)++;
    }
    return !*bad && *red>=1050 && *red<=1250 &&
        pixels[32*64+32]==0xff0000ffU &&
        !pixels[0] && !pixels[63] && !pixels[63*64] && !pixels[4095]?0:-1;
}

enum amd_hw_status amd_graphics_boot(amd_gpu_t *g){
    if(!g || g->hw_unsafe || !g->graphics.ready || g->graphics.attempted ||
       g->client_vm.ctx || g->mec_queue.active)return AMD_HW_UNAVAILABLE;
    amd_graphics_boot_t *q=&g->graphics;
    amd_gpu_context_t *c=&g->graphics_context;
    c->vm.allocator=g->gart.allocator;
    uint32_t vh,ph,ch,ih,fh;
    enum amd_hw_status s=amd_rlc_start(g);
    if(s!=AMD_HW_READY)return s;
    q->stage=2;
    s=AMD_HW_UNAVAILABLE;
    if(amd_context_create(c,AMD_GFX_TEST_VA,16ULL<<20)<0 ||
       amd_context_alloc(c,AMD_GPU_PAGE,AMD_GPU_PAGE,AMD_GPUVM_READ|AMD_GPUVM_EXEC,&vh)<0 ||
       amd_context_alloc(c,AMD_GPU_PAGE,AMD_GPU_PAGE,AMD_GPUVM_READ|AMD_GPUVM_EXEC,&ph)<0 ||
       amd_context_alloc(c,AMD_TRIANGLE_BYTES,AMD_GPU_PAGE,AMD_GPUVM_READ|AMD_GPUVM_WRITE,&ch)<0 ||
       amd_context_alloc(c,AMD_GPU_PAGE,AMD_GPU_PAGE,AMD_GPUVM_READ,&ih)<0 ||
       amd_context_alloc(c,AMD_GPU_PAGE,AMD_GPU_PAGE,AMD_GPUVM_READ|AMD_GPUVM_WRITE,&fh)<0)goto release;
    const amd_context_bo_t *v=amd_context_get(c,vh),*p=amd_context_get(c,ph),
        *color=amd_context_get(c,ch),*ib=amd_context_get(c,ih),*fence=amd_context_get(c,fh);
    if(!v || !p || !color || !ib || !fence)goto release;
    for(unsigned i=0;i<sizeof(vs_code)/4;i++)((uint32_t*)v->cpu)[i]=vs_code[i];
    for(unsigned i=0;i<sizeof(ps_code)/4;i++)((uint32_t*)p->cpu)[i]=ps_code[i];
    for(unsigned i=0;i<AMD_TRIANGLE_BYTES/4;i++)((uint32_t*)color->cpu)[i]=0;
    amd_pm4_t commands;
    if(amd_pm4_init(&commands,ib->cpu,AMD_GPU_PAGE/4)<0 ||
       amd_pm4_triangle(&commands,&c->vm,v->va,p->va,color->va,fence->va)<0)goto release;
    q->stage=3;
    s=amd_context_bind(g,c);
    if(s!=AMD_HW_READY)goto release;
    q->stage=4;
    s=amd_graphics_start(g);
    if(s!=AMD_HW_READY)goto release;
    q->stage=5;
    /* Prove PFP/ME ring DMA before any state or draw packet. This
     * writeback lives in the ring's VMID0 BO, not the shader VM. */
    uint32_t smoke[8];
    amd_pm4_t probe;
    volatile uint64_t *wb=(volatile uint64_t*)((uint8_t*)q->ring.cpu+AMD_GPU_PAGE+16);
    if(amd_pm4_init(&probe,smoke,8)<0 ||
       amd_pm4_write32(&probe,q->ring_va+AMD_GPU_PAGE+16,AMD_GFX_TEST_WORD)<0 ||
       amd_pm4_pad(&probe,8)<0){s=AMD_HW_UNAVAILABLE;goto release;}
    s=amd_graphics_submit(g,smoke,probe.used,wb,AMD_GFX_TEST_WORD);
    if(s!=AMD_HW_READY)goto release;
    q->stage=6;
    /* Real graphics IB (not MEC IB_VALID), private VMID1. */
    uint32_t draw[]={0xc0023f00U,(uint32_t)ib->va,(uint32_t)(ib->va>>32),
        commands.used|(AMD_CLIENT_VMID<<24),0x80000000U,0x80000000U,0x80000000U,0x80000000U};
    /* Submit the RLC clear-state preamble via the graphics ring first. */
    uint32_t *ring=(uint32_t*)q->ring.cpu+q->wptr;
    if(q->wptr>32 || g->rlc.dwords>960 || g->rlc.dwords<2 || !g->rlc.csb.cpu){s=AMD_HW_UNAVAILABLE;goto release;}
    const uint32_t *csb=g->rlc.csb.cpu;
    /* RLC CSB already contains the final CLEAR_STATE packet. */
    if(csb[g->rlc.dwords-2]!=0xc0001200U || csb[g->rlc.dwords-1]){s=AMD_HW_UNAVAILABLE;goto release;}
    for(unsigned i=0;i<g->rlc.dwords;i++)ring[i]=csb[i];
    unsigned n=g->rlc.dwords;
    /* CE partition base, then graphics IB. */
    ring[n++]=0xc0021100U;ring[n++]=3;ring[n++]=0x8000;ring[n++]=0x8000;
    /* Explicit index type (16-bit) using indexed UCONFIG, even for
     * automatic indices, as part of the GFX9 CP startup sequence. */
    ring[n++]=0xc0017900U;ring[n++]=0x20000243U;ring[n++]=0;
    ring[n++]=0xc0004200U;ring[n++]=0; /* PFP_SYNC_ME */
    for(unsigned i=0;i<8;i++)ring[n++]=draw[i];
    /* The draw ends with a cache-flushing RELEASE_MEM fence. */
    while(n&7U)ring[n++]=0x80000000U;
    c->published=1;q->stage=7;
    s=amd_graphics_submit(g,ring,n,fence->cpu,1);
    if(s!=AMD_HW_READY)return s;
    c->published=0;q->stage=8;
    dma_rmb();
    int result=amd_triangle_verify(color->cpu,&q->red_pixels,&q->unexpected_pixels);
    s=amd_graphics_stop(g);
    if(s!=AMD_HW_READY)return s;
    /* Keep the completed context and surface pinned until reboot: graphics
     * context state still contains its addresses; no runtime reset yet. */
    if(result<0)return AMD_HW_VERIFY_FAILED;
    q->verified=1;q->stage=9;return AMD_HW_READY;
release:
    if(g->hw_unsafe)return s;
    if(q->active && amd_graphics_stop(g)!=AMD_HW_READY)return AMD_HW_RESTORE_FAILED;
    if(g->client_vm.ctx==c && amd_context_unbind(g)!=AMD_HW_READY)return AMD_HW_RESTORE_FAILED;
    if(c->ready && amd_context_destroy(c)<0){amd_quarantine(g);return AMD_HW_RESTORE_FAILED;}
    return s;
}
