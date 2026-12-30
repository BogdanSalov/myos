# IOMMU bring-up

The kernel now inventories Intel DMAR and AMD IVRS units after PCI enumeration
and before device drivers start. It reuses ACPI checksums, PMM, VMM MMIO,
clock timeouts, and kernel logging. No new userspace ABI is introduced.

- `iommu=probe` (default): inventory and read registers; no hardware writes.
- `iommu=off`: skip the new subsystem; does not disable firmware hardware.
- `iommu=pt`: experimental Intel legacy hardware pass-through, only on
  coherent, compatible units with no active firmware facilities. AMD stays
  read-only. Firmware DMA protection opt-in is not overridden.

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

Next steps: resolve DRHD/IVHD scopes and aliases; implement AMD device table,
command/event rings and invalidation; translated per-device domains, IOVA
allocation, DMA map/unmap and pinned page lifetime; integrate PCI/hwdev and
migrate direct physical-address users; fault handling and interrupt remapping.
