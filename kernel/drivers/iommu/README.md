# Mandatory translated DMA in MyOS

PCI DMA has one production path: a live IOMMU domain. At boot, quiesce
enumerated endpoints before replacing remapper tables. AMD DTEs start with
V=TV=1, IR=IW=0; Intel contexts start non-present. Attach installs the
domain and detach returns the requester to blocked, never identity bypass.
PCI bus mastering, coherent allocation and userspace pinning require a
healthy bound domain. No direct fallback on unsupported/missing IOMMU.
iommu=probe/off are diagnostic modes and cannot provide a boot disk.
Firmware DMA-protection indication is honored by selecting default-deny,
not by suppressing activation. Existing live firmware remappers are still
refused. Uncertain context changes retain tables and frames.

NVMe/AHCI use permanently mapped bounce buffers, USB xHCI, Ethernet, HDA,
MT7921E and AMDGPU use the device DMA allocation API. Physical allocations
remain for remapper control tables and CPU-side tests only. GPU local VRAM
and MMIO addresses are not PCI host-memory DMA addresses.

Trusted kernel clients can use distinct requesters in non-ACS groups;
userspace remains subject to singleton group restrictions. No claim of
peer isolation, interrupt isolation, alias handling or protection of
unknown/non-PCI requesters. Unsupported firmware policies, ambiguous
routes, active ATS/PRI/PASID, shared AMD segment tables and incompatible
IVMD ranges still fail closed. Current implementation does not support
firmware-owned active remapper takeover. Test with an IOMMU-equipped VM
and a recovery image before installing on hardware. A blocked storage
requester means root cannot mount. Physical validation is mandatory.

## Extensible implementation

The per-unit format selector is distinct from the vendor. The common domain
core manages IOVA allocation, pinned frames, retirement and fault accounting.
`pte_format.h` supplies table geometry, presence/leaf/retired encoding and
permissions. `backend.h` supplies context publication, invalidation, health,
DID capacity and supported large-page levels. Domain construction for live
hardware selects the unit's format. AMD v2 is a reserved format ID with no
implementation, so selecting it fails closed. Future v2 must implement its
own context resources, GCR3/PASID, feature negotiation and page-table format;
once validated v1 can be removed without changing peripheral DMA APIs.

Context encoders explicitly distinguish blocked and attached states; there is no
identity context constructor. Userspace extended PCI configuration writes are
blocked until ATS/PRI/PASID/ARI/SR-IOV can be managed by the kernel. MT7921E
checks domain health before publishing further queue work. The public raw
physical-range DMA mapping entrypoint is removed.

The QEMU launcher and existing VM test scripts now request q35 and
`-device intel-iommu,aw-bits=48,caching-mode=on`. The default emulated
Ethernet device is e1000e. Conventional PCI devices without PCIe/ECAM
capabilities remain unsupported by the current strict attachment path;
legacy EDU/HDA fixtures may still need replacement. These VM settings
have not yet been validated by an actual boot in this change.
