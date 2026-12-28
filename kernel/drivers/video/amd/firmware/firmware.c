#include "amd_internal.h"
#include <fs/vfs.h>
#include <shared/fcntl.h>
#include <mm/kheap.h>
#include <kmsg.h>

#define AMD_FW_MAX (8U * 1024U * 1024U)

/* On success caller owns the buffer; all failure paths close/free it. */
enum amd_fw_state amd_firmware_read(const char *path, uint8_t **out,
                                    uint32_t *length, amd_fw_info_t *info) {
    if(!path || !out || !length || !info)
        return AMD_FW_INVALID;
    *out = NULL;
    *length = 0;
    *info = (amd_fw_info_t) {0};
    int err = 0;
    vfile_t *f = vfs_open_kernel(path, O_RDONLY, &err);
    if(!f)
        return err == -ENOENT ? AMD_FW_MISSING : AMD_FW_IO_ERROR;
    uint64_t size = f->vn ? f->vn->size : 0;
    if(!f->vn || f->vn->type != FS_FILE || size < 32 || size > AMD_FW_MAX) {
        vfs_close(f);
        return AMD_FW_INVALID;
    }
    uint8_t *buf = kmalloc((size_t) size);
    if(!buf) {
        vfs_close(f);
        return AMD_FW_IO_ERROR;
    }
    uint64_t done = 0;
    while(done < size) {
        int64_t n = vfs_read(f, buf + done, size - done);
        if(n <= 0 || (uint64_t) n > size - done)
            break;
        done += (uint64_t) n;
    }
    vfs_close(f);
    enum amd_fw_state state = done != size ? AMD_FW_IO_ERROR :
        amd_fw_parse(buf, (uint32_t) size, info) < 0 ? AMD_FW_INVALID : AMD_FW_VALID;
    if(state != AMD_FW_VALID) {
        kfree(buf);
        return state;
    }
    *out = buf;
    *length = (uint32_t) size;
    return state;
}

void amd_firmware_check(amd_gpu_t *gpu) {
    const char *path = gpu->asic->sdma_firmware;
    if(!path)
        return;
    uint8_t *buf;
    uint32_t size;
    gpu->sdma_fw_state = amd_firmware_read(path, &buf, &size, &gpu->sdma_fw);
    if(gpu->sdma_fw_state == AMD_FW_VALID) {
        if(amd_sdma_fw_parse(buf,size,&gpu->sdma_fw)<0)
            gpu->sdma_fw_state=AMD_FW_INVALID;
        kfree(buf);
    }
    printk(KERN_INFO "amdgpu: %s SDMA firmware check: %s (%d)\n",
           gpu->asic->family, path, (int) gpu->sdma_fw_state);
}
