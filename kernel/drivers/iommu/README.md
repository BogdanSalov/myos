# IOMMU

Intel VT-d and AMD-Vi: every device with DMA gets its own page tables, and the
unit refuses what is not mapped there. No words on the command line are needed.

| File | What |
|---|---|
| `core.c` | reads DMAR/IVRS, decides and starts the units, the worker for their events |
| `amd.c`, `amd_control.h` | AMD-Vi: registers, device table, commands, event log |
| `intel.c` | VT-d: root/context tables, queued invalidation, interrupt remapping, faults |
| `domain.c` | page tables of a device, its bus addresses, firmware ranges, health |
| `route.c`, `groups.c` | which unit and requester ID a PCI function has; what it shares |
| `irq_sources.c`, `inspect.c` | IOAPIC/HPET in the tables; the state shown for a driver |

Interface: `kernel/include/drivers/iommu.h`. Drivers use only `pci_dma_prepare`,
`pci_dma_alloc`, `pci_dma_free` (`kernel/include/drivers/pci.h`).

## Modes

- default (`auto`): start every supported unit, translate every device a driver takes.
- `iommu=strict`: a driver without a translated domain doesn't start.
- `iommu=probe`: read the registers, change nothing. `iommu=off`: not even that.
  Both are for recovery: key `e` in the boot menu edits the command line.

## How a device gets behind the unit

1. A started unit lets all requesters through (AMD: a zero device table entry).
   So do devices without a driver, for as long as they have none.
2. The driver stops its device and calls `pci_dma_prepare`. `pci_hwdev.c` checks the
   route, turns off ATS/PRI/PASID the firmware left on, makes a domain, maps the
   ranges the firmware names for this device (RMRR, IVMD) to themselves, and only
   then replaces the entry of the device.
3. The driver gets memory with bus addresses from `pci_dma_alloc`. They begin at
   1 MiB and leave out the memory windows of PCI bridges: a bridge would take
   such an address for its own side, and the unit would never see it.
4. If the probe fails, `pci_dma_fall_back` returns the device to direct DMA and the
   driver is tried once more, so wrong firmware tables can't keep the system from
   its disk. The log then says "doesn't work with translated DMA". Not with `strict`.

A driver of the kernel is trusted: it gets a domain also when the device shares a
PCI group, has firmware ranges the boot memory map doesn't confirm, or IVHD policy
(system management, INIT/NMI/LINT: copied into the device table entry). Direct DMA,
the alternative, would give the device more. What is still refused: a requester ID
that is an alias or belongs to an ACPI device, enabled virtual functions.

A driver in user space (`sys_dma_pin`) needs a function of its own: one group, one
function, no ATS/PRI/PASID/SR-IOV/ARI, firmware ranges confirmed as reserved.
Otherwise it gets direct DMA. Memory can be pinned and unpinned while the device
works: after the unmap it can't reach the pages.

## Faults

A refused access is logged and counted and changes nothing else: it did
no harm, and the driver sees the error of its device. Only the GPU driver stops for
it. An error of the tables or of the command queue ends the domain: its pages stay
allocated until the reboot. A full AMD event log is started again.

`dmesg | grep iommu` tells for each device "DMA backend=IOMMU" or why not; "reserved
range ... evidence=" is what the boot memory map says about a range of the firmware
(0 nothing, 1 reserved, 2 runtime data, 3 conflict, 4 invalid).

## Not there

- Several AMD units in one PCI segment (servers), HATS 5-level-only units, SNP.
- Taking over a unit the firmware left translating.
- Interrupt remapping on AMD; on Intel only xAPIC, without IOAPIC/HPET.
- Blocking devices that have no driver; hotplug. This is protection from mistakes of
  drivers and devices, not from hostile hardware.

## Tests

`make test T=iommu` boots QEMU with `amd-iommu` and wants NVMe, SATA, USB, sound,
network and the user space driver behind it. `test/amd-gpu-host-test.sh` runs `amd.c`
against a model of the registers (events, overflow, policy bits). QEMU's
`intel-iommu` has no coherent page walks, which the VT-d part requires.
