# AMD GPU bootstrap

This first kernel driver is a non-destructive probe, not a replacement for the
firmware framebuffer. It runs after PCI enumeration, before userspace, and uses
the existing PCI matching, MMIO and driver diagnostics infrastructure.

- All AMD display-class functions (vendor 1002, class 03) are reported in the
  kernel log. The only PCI IDs currently matched are 1002:67df (Polaris10) and
  1002:67ef (Polaris11). Other AMD GPUs remain unclaimed.
- BAR0 is the CPU-visible VRAM aperture and BAR5 contains MMIO registers. Both
  must be assigned and valid. BAR5 is mapped uncached, not BAR0.
- By default only the GPU containing the current boot framebuffer is probed.
  The device must already have PCI memory decoding enabled and be in D0 when
  it exposes a power-management capability. The driver reads CONFIG_MEMSIZE
  once; on GMC v8 the value is in MiB. Zero and implausible sizes are rejected.
  The BAR0 size is not assumed to equal total VRAM.
- Successful probes claim the PCI function and appear in `diag drivers`.
  Failed probes leave the device unclaimed. The driver uses the existing
  lifetime MMIO mapping API (no unmap); it performs no retry loop.
- The boot parameter `amdgpu=off` disables this driver. `amdgpu=probe` also
  permits probing a supported, accessible GPU without the boot framebuffer;
  use only on a device known to have been initialized by firmware.
  The existing `userdrv=1002:67df`/equivalent override is respected by PCI.

No GPU register writes, power transitions, resets, bus-master changes, firmware
uploads, interrupts, VRAM allocations, display modesetting or acceleration.
Existing /dev/fb, console, seatd and compositor paths are unchanged.

## Validation on hardware

1. Boot an existing QEMU configuration without AMD hardware: display and boot
   should be unchanged and no AMD device should be claimed.
2. Boot on a supported Polaris GPU with UEFI GOP enabled. Check the kernel log
   for the PCI ID and "bootstrap ready", and inspect `diag drivers` for the
   reported family, VRAM and BAR sizes. Compare VRAM to known hardware.
3. Boot the same machine with `amdgpu=off`: the firmware framebuffer must still
   function, and the AMD driver must not claim the device.
4. An unsupported AMD GPU should only produce an identification log, not MMIO
   access or a claim. A powered-down device should be skipped.

Register and ASIC references (Linux AMDGPU, for register definitions only):
- drivers/gpu/drm/amd/include/asic_reg/bif/bif_5_0_d.h (CONFIG_MEMSIZE)
- drivers/gpu/drm/amd/amdgpu/gmc_v8_0.c (VRAM size units)
- drivers/gpu/drm/amd/amdgpu/amdgpu_device.c (BAR5 register aperture)
- drivers/gpu/drm/amd/amdgpu/amdgpu_drv.c (Polaris PCI IDs)

Next steps: determine the target ASIC, obtain/validate VBIOS, then implement
generation-specific initialization and firmware handling before enabling DMA
or command submission. Keep the firmware display as a fallback.
