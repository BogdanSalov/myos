#include "amd_internal.h"
#include <drivers/mmio.h>

int amd_reg_read(const amd_gpu_t *gpu, uint32_t offset, uint32_t *out) {
    if(!gpu || !gpu->dev)
        return -1;
    uint64_t size = gpu->dev->bar[AMD_REG_BAR].size;
    if(!gpu->regs || !out || (offset & 3U) || offset > size ||
       size - offset < sizeof(uint32_t))
        return -1;
    *out = mmio_read32(gpu->regs, offset);
    return 0;
}

/* SOC15 register bases and indices are DWORDs; check conversion overflow. */
int amd_soc15_read(const amd_gpu_t *gpu, uint32_t base, uint32_t reg, uint32_t *out) {
    if(base > 0x3fffffffU || reg > 0x3fffffffU - base)
        return -1;
    return amd_reg_read(gpu, (base + reg) * 4U, out);
}

/* Only the explicitly enabled hardware diagnostic uses this bounded accessor. */
int amd_soc15_write(const amd_gpu_t *gpu, uint32_t base, uint32_t reg, uint32_t value) {
    if(base > 0x3fffffffU || reg > 0x3fffffffU - base)
        return -1;
    uint32_t offset = (base + reg) * 4U;
    if(!gpu || !gpu->dev || gpu->hw_unsafe)
        return -1;
    uint64_t size = gpu->dev->bar[AMD_REG_BAR].size;
    if(!gpu->regs || offset > size || size - offset < sizeof(uint32_t))
        return -1;
    mmio_write32(gpu->regs, offset, value);
    return 0;
}
