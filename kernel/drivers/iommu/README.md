# IOMMU bring-up

The kernel now inventories Intel DMAR and AMD IVRS units after PCI enumeration
and before device drivers start. It reuses ACPI checksums, PMM, VMM MMIO,
clock timeouts, and kernel logging. No new userspace ABI is introduced.

- `iommu=probe` (default): inventory and read registers; no hardware writes.
- `iommu=off`: skip the new subsystem; does not disable firmware hardware.
- `iommu=pt`: experimental hardware pass-through on compatible Intel and AMD units.
  AMD requires a single segment-zero IVHD unit, no IVMD, coherent firmware
  configuration, extended invalidate-all, and no active facilities or SNP.
  Firmware DMA protection opt-in is not overridden.

Pass-through preserves physical DMA addresses for existing drivers and is
**not DMA protection**. Do not assign untrusted devices or user drivers on
the assumption that IOMMU isolates them. RMRR/IVMD descriptors are counted
but not installed into domains; requester scopes are not resolved yet.
Root/context pages are kept for the life of the kernel after publication.

The numeric inventory states are 0 discovered, 1 firmware active, 2 hardware
pass-through, 3 unsupported, 4 failed. See the kernel log with `dmesg`.
For initial testing use QEMU q35 with an Intel IOMMU, first in probe mode,
then with `iommu=pt`; confirm storage, USB and network still function.
A failed unit is not claimed to be isolated or operational.

Next steps: resolve DRHD/IVHD scopes and aliases; complete AMD IVHD policies and event handling; translated per-device domains, IOVA
allocation, DMA map/unmap and pinned page lifetime; integrate PCI/hwdev and
migrate direct physical-address users; fault handling and interrupt remapping.

AMD initializes a full 64K-entry DTE array, command and event rings, and a
completion semaphore. Zero DTEs intentionally bypass DMA and IRQ remapping.
The command ring must complete a global invalidation before reporting success.
Event polling is bounded; overflow recovery and interrupt delivery are not implemented.

Detached domains now build 4-level Intel or AMD I/O page tables, allocate
contiguous IOVA ranges from scattered owned PMM frames, enforce read/write
permissions, pin PMM references, unwind failed maps and reclaim empty tables.
They are intentionally not attached to hardware. Both coherent DMA and hwdev
pin use the common direct DMA mapping backend until live domains are ready.
The scheduler starts a bounded AMD event-polling worker only for active units.
