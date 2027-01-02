#include "amd_internal.h"
#include <proc/props.h>

void amd_inspect_gpu(const amd_gpu_t *gpu, struct props *p) {
    prop_text(p, "family", "%s", gpu->asic->family);
    prop_text(p, "architecture", "%s", gpu->asic->gfx);
    prop_flag(p, "integrated", gpu->asic->integrated);
    prop_text(p, "memory_model", "%s", gpu->asic->integrated ? "UMA" : "discrete");
    prop_hex(p, "memsize_register", gpu->asic->memsize_reg);
    prop_text(p, "stage", "%s", amd_lifecycle_name(gpu->lifecycle));
    prop_flag(p, "nbio_valid", gpu->nbio.valid);
    if(gpu->nbio.valid) {
        prop_number(p, "nbio_revision", gpu->nbio.revision);
        prop_flag(p, "nbio_fb_read", gpu->nbio.fb_read);
        prop_flag(p, "nbio_fb_write", gpu->nbio.fb_write);
        prop_flag(p, "nbio_doorbell_enabled", gpu->nbio.doorbell_enabled);
        prop_hex(p, "nbio_ih_control", gpu->nbio.ih_control);
        prop_hex(p, "nbio_ih_range", gpu->nbio.ih_range);
    }
    prop_hex(p, "mmio_base", gpu->dev->bar[AMD_REG_BAR].addr);
    prop_number(p, "mmio_bytes", gpu->dev->bar[AMD_REG_BAR].size);
    prop_hex(p, "vram_aperture_base", gpu->dev->bar[AMD_VRAM_BAR].addr);
    prop_number(p, "vram_aperture_bytes", gpu->dev->bar[AMD_VRAM_BAR].size);
    prop_number(p, "vram_bytes", gpu->vram_size);
    if(gpu->asic->integrated)
        prop_number(p, "uma_reported_vram_bytes", gpu->vram_size);
    prop_flag(p, "firmware_framebuffer", amd_contains_boot_fb(&gpu->dev->bar[AMD_VRAM_BAR]));
    prop_flag(p, "acceleration", 0);

    prop_number(p, "visible_vram_bytes", gpu->visible_vram_size);
    prop_hex(p, "doorbell_base", gpu->doorbell_base);
    prop_number(p, "doorbell_bytes", gpu->doorbell_size);
    prop_text(p, "vbios", "%s", gpu->bios_state == AMD_BIOS_VALID ? "VFCT" :
              gpu->bios_state == AMD_BIOS_INVALID ? "invalid" : "absent");
    if(gpu->bios_state == AMD_BIOS_VALID) {
        prop_number(p, "vbios_bytes", gpu->atom.size);
        prop_text(p, "atom_revision", "%u.%u", gpu->atom.format, gpu->atom.content);
        prop_hex(p, "atom_data_table", gpu->atom.data);
    }
    static const char *const fw_states[] = {
        "not checked", "missing", "invalid", "I/O error", "structure valid"
    };
    prop_text(p, "sdma_firmware", "%s", fw_states[gpu->sdma_fw_state]);
    if(gpu->sdma_fw_state == AMD_FW_VALID) {
        prop_number(p, "sdma_ucode_version", gpu->sdma_fw.version);
        prop_number(p, "sdma_ucode_bytes", gpu->sdma_fw.payload_size);
        prop_number(p, "sdma_feature_version", gpu->sdma_fw.feature_version);
        prop_number(p, "sdma_jump_table_words", gpu->sdma_fw.jt_size);
    }
    prop_flag(p, "hdp_snapshot_valid",gpu->hdp.valid);
    if(gpu->hdp.valid) {
        prop_hex(p,"hdp_nonsurface_base",gpu->hdp.base);
        prop_flag(p,"hdp_matches_gmc",gpu->hdp.matches_gmc);
        prop_flag(p,"hdp_flush_invalidates_cache",gpu->hdp.flush_invalidates);
    }
    prop_flag(p,"smu_snapshot_valid",gpu->smu.valid);
    prop_hex(p,"smu_mailbox_response",gpu->smu.response);
    prop_hex(p,"smu_previous_response",gpu->smu.previous_response);
    prop_hex(p,"smu_previous_message",gpu->smu.previous_message);
    prop_number(p,"smu_commands_sent",gpu->smu.sent);
    prop_text(p,"smu_query_result","%s",amd_hw_status_name(gpu->smu.result));
    prop_flag(p,"smu_mailbox_blocked",gpu->smu.blocked);
    prop_flag(p,"smu_forced_awake",gpu->smu.forced_awake);
    if(gpu->smu.clocks_valid){
        prop_number(p,"smu_gfx_mhz",gpu->smu.gfx_mhz);
        prop_number(p,"smu_fabric_mhz",gpu->smu.fabric_mhz);
        prop_number(p,"smu_min_gfx_mhz",gpu->smu.min_gfx_mhz);
        prop_number(p,"smu_max_gfx_mhz",gpu->smu.max_gfx_mhz);
    }
    prop_number(p,"hdp_flushes",gpu->hdp.flushes);
    prop_number(p,"hdp_invalidations",gpu->hdp.invalidations);
    if(gpu->smu.fw_valid)prop_hex(p,"smu_firmware_version",gpu->smu.fw_version);
    if(gpu->smu.if_valid)prop_number(p,"smu_driver_interface_version",gpu->smu.if_version);
    prop_flag(p, "gmc_layout_valid", gpu->gmc.valid);
    if(gpu->gmc.valid) {
        prop_hex(p, "mc_fb_base", gpu->gmc.fb_base);
        prop_number(p, "mc_fb_bytes", gpu->gmc.fb_size);
        prop_hex(p, "mc_fb_offset", gpu->gmc.fb_offset);
    }
    prop_number(p, "vram_reserved_bytes", gpu->vram.firmware_reserved);
    prop_flag(p, "vram_allocator_enabled", gpu->vram.available);
    prop_flag(p, "vram_scanout_known", gpu->vram.scanout_known);
    prop_flag(p, "vram_atom_usage_valid", gpu->vram.atom_usage_valid);
    prop_number(p, "vram_observed_bytes", gpu->vram.observed_bytes);
    prop_flag(p,"vram_platform_exclusions_valid",gpu->vram.platform_exclusions_valid);
    prop_number(p,"vram_firmware_top_bytes",gpu->vram.firmware_top_bytes);
    prop_number(p, "vram_observation_count", gpu->vram.observation_count);
    for(unsigned i=0;i<gpu->vram.observation_count;i++) {
        const amd_vram_observation_t *o=&gpu->vram.observed[i];
        prop_part(p, "vram_range_%u",i);
        prop_text(p, "kind", "%s", o->kind==AMD_VRAM_SCANOUT?"scanout":
                  o->kind==AMD_VRAM_FIRMWARE?"firmware hint":
                  o->kind==AMD_VRAM_STOLEN?"legacy stolen":
                  o->kind==AMD_VRAM_PSP_TOP?"PSP/top firmware":"driver hint");
        prop_hex(p, "offset",o->range.start);
        prop_number(p, "bytes",o->range.size);
    }
    prop_part(p,"%s","");
    prop_text(p, "resource_preparation", "%s", gpu->prepare_state > 0 ?
              "offline ready" : gpu->prepare_state < 0 ? "failed" : "disabled");
    prop_number(p, "gart_aperture_bytes", gpu->gart.aperture);
    prop_number(p, "gart_table_bytes", (uint64_t) gpu->gart.pages * 8);
    prop_number(p, "gart_bound_pages", gpu->gart.bound);
    prop_number(p, "ih_ring_bytes", gpu->ih.bytes);
    prop_number(p, "psp_staged_bytes", gpu->psp.size);
    prop_flag(p, "gart_plan_valid", gpu->gart_plan.valid);
    if(gpu->gart_plan.valid) {
        prop_hex(p, "gart_root_encoded", gpu->gart_plan.root);
        prop_hex(p, "gart_gpu_start", gpu->gart_plan.start);
        prop_hex(p, "gart_gpu_end", gpu->gart_plan.end);
    }
    prop_flag(p, "ih_writeback_prepared", gpu->ih.wptr_cpu != NULL);
    prop_flag(p, "gart_active", gpu->gart_active);
    prop_flag(p, "gart_table_frozen", gpu->gart.frozen);
    prop_text(p, "gart_activation", "%s", amd_hw_status_name(gpu->gart_activation));
    prop_text(p,"graphics_triangle","%s",amd_hw_status_name(gpu->graphics_result));
    prop_number(p,"graphics_stage",gpu->graphics.stage);
    prop_number(p,"graphics_red_pixels",gpu->graphics.red_pixels);
    prop_number(p,"graphics_unexpected_pixels",gpu->graphics.unexpected_pixels);
    prop_flag(p,"graphics_verified",gpu->graphics.verified);
    prop_number(p,"graphics_cp_blocker",gpu->graphics.blocker);
    prop_hex(p,"graphics_cp_blocker_reg",gpu->graphics.blocker_reg);
    prop_hex(p,"graphics_cp_blocker_value",gpu->graphics.blocker_value);
    prop_text(p,"dma_domain","%s",amd_dma_domain_name(gpu->dma_domain));
    prop_number(p,"iommu_units",gpu->iommu_units);
    prop_text(p, "gart_blocker","%s",amd_gart_blocker_name(gpu->gart_blocker));
    prop_number(p,"gart_blocker_hub",gpu->gart_blocker_hub);
    prop_text(p,"gart_check_restore","%s",amd_hw_status_name(gpu->gart_check_restore));
    prop_flag(p, "ih_active", __atomic_load_n(&gpu->ih_hw.running, __ATOMIC_ACQUIRE));
    prop_number(p, "ih_msi_vector", gpu->ih_hw.vector);
    prop_number(p, "ih_interrupts", __atomic_load_n(&gpu->ih_hw.interrupts, __ATOMIC_RELAXED));
    prop_number(p, "ih_vectors", __atomic_load_n(&gpu->ih_hw.vectors, __ATOMIC_RELAXED));
    prop_hex(p, "ih_last_source", __atomic_load_n(&gpu->ih_hw.last_source, __ATOMIC_RELAXED));
    prop_flag(p, "ih_fault", __atomic_load_n(&gpu->ih_hw.fault, __ATOMIC_ACQUIRE));
    prop_number(p,"gpu_vm_faults",__atomic_load_n(&gpu->ih_hw.vm_fault_count,__ATOMIC_ACQUIRE));
    prop_hex(p,"gpu_vm_fault_address",__atomic_load_n(&gpu->ih_hw.vm_fault_address,__ATOMIC_RELAXED));
    prop_hex(p,"gpu_vm_fault_info",__atomic_load_n(&gpu->ih_hw.vm_fault_info,__ATOMIC_RELAXED));
    prop_number(p,"gpu_vm_fault_pasid",__atomic_load_n(&gpu->ih_hw.vm_fault_pasid,__ATOMIC_RELAXED));
    prop_flag(p, "ih_stop_register_verified", __atomic_load_n(&gpu->ih_hw.stop_confirmed, __ATOMIC_ACQUIRE));
    prop_flag(p, "psp_offline_queue", gpu->psp_queue.ready);
    prop_flag(p, "psp_firmware_mapped", gpu->psp_queue.fw_span!=0);
    prop_flag(p, "psp_command_completed", gpu->psp_queue.completed);
    prop_hex(p, "psp_last_command", gpu->psp_queue.last_command);
    prop_hex(p, "psp_last_status", gpu->psp_queue.last_status);
    prop_text(p, "psp_command_result", "%s", amd_hw_status_name(gpu->psp_command_result));
    prop_flag(p, "tmr_owner_verified", gpu->tmr_owner_verified);
    prop_text(p,"tmr_owner_status","%s",amd_tmr_owner_name(gpu->tmr_owner_status));
    if(gpu->tmr.reserved){
        prop_hex(p,"tmr_offset",gpu->tmr.offset);
        prop_hex(p,"tmr_gpu_va",gpu->tmr.va);
        prop_hex(p,"tmr_physical",gpu->tmr.pa);
        prop_number(p,"tmr_bytes",gpu->tmr.bytes);
    }
    prop_flag(p, "tmr_reserved", gpu->tmr.reserved);
    prop_flag(p, "tmr_active", gpu->tmr.active);
    prop_text(p,"psp_shutdown","%s",amd_hw_status_name(gpu->psp_shutdown_result));
    prop_text(p, "tmr_result", "%s", amd_hw_status_name(gpu->tmr_result));
    prop_text(p, "sdma_load_result", "%s", amd_hw_status_name(gpu->sdma_load_result));
    prop_flag(p, "psp_authenticated", gpu->sdma_fw_loaded);
    prop_flag(p, "psp_ring_active", gpu->psp_hw.ring_active);
    prop_text(p, "psp_ring_result", "%s", amd_hw_status_name(gpu->psp_hw.ring_result));
    prop_flag(p,"gfx_snapshot_valid",gpu->gfx_hw.valid);
    if(gpu->gfx_hw.valid){
        prop_hex(p,"gfx_grbm_status",gpu->gfx_hw.grbm);
        prop_hex(p,"gfx_cp_status",gpu->gfx_hw.cp);
        prop_hex(p,"gfx_me_control",gpu->gfx_hw.me);
        prop_hex(p,"gfx_mec_control",gpu->gfx_hw.mec);
        prop_hex(p,"gfx_rb_control",gpu->gfx_hw.rb_control);
        prop_hex(p,"gfx_rb_rptr",gpu->gfx_hw.rptr);
        prop_hex(p,"gfx_rb_wptr",gpu->gfx_hw.wptr);
    }
    prop_flag(p,"gfx_test_prepared",gpu->gfx_test.prepared);
    prop_number(p,"gpuvm_tables",gpu->gfx_test.vm.tables);
    prop_number(p,"gpuvm_mapped_pages",gpu->gfx_test.vm.mapped);
    prop_number(p,"gfx_pm4_dwords",gpu->gfx_test.pm4.used);
    prop_flag(p,"gfx_submitted",gpu->mec_queue.submitted!=0);
    prop_flag(p,"mec_queue_ready",gpu->mec_queue.ready);
    prop_flag(p,"rlc_csb_ready",gpu->rlc.ready);
    prop_number(p,"rlc_csb_dwords",gpu->rlc.dwords);
    prop_flag(p,"rlc_owned",gpu->rlc.owned);
    prop_text(p,"rlc_start","%s",amd_hw_status_name(gpu->rlc.result));
    prop_number(p,"mec_pipe",gpu->mec_queue.pipe);
    prop_number(p,"mec_hqd",gpu->mec_queue.queue);
    prop_flag(p,"mec_doorbell",gpu->mec_queue.doorbell_requested);
    prop_flag(p,"mec_queue_active",gpu->mec_queue.active);
    prop_number(p,"mec_submitted",gpu->mec_queue.submitted);
    prop_number(p,"mec_completed",gpu->mec_queue.completed);
    prop_number(p,"mec_last_fence",gpu->mec_queue.last_fence);
    prop_text(p,"mec_start","%s",amd_hw_status_name(gpu->mec_queue.start_result));
    prop_text(p,"compute_result","%s",amd_hw_status_name(gpu->compute_result));
    prop_number(p,"gfx_fw_state",gpu->gfx_firmware.state);
    prop_number(p,"gfx_fw_components",gpu->gfx_firmware.count);
    prop_number(p,"gfx_fw_loaded",gpu->gfx_firmware.loaded);
    prop_flag(p,"gfx_fw_ready",gpu->gfx_firmware.ready);
    prop_text(p,"gfx_fw_load_result","%s",amd_hw_status_name(gpu->gfx_load_result));
    prop_flag(p, "sdma_hw_snapshot", gpu->sdma_hw.valid);
    if(gpu->sdma_hw.valid) {
        prop_hex(p, "sdma_status", gpu->sdma_hw.status);
        prop_flag(p, "sdma_idle", gpu->sdma_hw.status & 1U);
        prop_flag(p, "sdma_halted", gpu->sdma_hw.f32 & 1U);
        prop_flag(p, "sdma_posted_ring_enabled", gpu->sdma_hw.rb_control & 1U);
        prop_hex(p, "sdma_rptr", gpu->sdma_hw.rptr);
        prop_hex(p, "sdma_wptr", gpu->sdma_hw.wptr);
    }
    prop_flag(p,"copy_queue",gpu->sdma_queue.active);
    prop_number(p,"copy_jobs",gpu->sdma_queue.jobs);
    prop_number(p,"copy_bytes",gpu->sdma_queue.bytes);
    prop_number(p,"copy_failures",gpu->sdma_queue.failures);
    prop_flag(p,"screen_copies",gpu->screen.ready && gpu->sdma_queue.active);
    prop_flag(p,"vulkan_transfer_ready",gpu->transfer_ready && !gpu->hw_unsafe);
    prop_flag(p, "sdma_test_prepared", gpu->sdma_test.prepared);
    prop_number(p, "sdma_test_command_bytes", gpu->sdma_test.ring.write*4);
    prop_flag(p, "sdma_register_plan_valid", gpu->sdma_test.config.valid);
    if(gpu->sdma_test.config.valid) {
        prop_hex(p, "sdma_planned_rb_control", gpu->sdma_test.config.rb_control);
        prop_hex(p, "sdma_planned_wptr", gpu->sdma_test.config.wptr_lo);
    }
    prop_flag(p, "sdma_submitted", gpu->sdma_test.submitted);
    prop_flag(p, "sdma_test_completed", gpu->sdma_test.completed);
    prop_flag(p, "sdma_test_restored", gpu->sdma_test.restored);
    prop_text(p, "sdma_run_result", "%s", amd_hw_status_name(gpu->sdma_run_result));
    prop_flag(p, "hw_state_unsafe", gpu->hw_unsafe);
    for(unsigned i = 0; i < AMD_HUB_COUNT; i++) {
        const amd_hub_state_t *s = &gpu->hubs[i];
        if(s->state == AMD_HW_UNCHECKED)
            continue;
        prop_part(p, "%s", amd_hubs[i]->name);
        prop_text(p, "snapshot", "%s", amd_hw_status_name(s->state));
        prop_hex(p, "enabled_vmids", s->enabled_mask);
        prop_hex(p, "vmid15_control", s->control[AMD_TEST_VMID]);
        prop_text(p, "tlb_test", "%s", amd_hw_status_name(s->test));
        prop_text(p, "root_test", "%s", amd_hw_status_name(s->root_test));
        prop_text(p, "context_test", "%s", amd_hw_status_name(s->context_test));
        prop_flag(p, "apertures_valid", s->apertures_valid);
        if(s->apertures_valid) {
            prop_hex(p, "agp_top", s->agp_top);
            prop_hex(p, "agp_bot", s->agp_bot);
            prop_hex(p, "system_low", s->sys_low);
            prop_hex(p, "system_high", s->sys_high);
            prop_hex(p, "l1_control", s->l1);
            prop_hex(p, "l2_control", s->l2);
        }
    }
    prop_part(p, "%s", "");
    prop_text(p, "ih_hw", "%s", amd_hw_status_name(gpu->ih_hw.state));
    prop_hex(p, "ih_control", gpu->ih_hw.control);
    prop_number(p, "pci_irq_vectors", gpu->ih_hw.irq_count);
    prop_text(p, "psp_mailbox_state", "%s", amd_hw_status_name(gpu->psp_hw.state));
    prop_hex(p, "psp_mailbox", gpu->psp_hw.mailbox);
    prop_flag(p, "psp_snapshot_valid", gpu->psp_hw.snapshot_valid);
    prop_hex(p, "psp_read_mask",gpu->psp_hw.read_mask);
    prop_hex(p, "psp_all_ones_mask",gpu->psp_hw.invalid_mask);
    prop_flag(p, "psp_snapshot_stable",gpu->psp_hw.stable);
    prop_hex(p, "psp_bootloader",gpu->psp_hw.bootloader);
    prop_hex(p, "psp_sign_of_life",gpu->psp_hw.sign_of_life);
    prop_flag(p, "psp_ring_registers_empty",gpu->psp_hw.ring_empty);
    prop_hex(p, "psp_posted_ring_bytes",gpu->psp_hw.ring_size);
    prop_hex(p, "psp_posted_ring_rptr",gpu->psp_hw.rptr);
    prop_hex(p, "psp_posted_ring_wptr",gpu->psp_hw.wptr);
    prop_hex(p, "psp_posted_ring_base",((uint64_t)gpu->psp_hw.ring_hi<<32)|gpu->psp_hw.ring_lo);
    amd_ip_inspect(gpu, p);
}
