#include "amd_internal.h"

/* PSP v10 C2PMSG_64: response flag bit 31, status bits 15:0.
 * Read only. Ready response does not grant ownership of the PSP ring. */
void amd_psp_hw_inspect(amd_gpu_t *gpu) {
    amd_psp_hw_t *s = &gpu->psp_hw;
    s->state = AMD_HW_UNAVAILABLE;
    if(amd_soc15_read(gpu, 0x16000, 0x80, &s->mailbox) < 0 ||
       s->mailbox == 0xffffffffU)
        return;
    s->state = (s->mailbox & 0x8000ffffU) == 0x80000000U ?
               AMD_HW_READY : AMD_HW_BUSY;
}
