#ifndef AMD_HW_INTERNAL_H
#define AMD_HW_INTERNAL_H
#include <types.h>

#define AMD_TEST_VMID 15U
#define AMD_VM_CONTEXT_ENABLE 1U
#define AMD_TLB_INVALIDATE_ALL 0x007c0000U
#define AMD_HUB_COUNT 2

enum amd_hw_mode { AMD_HW_SNAPSHOT, AMD_HW_TEST_TLB, AMD_HW_TEST_ROOT, AMD_HW_TEST_CONTEXT };

enum amd_hw_status { AMD_HW_UNCHECKED, AMD_HW_READY, AMD_HW_BUSY,
                     AMD_HW_UNAVAILABLE, AMD_HW_TIMEOUT, AMD_HW_RESTORE_FAILED, AMD_HW_SKIPPED, AMD_HW_REJECTED, AMD_HW_VERIFY_FAILED };

typedef struct {
    const char *name;
    uint32_t base, context0, pt_base0, pt_start0, pt_end0;
    uint32_t sem17, req17, ack17, range17;
    uint32_t agp_top, agp_bot, sys_low, sys_high, l1, l2;
    int semaphore;
} amd_hub_regs_t;

typedef struct {
    uint32_t control[16];
    uint32_t base_lo, base_hi, start_lo, start_hi, end_lo, end_hi;
    uint32_t enabled_mask;
    enum amd_hw_status state, test, root_test, context_test;
    uint32_t agp_top, agp_bot, sys_low, sys_high, l1, l2;
    int apertures_valid;
} amd_hub_state_t;

enum amd_gart_blocker {
    AMD_GART_BLOCK_NONE, AMD_GART_BLOCK_RESOURCES, AMD_GART_BLOCK_PCI,
    AMD_GART_BLOCK_IH, AMD_GART_BLOCK_SDMA, AMD_GART_BLOCK_CONTEXT,
    AMD_GART_BLOCK_CACHE, AMD_GART_BLOCK_APERTURE, AMD_GART_BLOCK_SNAPSHOT,
    AMD_GART_BLOCK_PROGRAM, AMD_GART_BLOCK_TLB, AMD_GART_BLOCK_RESTORE
};
const char *amd_gart_blocker_name(enum amd_gart_blocker b);
typedef struct {
    uint32_t saved[7], extra[6];
    unsigned touched, extra_mask;
    int enabled;
} amd_gart_hub_t;

typedef struct {
    uint32_t control, rptr, wptr;
    unsigned irq_count;
    enum amd_hw_status state;
    uint8_t vector;
    uint32_t running, fault, interrupts, vectors, last_source;
    uint32_t programmed_control, stop_confirmed, handling;
    uint64_t vm_fault_address;
    uint32_t vm_fault_count, vm_fault_info, vm_fault_pasid;
    void *dummy_cpu;
    uint64_t dummy_dma;
    int start_attempted;
} amd_ih_hw_t;

/* Stable diagnostic bit positions; distinguish an inaccessible register
 * from a readable register returning all ones. */
enum amd_psp_reg_slot {
    AMD_PSP_REG_BOOT, AMD_PSP_REG_CMD, AMD_PSP_REG_WPTR, AMD_PSP_REG_RPTR,
    AMD_PSP_REG_BASE_LO, AMD_PSP_REG_BASE_HI, AMD_PSP_REG_SIZE, AMD_PSP_REG_SOL,
    AMD_PSP_REG_COUNT
};
#define AMD_PSP_REG_BIT(x) (1U << (x))
#define AMD_PSP_REQUIRED_MASK (((1U << AMD_PSP_REG_COUNT)-1U) & ~(AMD_PSP_REG_BIT(AMD_PSP_REG_BOOT)|AMD_PSP_REG_BIT(AMD_PSP_REG_RPTR)))
typedef struct {
    uint32_t mailbox, bootloader, sign_of_life, wptr, rptr, ring_lo, ring_hi, ring_size;
    uint32_t read_mask, invalid_mask;
    int stable;
    enum amd_hw_status state;
    int snapshot_valid, ring_empty;
    int ring_attempted, ring_active;
    enum amd_hw_status ring_result;
} amd_psp_hw_t;

extern const amd_hub_regs_t amd_gfxhub_v1;
extern const amd_hub_regs_t amd_mmhub_v1;
extern const amd_hub_regs_t *const amd_hubs[AMD_HUB_COUNT];
const char *amd_hw_status_name(enum amd_hw_status state);
int amd_tlb_request(unsigned vmid, uint32_t *out);
#endif
