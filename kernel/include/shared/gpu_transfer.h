#ifndef MYOS_GPU_TRANSFER_H
#define MYOS_GPU_TRANSFER_H
/* Fixed-width private MyOS transfer ABI. Include stdint.h (user) or
 * types.h (kernel) first. No physical addresses, register or PM4 access. */
#define MX_GPU_ABI 1u
#define MX_GPU_MAX_BO 65536u
#define MX_GPU_BO_COUNT 16u
#define MX_GPU_QUERY 0x4700u
#define MX_GPU_ALLOC 0x4701u
#define MX_GPU_FREE 0x4702u
#define MX_GPU_UPLOAD 0x4703u
#define MX_GPU_DOWNLOAD 0x4704u
#define MX_GPU_COPY 0x4705u
#define MX_GPU_FILL 0x4706u
#define MX_GPU_TRANSFER 1u
typedef struct {
    uint32_t abi, flags, vendor, device, integrated, max_bo, max_allocations, reserved;
    uint64_t heap_size;
} mx_gpu_info_t;
typedef struct {
    uint32_t handle, source, value, reserved;
    uint64_t offset, source_offset, size, user;
} mx_gpu_req_t;
#endif
