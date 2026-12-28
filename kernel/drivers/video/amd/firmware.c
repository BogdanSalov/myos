#include "amd_internal.h"
#include <fs/vfs.h>
#include <mm/kheap.h>
#include <kmsg.h>

#define AMD_FW_MAX (8U * 1024U * 1024U)

/* After the boot filesystem is mounted. Never send this buffer to hardware.
 * Only metadata survives; a later authenticated upload will reopen the file. */
void amd_firmware_check(amd_gpu_t *gpu) {
    const char *path = gpu->asic->sdma_firmware;
    if(!path)
        return;
    int err = 0;
    vfile_t *f = vfs_open(path, "r", &err);
    if(!f) {
        gpu->sdma_fw_state = err == -ENOENT ? AMD_FW_MISSING : AMD_FW_IO_ERROR;
        goto report;
    }
    uint64_t size = f->vn->size;
    if(f->vn->type != FS_FILE || size < 32 || size > AMD_FW_MAX) {
        gpu->sdma_fw_state = AMD_FW_INVALID;
        vfs_close(f);
        goto report;
    }
    uint8_t *buf = kmalloc((size_t) size);
    if(!buf) {
        gpu->sdma_fw_state = AMD_FW_IO_ERROR;
        vfs_close(f);
        goto report;
    }
    uint64_t done = 0;
    while(done < size) {
        int64_t n = vfs_read(f, buf + done, size - done);
        if(n <= 0 || (uint64_t) n > size - done)
            break;
        done += (uint64_t) n;
    }
    vfs_close(f);
    gpu->sdma_fw_state = done != size ? AMD_FW_IO_ERROR :
        amd_fw_parse(buf, (uint32_t) size, &gpu->sdma_fw) < 0 ?
        AMD_FW_INVALID : AMD_FW_VALID;
    kfree(buf);
report:
    printk(KERN_INFO "amdgpu: %s SDMA firmware check: %s (%d)\n",
           gpu->asic->family, path, (int) gpu->sdma_fw_state);
}
