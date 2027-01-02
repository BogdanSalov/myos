#ifndef AMD_INTERNAL_H
#define AMD_INTERNAL_H
#include <drivers/pci.h>
#include <types.h>
#include "amd_memory.h"
#include "amd_hw.h"
#include "amd_psp_queue.h"
#include "nbio/nbio.h"
#include "irq/ih_regs.h"
#include "sdma/sdma.h"
#include "hdp/hdp.h"
#include "smu/smu.h"
#include "gfx/gfx9.h"
#include "memory/context.h"
#include "gfx/mec.h"
#include <boot_info.h>
#include "tmr/ownership.h"
#include <shared/gpu_transfer.h>

#define AMD_VENDOR 0x1002
#define AMD_DEVICE_LUCIENNE 0x164cU
#define AMD_DISPLAY_CLASS 0x03
#define AMD_VRAM_BAR 0
#define AMD_REG_BAR 5
#define AMD_MAX_VRAM_MIB 65536U

enum amd_dma_domain { AMD_DMA_UNCHECKED, AMD_DMA_IDENTITY, AMD_DMA_TRANSLATED, AMD_DMA_UNKNOWN };

enum amd_lifecycle { AMD_LIFE_NEW, AMD_LIFE_DISCOVERED, AMD_LIFE_PREPARING,
    AMD_LIFE_PREPARED, AMD_LIFE_FAILED, AMD_LIFE_QUARANTINED };

enum amd_ip { AMD_IP_NBIO, AMD_IP_GMC, AMD_IP_BIOS, AMD_IP_PSP,
              AMD_IP_IH, AMD_IP_SDMA, AMD_IP_GFX, AMD_IP_DISPLAY,
              AMD_IP_SMU, AMD_IP_VCN, AMD_IP_COUNT };
enum amd_ip_state { AMD_IP_PLANNED, AMD_IP_DISCOVERED, AMD_IP_FAILED };
enum amd_bios_state { AMD_BIOS_ABSENT, AMD_BIOS_INVALID, AMD_BIOS_VALID };
enum amd_fw_state { AMD_FW_NOT_CHECKED, AMD_FW_MISSING, AMD_FW_INVALID,
                    AMD_FW_IO_ERROR, AMD_FW_VALID };

typedef struct {
    uint16_t device;
    const char *family;
    const char *gfx;
    uint32_t memsize_reg;
    int integrated;
    const char *ip_versions[AMD_IP_COUNT];
    const char *sdma_firmware;
} amd_asic_t;

typedef struct {
    const uint8_t *image; /* ACPI-owned, lifetime of kernel */
    uint32_t size;
    uint16_t rom, commands, data;
    uint8_t format, content;
} amd_atom_t;

typedef struct {
    uint32_t version, payload_size, payload_offset;
    uint16_t header_major, header_minor, ip_major, ip_minor;
    uint32_t feature_version, change_version, jt_offset, jt_size;
} amd_fw_info_t;

/* PSP firmware components are backed by immutable GART mappings. Each
 * component owns its BO until shutdown, including separately aligned JT. */
#define AMD_GFX_FW_COMPONENTS 12U
typedef struct {
    amd_bo_t bo;
    uint64_t gpu_va, tmr_va;
    uint32_t type, bytes, version;
    int loaded;
} amd_gfx_fw_component_t;
typedef struct {
    amd_gfx_fw_component_t item[AMD_GFX_FW_COMPONENTS];
    unsigned count, loaded, pending; /* pending is index+1, zero means SDMA */
    enum amd_fw_state state;
    int ready, attempted;
} amd_gfx_firmware_t;

typedef struct {
    pci_dev_t *dev;
    const amd_asic_t *asic;
    volatile void *regs;
    uint64_t vram_size;
    uint64_t visible_vram_size;
    uint64_t doorbell_base, doorbell_size;
    enum amd_ip_state ip[AMD_IP_COUNT];
    enum amd_bios_state bios_state;
    amd_atom_t atom;
    enum amd_fw_state sdma_fw_state;
    amd_fw_info_t sdma_fw;
    amd_gmc_layout_t gmc;
    amd_vram_t vram;
    amd_gart_t gart;
    amd_gart_plan_t gart_plan;
    amd_gart_hub_t gart_hubs[AMD_HUB_COUNT];
    enum amd_hw_status gart_activation, gart_check_restore;
    enum amd_gart_blocker gart_blocker;
    unsigned gart_blocker_hub; /* 0..1, or AMD_HUB_COUNT for global */
    int gart_active, gart_native, gart_bme_owned;
    enum amd_dma_domain dma_domain;
    unsigned iommu_units;
    amd_gpuvm_binding_t client_vm;
    amd_vm_t vm;
    amd_ih_t ih;
    amd_psp_staging_t psp;
    amd_psp_queue_t psp_queue;
    amd_tmr_t tmr;
    amd_psp_response_t psp_response;
    enum amd_hw_status psp_command_result, tmr_result, sdma_load_result, psp_shutdown_result;
    int sdma_fw_loaded;
    uint64_t sdma_fw_tmr_va;
    enum amd_hw_status sdma_run_result;
    int tmr_owner_verified; /* local reservation or explicit handoff, not PSP acceptance */
    enum amd_tmr_owner_status tmr_owner_status;
    amd_hub_state_t hubs[AMD_HUB_COUNT];
    amd_ih_hw_t ih_hw;
    amd_psp_hw_t psp_hw;
    amd_nbio_t nbio;
    amd_hdp_t hdp;
    amd_smu_t smu;
    amd_sdma_hw_t sdma_hw;
    amd_sdma_test_t sdma_test;
    amd_sdma_queue_t sdma_queue;
    struct { amd_bo_t back; uint64_t back_va, scanout; uint32_t last; int ready; } screen;
    amd_bo_t transfer_pool;
    uint32_t transfer_sizes[MX_GPU_BO_COUNT];
    int transfer_ready;
    void *transfer_owner;
    amd_gfx_hw_t gfx_hw;
    amd_gfx_test_t gfx_test;
    amd_graphics_boot_t graphics;
    amd_gpu_context_t graphics_context;
    enum amd_hw_status graphics_result;
    amd_gfx_firmware_t gfx_firmware;
    enum amd_hw_status gfx_load_result;
    amd_mec_queue_t mec_queue;
    struct {amd_bo_t csb;uint64_t va;uint32_t dwords;int ready,attempted,owned;
        enum amd_hw_status result;} rlc;
    amd_gpu_context_t compute_context;
    enum amd_hw_status compute_result;
    enum amd_lifecycle lifecycle;
    int hw_unsafe; /* failed restoration: retain resources, no further tests */
    int prepare_state; /* 0 disabled, 1 offline prepared, -1 failed */
} amd_gpu_t;

extern const pci_id_t amd_ids[];
const amd_asic_t *amd_find_asic(const pci_dev_t *dev);
int amd_memory_bar(const pci_bar_t *bar, uint64_t minimum);
int amd_pci_accessible(pci_dev_t *dev);
int amd_contains_boot_fb(const pci_bar_t *bar);
int amd_reg_read(const amd_gpu_t *gpu, uint32_t offset, uint32_t *out);
int amd_soc15_read(const amd_gpu_t *gpu, uint32_t base, uint32_t reg, uint32_t *out);
int amd_soc15_write(const amd_gpu_t *gpu, uint32_t base, uint32_t reg, uint32_t value);
int amd_memory_discover(amd_gpu_t *gpu);
enum amd_dma_domain amd_dma_domain_probe(amd_gpu_t *gpu);
const char *amd_dma_domain_name(enum amd_dma_domain domain);
int amd_nbio_discover(amd_gpu_t *gpu);
void amd_hdp_discover(amd_gpu_t *gpu);
int amd_hdp_flush(amd_gpu_t *gpu);
int amd_hdp_invalidate(amd_gpu_t *gpu);
void amd_smu_discover(amd_gpu_t *gpu);
enum amd_hw_status amd_smu_query_versions(amd_gpu_t *gpu);
enum amd_hw_status amd_smu_query_clocks(amd_gpu_t *gpu);
enum amd_hw_status amd_smu_set_gfxoff(amd_gpu_t *gpu,int allow);
int amd_lifecycle_move(amd_gpu_t *gpu, enum amd_lifecycle next);
void amd_quarantine(amd_gpu_t *gpu);
const char *amd_lifecycle_name(enum amd_lifecycle state);
enum amd_hw_status amd_hub_context_test(amd_gpu_t *gpu, const amd_hub_regs_t *hub);
void amd_hardware_inspect(amd_gpu_t *gpu, enum amd_hw_mode mode);
void amd_hub_snapshot(amd_gpu_t *gpu, const amd_hub_regs_t *hub, amd_hub_state_t *state);
enum amd_hw_status amd_hub_test(amd_gpu_t *gpu, const amd_hub_regs_t *hub,
                                const amd_hub_state_t *state);
enum amd_hw_status amd_tlb_invalidate_test(amd_gpu_t *gpu, const amd_hub_regs_t *hub);
/* VMID0 invalidation is restricted to the boot-owned GART transaction. */
enum amd_hw_status amd_tlb_invalidate_owned(amd_gpu_t *gpu, const amd_hub_regs_t *hub);
enum amd_hw_status amd_tlb_invalidate_client(amd_gpu_t *gpu,const amd_hub_regs_t *hub);
enum amd_hw_status amd_context_bind(amd_gpu_t *gpu,amd_gpu_context_t *ctx);
enum amd_hw_status amd_context_unbind(amd_gpu_t *gpu);
/* Quiescent VM update: begin detaches and invalidates, end rebinds. */
enum amd_hw_status amd_context_update_begin(amd_gpu_t *gpu,amd_gpu_context_t *ctx);
enum amd_hw_status amd_context_update_end(amd_gpu_t *gpu,amd_gpu_context_t *ctx);
enum amd_hw_status amd_gart_activate(amd_gpu_t *gpu);
enum amd_hw_status amd_gart_deactivate(amd_gpu_t *gpu);
enum amd_hw_status amd_gart_check(amd_gpu_t *gpu);
void amd_ih_hw_inspect(amd_gpu_t *gpu);
int amd_ih_start(amd_gpu_t *gpu);
void amd_ih_handle(amd_gpu_t *gpu);
int amd_ih_msi_attach(amd_gpu_t *gpu);
void amd_hub_apertures(amd_gpu_t *gpu, const amd_hub_regs_t *hub, amd_hub_state_t *state);
enum amd_hw_status amd_hub_root_test(amd_gpu_t *gpu, const amd_hub_regs_t *hub);
int amd_gart_plan_avoids_apertures(const amd_gart_plan_t *plan,
                                  const amd_hub_state_t *state);
void amd_psp_hw_inspect(amd_gpu_t *gpu);
enum amd_hw_status amd_psp_ring_start(amd_gpu_t *gpu);
enum amd_hw_status amd_psp_ring_stop(amd_gpu_t *gpu);
enum amd_hw_status amd_psp_shutdown(amd_gpu_t *gpu);
enum amd_hw_status amd_tmr_destroy(amd_gpu_t *gpu);
enum amd_hw_status amd_psp_submit(amd_gpu_t *gpu,uint32_t command);
enum amd_hw_status amd_psp_query(amd_gpu_t *gpu);
int amd_tmr_claim(amd_gpu_t *gpu,const boot_info_t *boot);
int amd_tmr_claim_native(amd_gpu_t *gpu,const boot_info_t *boot);
int amd_tmr_reserve(amd_gpu_t *gpu);
void amd_tmr_release(amd_gpu_t *gpu);
enum amd_hw_status amd_tmr_setup(amd_gpu_t *gpu);
enum amd_hw_status amd_psp_load_sdma(amd_gpu_t *gpu);
int amd_ip_discover(amd_gpu_t *gpu);
void amd_ip_inspect(const amd_gpu_t *gpu, struct props *p);
int amd_atom_parse(const uint8_t *image, uint32_t size, amd_atom_t *out);
int amd_atom_data_table(const amd_atom_t *atom, unsigned index,
                        const uint8_t **table, uint16_t *size);
int amd_vfct_find(const uint8_t *data, uint32_t size, const pci_dev_t *dev,
                  amd_atom_t *out);
void amd_bios_discover(amd_gpu_t *gpu);
int amd_atom_vram_usage(const amd_atom_t *atom,amd_vram_t *v);
int amd_atom_fw_top(const amd_atom_t *atom,uint64_t *bytes);
int amd_vram_platform_exclusions(amd_vram_t *v,uint64_t top);
void amd_vram_discover(amd_gpu_t *gpu);
int amd_fw_parse(const uint8_t *data, uint32_t size, amd_fw_info_t *out);
int amd_sdma_fw_parse(const uint8_t *data, uint32_t size, amd_fw_info_t *out);
void amd_firmware_check(amd_gpu_t *gpu);
int amd_gfx_firmware_stage(amd_gpu_t *gpu);
void amd_gfx_firmware_release(amd_gpu_t *gpu);
enum amd_hw_status amd_gfx_firmware_load(amd_gpu_t *gpu);
enum amd_fw_state amd_firmware_read(const char *path, uint8_t **out,
                                    uint32_t *size, amd_fw_info_t *info);
void amd_gmc_v9_discover(amd_gpu_t *gpu);
int amd_bo_alloc(amd_gpu_t *gpu,amd_bo_t *bo,uint64_t bytes,uint64_t alignment,int writable);
int amd_bo_release(amd_gpu_t *gpu,amd_bo_t *bo);
int amd_bo_gpu_address(const amd_gpu_t *gpu,const amd_bo_t *bo,uint64_t offset,uint64_t bytes,uint64_t *va);
int amd_prepare_resources(amd_gpu_t *gpu);
void amd_release_resources(amd_gpu_t *gpu);
int amd_psp_stage_sdma(amd_gpu_t *gpu);
void amd_psp_fini(amd_psp_staging_t *psp);
int amd_psp_queue_prepare(amd_gpu_t *gpu);
void amd_psp_queue_release(amd_gpu_t *gpu);
void amd_inspect_gpu(const amd_gpu_t *gpu, struct props *p);
void amd_sdma_inspect(amd_gpu_t *gpu);
void amd_gfx_inspect(amd_gpu_t *gpu);
int amd_gfx_prepare(amd_gpu_t *gpu);
int amd_rlc_prepare(amd_gpu_t *gpu);
void amd_rlc_release(amd_gpu_t *gpu);
enum amd_hw_status amd_rlc_start(amd_gpu_t *gpu);
void amd_mec_mqd_init(amd_mec_queue_t *queue);
int amd_mec_prepare(amd_gpu_t *gpu);
int amd_mec_configure(amd_gpu_t *gpu,unsigned pipe,unsigned queue,int doorbell);
void amd_mec_release(amd_gpu_t *gpu);
enum amd_hw_status amd_mec_start(amd_gpu_t *gpu);
enum amd_hw_status amd_mec_stop(amd_gpu_t *gpu);
enum amd_hw_status amd_mec_dispatch(amd_gpu_t *gpu,amd_gpu_context_t *ctx,
                    uint32_t ib_handle,uint32_t fence_handle,const amd_compute_dispatch_t *dispatch);
enum amd_hw_status amd_compute_boot(amd_gpu_t *gpu);
int amd_graphics_prepare(amd_gpu_t *gpu);
void amd_graphics_release(amd_gpu_t *gpu);
enum amd_hw_status amd_graphics_boot(amd_gpu_t *gpu);
enum amd_hw_status amd_graphics_start(amd_gpu_t *gpu);
enum amd_hw_status amd_graphics_submit(amd_gpu_t *gpu,const uint32_t *words,
                                     unsigned count,volatile uint64_t *fence,uint64_t sequence);
enum amd_hw_status amd_graphics_stop(amd_gpu_t *gpu);
void amd_gfx_release(amd_gpu_t *gpu);
enum amd_hw_status amd_sdma_run_test(amd_gpu_t *gpu);
/* The runtime copy queue (sdma/queue.c), safe to call from any thread */
int amd_sdma_queue_prepare(amd_gpu_t *gpu);
void amd_sdma_queue_release(amd_gpu_t *gpu);
enum amd_hw_status amd_sdma_queue_start(amd_gpu_t *gpu);
enum amd_hw_status amd_sdma_queue_copy(amd_gpu_t *gpu,uint64_t src,uint64_t dst,uint64_t bytes,uint32_t *sequence);
enum amd_hw_status amd_sdma_queue_wait(amd_gpu_t *gpu,uint32_t sequence);
enum amd_hw_status amd_sdma_queue_stop(amd_gpu_t *gpu);
int amd_screen_prepare(amd_gpu_t *gpu);
void amd_screen_release(amd_gpu_t *gpu);
int amd_screen_publish(amd_gpu_t *gpu);
int amd_guard_begin(int force);
void amd_guard_end(void);
enum amd_hw_status amd_sdma_copy_bo(amd_gpu_t *gpu,const amd_bo_t *src,uint64_t src_offset,
                    const amd_bo_t *dst,uint64_t dst_offset,uint64_t bytes);
int amd_sdma_prepare(amd_gpu_t *gpu);
int amd_transfer_prepare(amd_gpu_t *gpu);
void amd_transfer_release(amd_gpu_t *gpu);
int amd_transfer_publish(amd_gpu_t *gpu,unsigned ordinal);
void amd_sdma_release(amd_gpu_t *gpu);

/* Little-endian wire values: no alignment assumptions. Call only after bounds checks. */
static inline uint16_t amd_le16(const uint8_t *p) {
    return (uint16_t) (p[0] | ((uint16_t) p[1] << 8));
}
static inline uint32_t amd_le32(const uint8_t *p) {
    return (uint32_t) amd_le16(p) | ((uint32_t) amd_le16(p + 2) << 16);
}
static inline int amd_range(uint32_t size, uint32_t off, uint32_t len) {
    return off <= size && len <= size - off;
}
#endif
