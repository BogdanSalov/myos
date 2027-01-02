# IOMMU bring-up

The kernel now inventories Intel DMAR and AMD IVRS units after PCI enumeration
and before device drivers start. It reuses ACPI checksums, PMM, VMM MMIO,
clock timeouts, and kernel logging. No new userspace ABI is introduced.

- `iommu=probe` (default): inventory and read registers; no hardware writes.
- `iommu=off`: skip the new subsystem; does not disable firmware hardware.
- `iommu=pt`: experimental hardware pass-through on compatible Intel and AMD units.
  AMD requires one IVHD unit per PCI segment, no IVMD, coherent firmware
  configuration, extended invalidate-all, and no active facilities or SNP.
  Firmware DMA protection opt-in is not overridden.

Pass-through preserves physical DMA addresses for existing drivers and is
**not DMA protection**. Do not assign untrusted devices or user drivers on
the assumption that IOMMU isolates them. RMRR/IVMD descriptors are counted
but not installed into domains; common requester scopes are resolved for diagnostics.
Root/context pages are kept for the life of the kernel after publication.

The numeric inventory states are 0 discovered, 1 firmware active, 2 hardware
pass-through, 3 unsupported, 4 failed. See the kernel log with `dmesg`.
For initial testing use QEMU q35 with an Intel IOMMU, first in probe mode,
then with `iommu=pt`; confirm storage, USB and network still function.
A failed unit is not claimed to be isolated or operational.

Next steps: complete IVHD policies, reserved-memory mappings and isolation groups;
expand hardware attachment to multi-unit systems and complete reserved-memory policy,
migrate remaining direct physical-address users, and implement interrupt remapping.

AMD initializes a full 64K-entry DTE array, command and event rings, and a
completion semaphore. Zero DTEs intentionally bypass DMA and IRQ remapping.
The command ring must complete a global invalidation before reporting success.
Event polling is bounded; overflow recovery and interrupt delivery are not implemented.

Detached domains now build 4-level Intel or AMD I/O page tables, allocate
contiguous IOVA ranges from scattered owned PMM frames, enforce read/write
permissions, pin PMM references, unwind failed maps and reclaim empty tables.
They can now be attached in the restricted translated mode below. Coherent DMA and hwdev pin use direct DMA by default; translated hwdev pins use the bound domain.
The scheduler starts a bounded fault/event-polling worker for active units.

PCI routing follows DMAR endpoint/bridge paths and include-all scopes, and
common IVHD selection/range/alias descriptors. Ambiguous and unsupported
firmware routes return an error; routes are diagnostic, not isolation groups.

AHCI, NVMe and xHCI now use the shared coherent DMA allocator for their
hardware-owned buffers and descriptors. AHCI retains the bounce buffer's
bus address separately from its CPU address. Direct storage transfer ranges
are validated by dma_map_direct. This is still the identity DMA backend,
not live device translation; CPU pointers are used to free coherent memory.

## Experimental translated userspace DMA

`iommu=translate` enables the compatible legacy remapper and permits up to fourteen live
PCIe endpoint domains with distinct hardware IDs, on each compatible Intel unit, or on independent AMD PCI segments without IVMD. All kernel drivers remain in direct/pass-through
mode. No firmware-owned remapper is taken over. The endpoint must be a simple
single-function PCIe device with ECAM, no aliases and no ATS, PRI, PASID, ARI
or SR-IOV capability. This is not a security boundary for hostile hardware or
untrusted userspace: interrupt remapping and complete isolation/firmware policies
are not implemented. The existing privileged device-open requirement remains.

A translated userspace driver must turn DMA off before pin/unpin. dma_pin returns
one contiguous IOVA segment, up to 16 MiB per call, using the existing ABI and
permissions. DMA may be enabled after pinning. Stop DMA before freeing; reset
is refused in translated mode. Context, IOTLB and AMD DTE caches are flushed
synchronously. On uncertainty, retain the domain, device ownership and pins
until reboot. Live intermediate tables are freed only after detach.
The coherent domain allocation/free API is available for future kernel-driver
migration; existing callers are not switched to translated operation.

Each live domain has a distinct DID (2–15). A remapper-wide invalidation
failure blocks further translated allocations and reclamation for all live
domains on that unit. Intel primary fault registers and AMD event entries are polled
and decoded; this is diagnostics, not automated fault recovery.

## Multi-unit routing and firmware restrictions
Intel legacy units may independently host up to fourteen live DIDs each.
A failed unit no longer poisons mappings on other units. AMD permits multiple units only when each belongs to a different PCI segment, with no IVMD. RMRR and IVMD are enumerated per requester with an
inclusive range and access flags; affected devices cannot enter translated
mode until reserved-memory ownership/unity mapping is implemented. Unaffected
Intel devices are no longer blocked by another device's RMRR.
Boot-time conservative groups merge multifunction siblings, aliases, and
endpoints behind a bridge without enabled ACS redirection. Missing ACS,
unknown ancestry, firmware reservations, and ambiguous routing block translated
attachment. Groups are not a complete isolation/security ABI; no hotplug or
quirk support, no interrupt remapping, and no untrusted-device assignment.

Ordinary map/unmap synchronization now invalidates only its hardware DID,
including intermediate walk caches; context attach/detach retains global
invalidation. Driver-state diagnostics expose remapper status, successful
mapped pages, sync/fault counters, last fault and PCI groups. Counters are
observational snapshots; quarantined pages from failed map operations are
not included in the successful mapped-pages count.

The direct and translated hwdev backends both retain VMO pins and device
ownership if PCI DMA shutdown cannot be confirmed. The domain-aware coherent
free path verifies every IOVA-to-physical page against the CPU buffer before
unmapping; an invalid CPU pointer or mismatched DMA handle is rejected.

## Intel queued invalidation

In translated mode compatible VT-d units prefer a 4 KiB legacy 128-bit
invalidation queue with coherent completion memory. Context/IOTLB invalidation
requests are followed by a fenced status-write wait; timeout or queue-error
status prevents reuse of exposed mappings. Register-based invalidation remains
available when a queue cannot be allocated or was never published. A published
queue with uncertain state is not freed or replaced by register commands.
This is the prerequisite for interrupt-entry-cache invalidation; interrupt
remapping itself remains disabled. Register/descriptor layout follows Intel
VT-d Architecture Specification, sections 6.5 and 11.4.

AMD requester routing now retains IVHD device-data settings for select/all/range
entries and aliases. Nonzero policy flags exclude the requester from translated
attachment until special interrupt/System Management semantics are handled.
HATDis is tracked per IVHD unit. Independently described PCI segments may own
separate legacy DTE/command/event structures; multiple units in one segment
remain disabled. Illegal command, command hardware error and IOTLB timeout
events latch a command failure rather than continuing to issue commands.

The interrupt-source inventory resolves DMAR IOAPIC/HPET device paths and
IVHD special-device source IDs (including non-enumerated requesters). It
rejects ambiguous handles and prevents ordinary DMA domains from taking over
a known interrupt-source requester or alias. Source IDs appear in driver-state
properties. This does not program IRTEs or change interrupt delivery.

## Boot memory evidence (MyOS UBS extension 0x80004d4d)
The UEFI producer now emits its validated memory inventory after the final
ExitBootServices map capture, including raw UEFI type, attributes, UBS class,
exact loader reservation kind and allocation-candidate flags. The record is
optional, version 1.0, little-endian, with 40-byte fixed header and 40-byte
entries. It describes observed ranges, never new ownership grants. The kernel
requires exact agreement with the disjoint allocatable RDR union when present.
Legacy handoffs keep working but cannot provide firmware-memory evidence.
IOMMU reserved-region validation can use this information; automatic unity
mapping still needs requester-specific firmware authority and policy checks.

The kernel now classifies each RMRR/IVMD range against boot evidence: 0
unreported, 1 firmware-reserved/NVS, 2 runtime data, 3 conflict, 4 invalid.
It rejects kernel low memory, allocatable RAM, framebuffer, TMR, loader
reservations, MMIO, runtime code and unknown memory types. Driver-state
properties report each checked range; groups record missing evidence or
conflicts. A reserved classification is necessary but not sufficient for
identity mapping; no firmware area is mapped automatically in this commit.

## Opt-in RMRR identity mappings

`iommu=translate-rmrr` extends translated trusted hwdev operation with
requester-scoped Intel RMRR identity mappings. Each range must be reported
as EFI Reserved (not NVS or runtime), excluded from all allocator grants,
loader reservations, framebuffer, TMR, low kernel memory and known ACPI
tables. MSI aperture overlaps, conflicting or oversized ranges are refused.
The mapping is installed before hardware context publication, reserved in
the IOVA allocator, excluded from ordinary unmap, and removed only after
confirmed context detach. It never gains or releases a PMM reference. This
is not a hostile-device isolation boundary. IVMD remains blocked at boot
pending handling of its platform-wide exclusion and unity policies.

## First translated kernel driver: NVMe

`iommu=translate-nvme` opts into the experimental translated NVMe path.
The controller is stopped and bus mastering disabled before attaching a
compatible singleton PCI domain through the common PCI attach policy.
Admin/I/O queues, Identify and per-slot data pages use coherent domain
allocations; translated I/O uses bounded bounce pages, not physical PRPs.
Incompatible devices retain direct DMA only when no context was published.
An uncertain attach/setup retains the PCI function and all exposed pages.
Recovery reuses the established mappings and checks domain health. The
initial path trades throughput for correctness (one-page bounce transfers).
Other kernel drivers are unchanged; default boot still uses direct DMA.

## Domain capacity and aligned IOVA

Legacy hardware domain IDs now follow Intel CAP.ND or the AMD 16-bit
DID field, with a sparse sorted owner list per remapper. IDs 0 and 1 remain
reserved. The former fixed fourteen-domain software limit is removed.
The aligned mapping API supports power-of-two IOVA alignment without
changing the existing mapping ABI. It still uses 4 KiB hardware leaves.

## Intel superpages

Bound Intel legacy domains use 2 MiB and 1 GiB leaves when CAP.SLLPS
advertises them and both IOVA and contiguous physical frames are aligned.
Existing lower-level tables are retained and cause a smaller-page fallback.
Each constituent frame is referenced before publishing the leaf. Exact
unmap clears whole leaves, synchronizes the IOTLB, then drops all frame
references; timeout retains the mapping ownership. Lookup handles offsets
inside superpages. AMD legacy host domains also use natural level-2/3 leaf sizes (NextLevel=0),
without replicated mode-7 entries. Detached domains still use 4 KiB entries.

The original map API now automatically tries a large-page-aligned IOVA
for a contiguous, aligned physical prefix. If that cannot fit the device's
address mask, it falls back to smaller alignment without publishing a failed
mapping. No driver ABI change is required.

## Intel legacy interrupt remapping (experimental)

`iommu=translate-ir` enables Intel xAPIC IR only on a kernel-owned legacy
unit with queued invalidation and firmware IR support. Compatibility-format
interrupts remain enabled; IOAPIC/HPET are not converted. A coherent 256-entry
IR table uses exact requester ID checks and single-vector remappable MSI
messages. Selective interrupt-entry-cache invalidation is fenced and shares
the DMA QI producer lock. Retired handles are not recycled during this boot;
uncertain hardware state keeps the table pinned. If remapping cannot start
but is confirmed off, devices keep ordinary MSIs. This is not strict interrupt
isolation or x2APIC support.

PCI MSI/MSI-X now installs a source-validated IRTE before publishing the
remappable message, uses the IRTE for CPU affinity, and masks/disables the
source before retiring its handle. Unrouted/aliased devices retain the
compatibility format. Route exhaustion and active IR allocation failures
are reported rather than silently enabling an untracked interrupt. MSI-X
also validates the entire table against the BAR extent.

If IRTE retirement cannot be confirmed, the APIC allocator quarantines the
CPU vector as well as the hardware handle. Subsequent IRQ release cannot
make that vector available to an unrelated driver. Affinity updates retain
the existing APIC → PCI → QI lock order.

## Automatic DMA policy

No normal boot option is required. The kernel automatically enables supported
translation, reserved mappings, and Intel compatibility-mode interrupt
remapping. Historical feature-specific modes are aliases; `iommu=off` and
`iommu=probe` remain recovery options. Kernel drivers call pci_dma_prepare
only after stopping their engines, then use pci_dma_alloc/free. A failed
published context remains quarantined. Unsupported hardware retains direct
DMA; this is not a global DMA-isolation guarantee. NVMe uses the common
policy; other drivers must migrate before attaching their contexts.

AHCI and HDA use the device-owned DMA backend automatically. AHCI stops
all implemented ports before publishing a domain and uses translated bounce
buffers instead of physical caller addresses when attached. HDA allocates
both test and PCM buffers via the same backend and requires confirmed DMA
shutdown before releasing mappings. Devices with unsupported routing remain
in direct mode; no direct address is sent to a translated controller.

USB host-controller and class-driver DMA now share the xHCI PCI backend.
All command/event/transfer rings, contexts, scratchpads, control pages,
HID buffers and mass-storage bounce buffers use controller DMA addresses.
Storage cache entries are reused only on the same host controller. Slot
Disable completion precedes class-buffer release; failed disable retains
memory and stops/quarantines the controller rather than recycling DMA pages.

E1000 and RTL8168 attach after reset and allocate descriptor rings and
persistent packet bounce pools through PCI DMA. Translated fast paths never
map under TX spinlocks: RX copies from the stable DMA pool, TX copies into
its slot; direct-mode packet zero-copy remains intact. Bus mastering is
enabled only after rings are ready.

IVHD type 40h ACPI HID descriptors (F0h) are length-checked, including UID bytes. Named requesters remain unavailable for PCI DMA attachment; unrelated named devices no longer invalidate the PCI and interrupt-source inventories. A trusted GPU may ignore a bridge with no matching scope, but ambiguous routing and unrouted endpoints still block attachment.

AMD-Vi ownership detection permits supported inactive Block StopMark and
Enhanced PPR Handling policy bits (CONTROL 41/45), preserving them when
starting the legacy remapper. It still refuses enabled translation, live
command/event/PPR/GA logs, and unknown control facilities. Regression tests
include the Lucienne CONTROL/EFR pair 0x220000000400/0x206d73ef22254ade.

## Recovery-first DMA migration

`iommu=strict` requires a healthy translated domain before managed PCI DMA can
start; unsupported endpoints fail their probe. This is a driver-side check,
not hardware default-deny: unclaimed devices and firmware requesters are not
isolated. Default auto keeps the existing compatibility path; `iommu=off`
and `iommu=probe` remain recovery options. Kernel-owned PCI clients may use
requester-specific policy in a non-singleton ACS group; userspace still
requires the conservative full-group policy. MT7921E uses device-owned IOVA
allocations and retains rings after unconfirmed DMA shutdown. NVMe and AHCI
use persistent bounce buffers even in compatibility mode.

### Per-requester diagnostics
The boot summary distinguishes firmware routing from a usable hardware remapper.
Each direct fallback reports whether it was disabled by policy, no unit was
usable, or the requester was rejected. In auto mode only, an otherwise valid
AMD route for a trusted kernel driver is no longer blocked by unrelated peers
with no IVRS match. Malformed or ambiguous scopes, actual alias collisions,
requester policy and userspace isolation checks remain enforced. This does not
provide global DMA isolation.
