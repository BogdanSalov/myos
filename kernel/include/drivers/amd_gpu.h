#ifndef DRIVERS_AMD_GPU_H
#define DRIVERS_AMD_GPU_H

/* Discover AMD display functions and probe supported, already initialized GPUs. */
void amd_gpu_init(void);
/* Check optional microcode files after the root filesystem is mounted. */
void amd_gpu_firmware_init(void);

#endif
