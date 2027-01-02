/*
 * AMD GPU core: read-only discovery of firmware-initialized hardware.
 * Default probe is read-only; explicit late hardware tests are separate.
 */
#include "amd_internal.h"
#include "psp/psp_regs.h"
#include <drivers/amd_gpu.h>
#include <boot_info.h>
#include <mm/paging.h>
#include <mm/kheap.h>
#include <shared/string.h>
#include <kmsg.h>

static amd_gpu_t *gpus[PCI_MAX_DEVICES];
static int late_init_done;
static unsigned gpu_count;

static int amd_probe(pci_dev_t *dev, const pci_id_t *id) {
    (void) id;
    const amd_asic_t *asic = amd_find_asic(dev);
    const pci_bar_t *vram = &dev->bar[AMD_VRAM_BAR];
    const pci_bar_t *regs = &dev->bar[AMD_REG_BAR];
    const char *failure = "unsupported display function";
    if(!asic || dev->header_type != 0 || dev->class_code != AMD_DISPLAY_CLASS ||
       gpu_count >= PCI_MAX_DEVICES)
        goto fail;
    failure = "invalid BAR0 or BAR5";
    if(!amd_memory_bar(vram, 1) ||
       !amd_memory_bar(regs, asic->memsize_reg + sizeof(uint32_t)) ||
       regs->prefetch || regs->size > 16ULL * 1024 * 1024)
        goto fail;
    failure = "GPU not in D0 or memory decoding disabled";
    if(!amd_pci_accessible(dev))
        goto fail;

    /* A secondary device may be unposted even in D0. Only touch the boot GPU
     * automatically. amdgpu=probe opts into reading other accessible devices. */
    char arg[16];
    int explicit_probe = cmdline_get("amdgpu", arg, sizeof(arg)) &&
                         strcmp(arg, "probe") == 0;
    failure = "not the firmware framebuffer GPU (use amdgpu=probe to opt in)";
    if(!explicit_probe && !amd_contains_boot_fb(vram))
        goto fail;

    failure = "cannot allocate GPU state";
    amd_gpu_t *gpu = kmalloc(sizeof(*gpu));
    if(!gpu)
        goto fail;
    failure = "cannot map register BAR";
    volatile void *mmio = vmm_map_mmio(regs->addr, regs->size, 0);
    if(!mmio) {
        kfree(gpu);
        goto fail;
    }
    *gpu = (amd_gpu_t) { .dev = dev, .asic = asic, .regs = mmio };
    failure = "required IP discovery failed (GPU may not be posted)";
    if(amd_ip_discover(gpu) < 0) {
        kfree(gpu); /* MMIO mappings have kernel lifetime. */
        goto fail;
    }
    if(amd_lifecycle_move(gpu, AMD_LIFE_DISCOVERED) < 0) {
        kfree(gpu);
        goto fail;
    }
    gpus[gpu_count++] = gpu;
    unsigned mib = (unsigned) (gpu->vram_size >> 20);
    printk(KERN_INFO "amdgpu: %04x:%02x:%02x.%x %s bootstrap ready, "
           "%s %u MiB, BAR0 0x%lx (%lu bytes), BAR5 0x%lx (%lu bytes)\n",
           dev->segment, dev->bus, dev->dev, dev->func, asic->family,
           asic->integrated ? "UMA VRAM" : "VRAM", mib,
           vram->addr, vram->size, regs->addr, regs->size);
    return 0;

fail:
    printk(KERN_WARNING "amdgpu: %04x:%02x:%02x.%x [%04x:%04x] probe skipped: %s\n",
           dev->segment, dev->bus, dev->dev, dev->func, dev->vendor, dev->device, failure);
    return -1;
}


static void amd_inspect(pci_dev_t *dev, struct props *p) {
    for(unsigned i = 0; i < gpu_count; i++)
        if(gpus[i]->dev == dev) {
            amd_inspect_gpu(gpus[i], p);
            return;
        }
}

static pci_driver_t amd_driver = {
    .name = "amdgpu",
    .ids = amd_ids,
    .probe = amd_probe,
    .inspect = amd_inspect,
};

void amd_gpu_init(void) {
    char arg[16];
    if(cmdline_get("amdgpu", arg, sizeof(arg)) && strcmp(arg, "off") == 0)
        return;

    /* Discover other AMD graphics devices, but do not claim or map them. */
    for(int i = 0; i < pci_count(); i++) {
        pci_dev_t *dev = pci_get(i);
        if(!dev || dev->vendor != AMD_VENDOR || dev->class_code != AMD_DISPLAY_CLASS)
            continue;
        const amd_asic_t *asic = amd_find_asic(dev);
        printk(KERN_INFO "amdgpu: found %04x:%02x:%02x.%x [%04x:%04x] rev %02x (%s)\n",
               dev->segment, dev->bus, dev->dev, dev->func, dev->vendor,
               dev->device, dev->revision, asic ? asic->family : "unsupported ASIC");
    }
    pci_register_driver(&amd_driver);
}

void amd_gpu_firmware_init(void) {
    if(late_init_done)
        return;
    late_init_done = 1;
    char arg[256];
    int maximum = cmdline_get("amdgpu", arg, sizeof(arg)) && strcmp(arg, "max") == 0;
    int prepare = cmdline_get("amdgpu_prepare", arg, sizeof(arg)) &&
                  (!arg[0] || strcmp(arg, "1") == 0);
    int ih_start = 0, sdma_prepare = 0, gart_start = 0, psp_start = 0, gart_check = 0;
    int psp_query = 0, psp_load = 0, tmr_setup = 0, sdma_run = 0, smu_query = 0, gfx_prepare = 0, gfx_load = 0, compute = 0, tmr_cycle = 0;
    int smu_clocks=0,triangle=0,transfer=0;
    /* amdgpu=on is the mode for daily use, the others are experiments.
     * force: also after a start that hung the machine. */
    int force=cmdline_get("amdgpu",arg,sizeof(arg)) && strcmp(arg,"force")==0;
    int daily=force || (cmdline_get("amdgpu",arg,sizeof(arg)) && strcmp(arg,"on")==0);
    int use_doorbell=cmdline_get("amdgpu_doorbell",arg,sizeof(arg)) && strcmp(arg,"1")==0;
    int force_awake=cmdline_get("amdgpu_power",arg,sizeof(arg)) && strcmp(arg,"awake")==0;
    enum amd_hw_mode mode = AMD_HW_SNAPSHOT;
    if(cmdline_get("amdgpu_hw", arg, sizeof(arg))) {
        if(strcmp(arg, "max") == 0) maximum = 1;
        if(strcmp(arg, "triangle") == 0) { triangle=1; prepare=force_awake=1; gfx_load=sdma_prepare=gart_start=psp_start=tmr_setup=1; }
        if(strcmp(arg, "smu-query") == 0) smu_query = 1;
        if(strcmp(arg, "smu-clocks") == 0) smu_clocks = 1;
        if(strcmp(arg, "gfx") == 0) gfx_prepare = 1;
        if(strcmp(arg, "gfx-load") == 0) { gfx_load=1; sdma_prepare=1; gart_start=1; psp_start=1; tmr_setup=1; }
        if(strcmp(arg, "compute") == 0) { compute=1; gfx_load=1; sdma_prepare=1; gart_start=1; psp_start=1; tmr_setup=1; }
        if(strcmp(arg, "tlb") == 0) mode = AMD_HW_TEST_TLB;
        if(strcmp(arg, "root") == 0) mode = AMD_HW_TEST_ROOT;
        if(strcmp(arg, "context") == 0) mode = AMD_HW_TEST_CONTEXT;
        if(strcmp(arg, "ih") == 0) ih_start = 1;
        if(strcmp(arg, "sdma") == 0) sdma_prepare = 1;
        if(strcmp(arg, "gart") == 0) { sdma_prepare = 1; gart_start = 1; }
        if(strcmp(arg, "gart-check") == 0) { sdma_prepare = 1; gart_start = 1; gart_check = 1; }
        if(strcmp(arg, "psp-ring") == 0) { sdma_prepare = 1; gart_start = 1; psp_start = 1; }
        if(strcmp(arg, "psp-query") == 0) { sdma_prepare = 1; gart_start = 1; psp_start = 1; psp_query = 1; }
        if(strcmp(arg, "tmr-cycle") == 0) { sdma_prepare=1; gart_start=1; psp_start=1; tmr_setup=1; tmr_cycle=1; }
        if(strcmp(arg, "tmr") == 0) { sdma_prepare = 1; gart_start = 1; psp_start = 1; tmr_setup = 1; }
        if(strcmp(arg, "psp-load") == 0) { sdma_prepare = 1; gart_start = 1; psp_start = 1; psp_load = 1; }
        if(strcmp(arg, "sdma-run") == 0) { sdma_prepare = 1; gart_start = 1; psp_start = 1; psp_load = 1; sdma_run = 1; }
    }
    /* Maximum is an ordered bring-up, not a combination of destructive tests.
     * No attestation query: the PSP firmware of an APU does not support it.
     * Keep GART/PSP/TMR live; IH must not start before GART and offline BOs. */
    if(maximum) {
        prepare = force_awake = 1;
        smu_query = smu_clocks = gfx_prepare = gfx_load = compute = 1;
        sdma_prepare = gart_start = psp_start = psp_load = tmr_setup = sdma_run = 1;
        ih_start = gart_check = tmr_cycle = 0;
        mode = AMD_HW_SNAPSHOT;
        if(!cmdline_get("amdgpu_doorbell", arg, sizeof(arg))) use_doorbell = 1;
        printk(KERN_INFO "amdgpu: maximum guarded bring-up requested\n");
    }
    if(cmdline_get("amdgpu_triangle",arg,sizeof(arg)) && strcmp(arg,"1")==0) {
        triangle=1;prepare=force_awake=gfx_load=sdma_prepare=gart_start=psp_start=tmr_setup=1;
    }
    if(daily || (cmdline_get("amdgpu_vulkan",arg,sizeof(arg)) && strcmp(arg,"1")==0)){
        transfer=1;prepare=force_awake=smu_query=smu_clocks=1;
        sdma_prepare=gart_start=psp_start=psp_load=tmr_setup=sdma_run=1;
        ih_start=gart_check=tmr_cycle=0;mode=AMD_HW_SNAPSHOT;
    }
    if(triangle) {
        ih_start=gart_check=tmr_cycle=0;
        mode=AMD_HW_SNAPSHOT;
        printk(KERN_INFO "amdgpu: experimental offscreen graphics triangle requested\n");
    }
    int guarded=0;
    for(unsigned i=0;i<gpu_count;i++)
        guarded|=daily && gpus[i]->asic->device==AMD_DEVICE_LUCIENNE;
    if(guarded && amd_guard_begin(force)<0)return;
    unsigned transfer_ordinal=0;
    for(unsigned i = 0; i < gpu_count; i++) {
        amd_gpu_t *gpu = gpus[i];
        int awake_failed=0;
        if(smu_query && gpu->asic->device==AMD_DEVICE_LUCIENNE) {
            enum amd_hw_status r=amd_smu_query_versions(gpu);
            printk(KERN_INFO "amdgpu: SMU version query: %s\n",amd_hw_status_name(r));
        }
        if(smu_clocks && gpu->asic->device==AMD_DEVICE_LUCIENNE){
            enum amd_hw_status r=amd_smu_query_clocks(gpu);
            printk(KERN_INFO "amdgpu: SMU clocks: %s GFX=%u FCLK=%u MHz\n",
                   amd_hw_status_name(r),gpu->smu.gfx_mhz,gpu->smu.fabric_mhz);
        }
        if(force_awake && prepare && gpu->asic->device==AMD_DEVICE_LUCIENNE){
            enum amd_hw_status r=amd_smu_set_gfxoff(gpu,0);
            printk(KERN_INFO "amdgpu: GFXOFF disallow: %s (previous=0x%x response=0x%x msg=0x%x sent=%u)\n",
                   amd_hw_status_name(r),gpu->smu.previous_response,gpu->smu.response,
                   gpu->smu.previous_message,gpu->smu.sent);
            awake_failed=r!=AMD_HW_READY;
            if(awake_failed && gpu->smu.blocked){
                printk(KERN_INFO "amdgpu: uncertain SMU state, hardware activation deferred\n");
                continue;
            }
            if(awake_failed)
                printk(KERN_INFO "amdgpu: GFXOFF not acquired; continue guarded PSP/TMR bring-up, skip MEC\n");
        }
        if(prepare && gpu->asic->device==AMD_DEVICE_LUCIENNE){
            enum amd_dma_domain domain=amd_dma_domain_probe(gpu);
            printk(KERN_INFO "amdgpu: DMA domain: %s\n",amd_dma_domain_name(domain));
            if(domain!=AMD_DMA_IDENTITY && domain!=AMD_DMA_TRANSLATED)continue;
        }
        if(prepare && gpu->asic->device == AMD_DEVICE_LUCIENNE) {
            int ready = amd_prepare_resources(gpu);
            printk(KERN_INFO "amdgpu: %s offline resource preparation: %s\n",
                   gpu->asic->family, ready == 0 ? "ready" : "failed");
            if(ready == 0) {
                int staged = amd_psp_stage_sdma(gpu);
                printk(KERN_INFO "amdgpu: %s SDMA staging: %s\n",
                       gpu->asic->family, staged == 0 ? "CPU buffer ready" : "unavailable");
                amd_hardware_inspect(gpu, mode);
                if(ih_start) {
                    int r = 0;
                    if(gpu->dma_domain==AMD_DMA_TRANSLATED)r=pci_enable_busmaster(gpu->dev);
                    if(!r)r=amd_ih_start(gpu);
                    if(r && gpu->dma_domain==AMD_DMA_TRANSLATED && !gpu->ih_hw.start_attempted)
                        if(pci_stop_dma_checked(gpu->dev))amd_quarantine(gpu);
                    printk(KERN_INFO "amdgpu: IH/MSI activation: %d (0=enabled, no interrupt proof)\n", r);
                }
                if(!ih_start && (maximum || staged == 0 || (psp_start && !psp_load)) &&
                   gpu->gart_plan.valid && !gpu->hw_unsafe) {
                    int queued = amd_psp_queue_prepare(gpu);
                    printk(KERN_INFO "amdgpu: PSP offline queue: %s\n",
                           queued == 0 ? "prepared" : "unavailable");
                }
                if(gfx_load) {
                    int r=amd_gfx_firmware_stage(gpu);
                    printk(KERN_INFO "amdgpu: GFX9 firmware components: %u, stage=%d\n",
                           gpu->gfx_firmware.count,r);
                }
                if(compute && gpu->gfx_firmware.ready &&
                   (amd_rlc_prepare(gpu)<0 || amd_mec_configure(gpu,0,0,use_doorbell)<0 || amd_mec_prepare(gpu)<0)) {
                    gpu->compute_result=AMD_HW_UNAVAILABLE;
                    printk(KERN_INFO "amdgpu: MEC queue allocation failed\n");
                }
                if(triangle && gpu->gfx_firmware.ready &&
                   ((!gpu->rlc.ready && amd_rlc_prepare(gpu)<0) || amd_graphics_prepare(gpu)<0))
                    printk(KERN_INFO "amdgpu: graphics ring preparation failed\n");
                if(gfx_prepare) {
                    int r=amd_gfx_prepare(gpu);
                    printk(KERN_INFO "amdgpu: private GPUVM/PM4 test: %s (not submitted)\n",r==0?"prepared":"unavailable");
                }
                if(sdma_prepare) {
                    amd_sdma_inspect(gpu);
                    /* PSP/GFX use independent BOs, not the SDMA job. */
                    int r = (!psp_start || sdma_run) ? amd_sdma_prepare(gpu):0;
                    if(!psp_start || sdma_run)
                        printk(KERN_INFO "amdgpu: SDMA offline command test: %s (not submitted)\n",
                               r == 0 ? "prepared" : "unavailable");
                    if(psp_start && (!gpu->psp_queue.ready ||
                       gpu->psp_hw.state != AMD_HW_READY || !gpu->psp_hw.ring_empty))
                        gpu->psp_hw.ring_result = AMD_HW_SKIPPED;
                    /* An optional SDMA test allocation failure must not prevent
                     * independent PSP/GFX bring-up in maximum mode. */
                    if(maximum && !gpu->hw_unsafe) r = 0;
                    if(transfer){
                        if(amd_sdma_queue_prepare(gpu)<0)
                            printk(KERN_WARNING "amdgpu: no memory for the copy queue\n");
                        if(gpu->dma_domain==AMD_DMA_TRANSLATED && amd_transfer_prepare(gpu)<0)
                            printk(KERN_WARNING "amdgpu: Vulkan transfer pool unavailable\n");
                        if(daily && amd_screen_prepare(gpu)<0)
                            printk(KERN_WARNING "amdgpu: no buffer for the screen\n");
                    }
                    if((psp_load || tmr_setup) && (maximum || !gfx_load || gpu->gfx_firmware.ready)) {
                        const boot_info_t *boot=get_boot_info();
                        int claim=boot && boot->gpu_tmr.valid ? amd_tmr_claim(gpu,boot) :
                            amd_tmr_claim_native(gpu,boot);
                        gpu->tmr_result=claim==0 && amd_tmr_reserve(gpu)==0 ? AMD_HW_READY:AMD_HW_UNAVAILABLE;
                        printk(KERN_INFO "amdgpu: TMR ownership: %s, reservation: %s\n",
                            amd_tmr_owner_name(gpu->tmr_owner_status),amd_hw_status_name(gpu->tmr_result));
                    }
                    if(gart_start && (r!=0 || ((psp_load || tmr_setup) && !gpu->tmr.reserved) ||
                       (psp_start && (!gpu->psp_queue.ready || gpu->psp_hw.state!=AMD_HW_READY ||
                                      !gpu->psp_hw.ring_empty)))) {
                        gpu->gart_activation=AMD_HW_SKIPPED;
                        printk(KERN_INFO "amdgpu: GART skipped: SDMA=%d PSP queue=%d mailbox=%s empty=%d TMR=%d\n",
                               r,gpu->psp_queue.ready,amd_hw_status_name(gpu->psp_hw.state),
                               gpu->psp_hw.ring_empty,gpu->tmr.reserved);
                    }
                    if(gart_start && r == 0 && !gpu->hw_unsafe && (!(psp_load || tmr_setup) || gpu->tmr.reserved) && (!psp_start ||
                       (gpu->psp_queue.ready && gpu->psp_hw.state == AMD_HW_READY &&
                        gpu->psp_hw.ring_empty))) {
                        gpu->gart_native=psp_start || gpu->dma_domain==AMD_DMA_TRANSLATED;
                        gpu->gart_activation = gart_check ? amd_gart_check(gpu) : amd_gart_activate(gpu);
                        printk(KERN_INFO "amdgpu: VMID0 GART activation: %s (no DMA submission)\n",
                               amd_hw_status_name(gpu->gart_activation));
                        printk(KERN_INFO "amdgpu: GART blocker=%s hub=%u (2=global), active=%d restore=%s\n",
                               amd_gart_blocker_name(gpu->gart_blocker),gpu->gart_blocker_hub,
                               gpu->gart_active,amd_hw_status_name(gpu->gart_check_restore));
                        if(psp_start && gpu->gart_active) {
                            gpu->psp_hw.ring_result = amd_psp_ring_start(gpu);
                            printk(KERN_INFO "amdgpu: PSP GPCOM ring initialization: %s (no command submitted)\n",
                                   amd_hw_status_name(gpu->psp_hw.ring_result));
                            if(gpu->psp_hw.ring_result != AMD_HW_READY) {
                                uint32_t cmd=0xffffffffU, rp=0xffffffffU, wp=0xffffffffU;
                                uint32_t lo=0xffffffffU, hi=0xffffffffU, size=0xffffffffU;
                                (void)amd_soc15_read(gpu, AMD_PSP_MP0_SEG, AMD_PSP_MSG_CMD, &cmd);
                                (void)amd_soc15_read(gpu, AMD_PSP_MP0_SEG, AMD_PSP_MSG_RPTR, &rp);
                                (void)amd_soc15_read(gpu, AMD_PSP_MP0_SEG, AMD_PSP_MSG_WPTR, &wp);
                                (void)amd_soc15_read(gpu, AMD_PSP_MP0_SEG, AMD_PSP_MSG_BASE_LO, &lo);
                                (void)amd_soc15_read(gpu, AMD_PSP_MP0_SEG, AMD_PSP_MSG_BASE_HI, &hi);
                                (void)amd_soc15_read(gpu, AMD_PSP_MP0_SEG, AMD_PSP_MSG_SIZE, &size);
                                printk(KERN_INFO "amdgpu: PSP ring failure CMD=%08x RPTR=%08x WPTR=%08x base=%08x:%08x size=%08x unsafe=%d\n",
                                       cmd, rp, wp, hi, lo, size, gpu->hw_unsafe);
                            }
                            if(gpu->psp_hw.ring_result == AMD_HW_READY && (psp_query || psp_load || tmr_setup)) {
                                if(psp_query)gpu->psp_command_result=amd_psp_query(gpu);
                                if(psp_load || tmr_setup) {
                                    gpu->tmr_result=amd_tmr_setup(gpu);
                                    printk(KERN_INFO "amdgpu: PSP SETUP_TMR: %s, status=0x%x\n",
                                           amd_hw_status_name(gpu->tmr_result),gpu->psp_queue.last_status);
                                    if(psp_load && gpu->tmr_result==AMD_HW_READY)
                                        gpu->sdma_load_result=amd_psp_load_sdma(gpu);
                                    if(gfx_load && gpu->tmr_result==AMD_HW_READY) {
                                        gpu->gfx_load_result=amd_gfx_firmware_load(gpu);
                                        printk(KERN_INFO "amdgpu: GFX9 firmware upload: %s (%u/%u)\n",
                                            amd_hw_status_name(gpu->gfx_load_result),
                                            gpu->gfx_firmware.loaded,gpu->gfx_firmware.count);
                                    }
                                    if(compute && !awake_failed && gpu->gfx_load_result==AMD_HW_READY && gpu->mec_queue.ready) {
                                        gpu->compute_result=amd_compute_boot(gpu);
                                        printk(KERN_INFO "amdgpu: MEC dispatch: %s, completed=%lu\n",
                                            amd_hw_status_name(gpu->compute_result),gpu->mec_queue.completed);
                                    }
                                    if(sdma_run && gpu->sdma_load_result==AMD_HW_READY &&
                                       (!maximum || gpu->sdma_test.prepared)) {
                                        gpu->sdma_run_result=amd_sdma_run_test(gpu);
                                        if(maximum) printk(KERN_INFO "amdgpu: SDMA execution: %s\n",
                                            amd_hw_status_name(gpu->sdma_run_result));
                                    }
                                    if(triangle && !awake_failed && gpu->gfx_load_result==AMD_HW_READY &&
                                       gpu->graphics.ready && !gpu->hw_unsafe) {
                                        gpu->graphics_result=amd_graphics_boot(gpu);
                                        printk(KERN_INFO "amdgpu: graphics triangle: %s stage=%u red=%u unexpected=%u verified=%d\n",
                                            amd_hw_status_name(gpu->graphics_result),gpu->graphics.stage,
                                            gpu->graphics.red_pixels,gpu->graphics.unexpected_pixels,gpu->graphics.verified);
                                        if(gpu->graphics.blocker)
                                            printk(KERN_INFO "amdgpu: graphics CP blocker=%u reg=0x%x value=0x%x\n",
                                                gpu->graphics.blocker,gpu->graphics.blocker_reg,gpu->graphics.blocker_value);
                                    }
                                    if(tmr_cycle && gpu->tmr_result==AMD_HW_READY){
                                        gpu->psp_shutdown_result=amd_psp_shutdown(gpu);
                                        printk(KERN_INFO "amdgpu: TMR/PSP shutdown: %s\n",amd_hw_status_name(gpu->psp_shutdown_result));
                                    }
                                }
                            }
                        }
                    }
                }
                if(triangle && gpu->graphics_result==AMD_HW_UNCHECKED){
                    gpu->graphics_result=AMD_HW_SKIPPED;
                    printk(KERN_INFO "amdgpu: triangle blocked: awake=%d PSP=%s TMR=%s GFX FW=%s ring=%d unsafe=%d\n",
                        !awake_failed,amd_hw_status_name(gpu->psp_hw.ring_result),amd_hw_status_name(gpu->tmr_result),
                        amd_hw_status_name(gpu->gfx_load_result),gpu->graphics.ready,gpu->hw_unsafe);
                }
                if(transfer){
                    enum amd_hw_status q=awake_failed?AMD_HW_UNAVAILABLE:amd_sdma_queue_start(gpu);
                    printk(KERN_INFO "amdgpu: copy queue: %s\n",amd_hw_status_name(q));
                    if(q==AMD_HW_READY && daily)(void)amd_screen_publish(gpu);
                    if(q==AMD_HW_READY && amd_transfer_publish(gpu,transfer_ordinal)==0)transfer_ordinal++;
                    else if(gpu->dma_domain!=AMD_DMA_TRANSLATED)
                        printk(KERN_INFO "amdgpu: no Vulkan transfers: programs get the GPU only behind the IOMMU\n");
                    else printk(KERN_WARNING "amdgpu: Vulkan transfer unavailable (requires verified SDMA)\n");
                }
                /* GART activation and SDMA preparation require IH inactive.
                 * Arm it only after the synchronous engine tests have returned,
                 * with the owned TMR live and no uncertain PSP transaction. */
                if(maximum && !transfer && !gpu->hw_unsafe && gpu->gart_active &&
                   gpu->tmr.active && !gpu->psp_queue.inflight) {
                    int r = amd_ih_start(gpu);
                    printk(KERN_INFO "amdgpu: maximum IH/MSI activation: %d\n", r);
                }
                continue;
            }
        }
        amd_firmware_check(gpu);
        if(mode != AMD_HW_SNAPSHOT)
            amd_hardware_inspect(gpu, mode);
    }
    if(guarded)amd_guard_end();
}

/* The machine goes down: the GPU must not write to memory any more */
void amd_gpu_shutdown(void) {
    for(unsigned i = 0; i < gpu_count; i++) {
        amd_gpu_t *gpu = gpus[i];
        if(!gpu->gart_active)
            continue;
        enum amd_hw_status s = gpu->sdma_queue.active ? amd_sdma_queue_stop(gpu) : AMD_HW_READY;
        if(pci_disable_busmaster(gpu->dev) < 0 || s != AMD_HW_READY)
            printk(KERN_WARNING "amdgpu: the GPU was not stopped cleanly (%s)\n", amd_hw_status_name(s));
    }
}
