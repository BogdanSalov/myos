//! Validated, allocation-free snapshot of the UEFI physical memory map.
//!
//! This module deliberately does not decide that firmware-owned memory is
//! available to the kernel. Only CONVENTIONAL memory is reported as a
//! pre-handoff allocation candidate. Boot-services memory remains classified
//! separately until ExitBootServices has succeeded and the producer has
//! explicitly applied the UBS lifetime/reclamation rules.

use core::mem::size_of;
use uefi::{
    boot::MemoryType,
    mem::memory_map::{MemoryMap, MemoryMapOwned},
};

pub const PAGE_SIZE: u64 = 4096;
pub const MAX_MEMORY_REGIONS: usize = 256;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum MemoryRegionKind {
    Reserved,
    LoaderCode,
    LoaderData,
    BootServicesCode,
    BootServicesData,
    RuntimeServicesCode,
    RuntimeServicesData,
    Conventional,
    Unusable,
    AcpiReclaim,
    AcpiNvs,
    Mmio,
    MmioPortSpace,
    PalCode,
    Persistent,
    Unaccepted,
    Unknown(u32),
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct MemoryRegion {
    pub physical_start: u64,
    pub length: u64,
    pub kind: MemoryRegionKind,
    /// Raw EFI_MEMORY_ATTRIBUTES bitset from EFI_MEMORY_DESCRIPTOR.att.
    /// Preserve unknown bits; interpretation belongs to the platform binding.
    pub attributes: u64,
}

impl MemoryRegion {
    pub fn physical_end(self) -> Option<u64> {
        self.physical_start.checked_add(self.length)
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum MemoryMapError {
    UnsupportedDescriptorVersion,
    InvalidDescriptorSize,
    TooManyRegions,
    ZeroPageRegion,
    UnalignedRegion,
    AddressOverflow,
    OverlappingDescriptors,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct MemoryMapSnapshot {
    pub(crate) regions: [Option<MemoryRegion>; MAX_MEMORY_REGIONS],
    pub(crate) count: usize,
    pub descriptor_size: usize,
    pub descriptor_version: u32,
}

impl MemoryMapSnapshot {
    /// Copies descriptors out of the UEFI-owned map into a bounded value.
    /// No heap allocation occurs here. The returned snapshot is observational:
    /// a subsequent allocation or protocol call may invalidate its map key.
    pub fn capture(map: &MemoryMapOwned) -> Result<Self, MemoryMapError> {
        let meta = map.meta();
        if meta.desc_version != 1 {
            return Err(MemoryMapError::UnsupportedDescriptorVersion);
        }
        if meta.desc_size < size_of::<uefi::boot::MemoryDescriptor>()
            || meta.desc_size == 0
            || !meta.map_size.is_multiple_of(meta.desc_size)
            || meta.map_size / meta.desc_size != map.len()
        {
            return Err(MemoryMapError::InvalidDescriptorSize);
        }

        let mut snapshot = Self {
            regions: [None; MAX_MEMORY_REGIONS],
            count: 0,
            descriptor_size: meta.desc_size,
            descriptor_version: meta.desc_version,
        };

        for descriptor in map.entries() {
            if snapshot.count == MAX_MEMORY_REGIONS {
                return Err(MemoryMapError::TooManyRegions);
            }
            if descriptor.page_count == 0 {
                return Err(MemoryMapError::ZeroPageRegion);
            }
            if descriptor.phys_start % PAGE_SIZE != 0 {
                return Err(MemoryMapError::UnalignedRegion);
            }
            let length = descriptor
                .page_count
                .checked_mul(PAGE_SIZE)
                .ok_or(MemoryMapError::AddressOverflow)?;
            let region = MemoryRegion {
                physical_start: descriptor.phys_start,
                length,
                kind: classify(descriptor.ty),
                attributes: descriptor.att.bits(),
            };
            let end = region
                .physical_end()
                .ok_or(MemoryMapError::AddressOverflow)?;

            // UEFI maps should describe disjoint physical ranges. Reject
            // malformed overlaps rather than silently merging ownership.
            for prior in snapshot.regions[..snapshot.count].iter().flatten() {
                let prior_end = prior
                    .physical_end()
                    .ok_or(MemoryMapError::AddressOverflow)?;
                if region.physical_start < prior_end && prior.physical_start < end {
                    return Err(MemoryMapError::OverlappingDescriptors);
                }
            }
            snapshot.regions[snapshot.count] = Some(region);
            snapshot.count += 1;
        }

        // Stable insertion sort: descriptors are not assumed to be ordered.
        for i in 1..snapshot.count {
            let value = snapshot.regions[i].expect("populated region");
            let mut j = i;
            while j > 0 {
                let previous = snapshot.regions[j - 1].expect("populated region");
                if previous.physical_start <= value.physical_start {
                    break;
                }
                snapshot.regions[j] = Some(previous);
                j -= 1;
            }
            snapshot.regions[j] = Some(value);
        }

        Ok(snapshot)
    }

    pub const fn len(&self) -> usize {
        self.count
    }
    pub const fn is_empty(&self) -> bool {
        self.count == 0
    }

    pub fn region(&self, index: usize) -> Option<MemoryRegion> {
        self.regions.get(index).copied().flatten()
    }

    /// Finds the single firmware descriptor containing an address.
    ///
    /// This is used to identify the currently active UEFI stack's backing
    /// descriptor. It intentionally returns the descriptor extent rather than
    /// guessing a smaller stack bound that firmware does not expose.
    pub fn region_containing(&self, address: u64) -> Option<MemoryRegion> {
        self.regions[..self.count]
            .iter()
            .flatten()
            .copied()
            .find(|region| {
                region
                    .physical_end()
                    .is_some_and(|end| address >= region.physical_start && address < end)
            })
    }

    /// Returns true only for ranges wholly covered by a single conventional
    /// descriptor. This is not a reservation check; callers must subtract
    /// every loader-owned resource before allocating from the range.
    pub fn is_conventional_range(&self, start: u64, length: u64) -> bool {
        if length == 0 || !start.is_multiple_of(PAGE_SIZE) || !length.is_multiple_of(PAGE_SIZE) {
            return false;
        }
        let Some(end) = start.checked_add(length) else {
            return false;
        };
        self.regions[..self.count].iter().flatten().any(|region| {
            region.kind == MemoryRegionKind::Conventional
                && start >= region.physical_start
                && region
                    .physical_end()
                    .is_some_and(|region_end| end <= region_end)
        })
    }
}

fn classify(ty: MemoryType) -> MemoryRegionKind {
    if ty == MemoryType::RESERVED {
        MemoryRegionKind::Reserved
    } else if ty == MemoryType::LOADER_CODE {
        MemoryRegionKind::LoaderCode
    } else if ty == MemoryType::LOADER_DATA {
        MemoryRegionKind::LoaderData
    } else if ty == MemoryType::BOOT_SERVICES_CODE {
        MemoryRegionKind::BootServicesCode
    } else if ty == MemoryType::BOOT_SERVICES_DATA {
        MemoryRegionKind::BootServicesData
    } else if ty == MemoryType::RUNTIME_SERVICES_CODE {
        MemoryRegionKind::RuntimeServicesCode
    } else if ty == MemoryType::RUNTIME_SERVICES_DATA {
        MemoryRegionKind::RuntimeServicesData
    } else if ty == MemoryType::CONVENTIONAL {
        MemoryRegionKind::Conventional
    } else if ty == MemoryType::UNUSABLE {
        MemoryRegionKind::Unusable
    } else if ty == MemoryType::ACPI_RECLAIM {
        MemoryRegionKind::AcpiReclaim
    } else if ty == MemoryType::ACPI_NON_VOLATILE {
        MemoryRegionKind::AcpiNvs
    } else if ty == MemoryType::MMIO {
        MemoryRegionKind::Mmio
    } else if ty == MemoryType::MMIO_PORT_SPACE {
        MemoryRegionKind::MmioPortSpace
    } else if ty == MemoryType::PAL_CODE {
        MemoryRegionKind::PalCode
    } else if ty == MemoryType::PERSISTENT_MEMORY {
        MemoryRegionKind::Persistent
    } else if ty == MemoryType::UNACCEPTED {
        MemoryRegionKind::Unaccepted
    } else {
        MemoryRegionKind::Unknown(ty.0)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn snapshot_with(region: MemoryRegion) -> MemoryMapSnapshot {
        let mut regions = [None; MAX_MEMORY_REGIONS];
        regions[0] = Some(region);
        MemoryMapSnapshot {
            regions,
            count: 1,
            descriptor_size: 40,
            descriptor_version: 1,
        }
    }

    #[test]
    fn finds_descriptor_containing_address_without_guessing_stack_bounds() {
        let map = snapshot_with(MemoryRegion {
            physical_start: 0x10_0000,
            length: 0x20_000,
            kind: MemoryRegionKind::BootServicesData,
            attributes: 0,
        });
        assert_eq!(map.region_containing(0x10_0000), map.region(0));
        assert_eq!(map.region_containing(0x11_ffff), map.region(0));
        assert_eq!(map.region_containing(0x12_0000), None);
    }

    #[test]
    fn conventional_range_requires_full_single_descriptor_coverage() {
        let map = snapshot_with(MemoryRegion {
            physical_start: 0x10_0000,
            length: 0x20_000,
            kind: MemoryRegionKind::Conventional,
            attributes: 0,
        });
        assert!(map.is_conventional_range(0x10_1000, 0x2000));
        assert!(!map.is_conventional_range(0x0f_f000, 0x2000));
        assert!(!map.is_conventional_range(0x10_1000, 0));
        assert!(!map.is_conventional_range(0x10_1001, 0x1000));
    }

    #[test]
    fn loader_and_boot_services_memory_are_not_conventional() {
        for kind in [
            MemoryRegionKind::LoaderCode,
            MemoryRegionKind::LoaderData,
            MemoryRegionKind::BootServicesCode,
            MemoryRegionKind::BootServicesData,
            MemoryRegionKind::RuntimeServicesData,
            MemoryRegionKind::Mmio,
        ] {
            let map = snapshot_with(MemoryRegion {
                physical_start: 0x20_0000,
                length: 0x1000,
                kind,
                attributes: 0,
            });
            assert!(!map.is_conventional_range(0x20_0000, 0x1000));
        }
    }

    #[test]
    fn preserves_raw_firmware_memory_attributes() {
        // Raw attributes are intentionally opaque here: the ABI registry and
        // architecture binding, not this snapshot layer, interpret the bits.
        let attributes = 0x8000_0000_0000_0001;
        let region = MemoryRegion {
            physical_start: 0x30_0000,
            length: 0x1000,
            kind: MemoryRegionKind::Conventional,
            attributes,
        };
        let map = snapshot_with(region);
        assert_eq!(map.region(0).unwrap().attributes, attributes);
    }

    #[test]
    fn range_end_overflow_is_rejected() {
        let map = snapshot_with(MemoryRegion {
            physical_start: 0xffff_ffff_ffff_f000,
            length: 0x2000,
            kind: MemoryRegionKind::Conventional,
            attributes: 0,
        });
        assert!(!map.is_conventional_range(0xffff_ffff_ffff_f000, 0x2000));
    }
}

pub const MAX_TRANSITION_RESERVATIONS: usize = 64;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum ReservationKind {
    LoaderImage,
    ActiveStack,
    KernelEntryStack,
    KernelImage,
    KernelFileBuffer,
    HandoffRecords,
    DescriptorTables,
    ExceptionHandlers,
    ExceptionStack,
    PageTables,
    MemoryMapBuffer,
    Other,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct MemoryReservation {
    pub physical_start: u64,
    pub length: u64,
    pub kind: ReservationKind,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum TransitionPlanError {
    ZeroLength,
    UnalignedRange,
    AddressOverflow,
    OutsideMemoryMap,
    NotLoaderOwned,
    OverlappingReservations,
    TooManyReservations,
}

/// Explicit ledger for resources that must remain unavailable to the kernel's
/// general physical allocator during the transition. The caller supplies the
/// actual addresses of every live object; this type never guesses them.
pub struct TransitionMemoryPlan {
    reservations: [Option<MemoryReservation>; MAX_TRANSITION_RESERVATIONS],
    count: usize,
}

impl TransitionMemoryPlan {
    pub const fn new() -> Self {
        Self {
            reservations: [None; MAX_TRANSITION_RESERVATIONS],
            count: 0,
        }
    }

    /// Adds a live loader reservation. The complete range must be contained in
    /// one loader-owned or boot-services descriptor from the supplied snapshot.
    /// Explicitly identified boot-services extents are allowed for live resources
    /// such as the active firmware-provided stack. Runtime, MMIO, conventional,
    /// and unaccepted ranges are not accepted as reservations.
    pub fn reserve(
        &mut self,
        map: &MemoryMapSnapshot,
        kind: ReservationKind,
        physical_start: u64,
        length: u64,
    ) -> Result<(), TransitionPlanError> {
        if length == 0 {
            return Err(TransitionPlanError::ZeroLength);
        }
        if !physical_start.is_multiple_of(PAGE_SIZE) || !length.is_multiple_of(PAGE_SIZE) {
            return Err(TransitionPlanError::UnalignedRange);
        }
        let end = physical_start
            .checked_add(length)
            .ok_or(TransitionPlanError::AddressOverflow)?;

        let owned_by_loader = map.regions[..map.count].iter().flatten().any(|region| {
            matches!(
                region.kind,
                MemoryRegionKind::LoaderCode
                    | MemoryRegionKind::LoaderData
                    | MemoryRegionKind::BootServicesCode
                    | MemoryRegionKind::BootServicesData
            ) && physical_start >= region.physical_start
                && region
                    .physical_end()
                    .is_some_and(|region_end| end <= region_end)
        });
        if !owned_by_loader {
            let in_map = map.regions[..map.count].iter().flatten().any(|region| {
                physical_start >= region.physical_start
                    && region
                        .physical_end()
                        .is_some_and(|region_end| end <= region_end)
            });
            return Err(if in_map {
                TransitionPlanError::NotLoaderOwned
            } else {
                TransitionPlanError::OutsideMemoryMap
            });
        }

        if self.count == MAX_TRANSITION_RESERVATIONS {
            return Err(TransitionPlanError::TooManyReservations);
        }
        for previous in self.reservations[..self.count].iter().flatten() {
            let previous_end = previous
                .physical_start
                .checked_add(previous.length)
                .ok_or(TransitionPlanError::AddressOverflow)?;
            if physical_start < previous_end && previous.physical_start < end {
                return Err(TransitionPlanError::OverlappingReservations);
            }
        }

        self.reservations[self.count] = Some(MemoryReservation {
            physical_start,
            length,
            kind,
        });
        self.count += 1;
        Ok(())
    }

    pub const fn len(&self) -> usize {
        self.count
    }
    pub const fn is_empty(&self) -> bool {
        self.count == 0
    }

    pub fn reservation(&self, index: usize) -> Option<MemoryReservation> {
        self.reservations.get(index).copied().flatten()
    }
}

impl Default for TransitionMemoryPlan {
    fn default() -> Self {
        Self::new()
    }
}

#[cfg(test)]
mod transition_plan_tests {
    use super::*;

    fn map(kind: MemoryRegionKind) -> MemoryMapSnapshot {
        let mut regions = [None; MAX_MEMORY_REGIONS];
        regions[0] = Some(MemoryRegion {
            physical_start: 0x10_0000,
            length: 0x20_000,
            kind,
            attributes: 0,
        });
        MemoryMapSnapshot {
            regions,
            count: 1,
            descriptor_size: 40,
            descriptor_version: 1,
        }
    }

    #[test]
    fn accepts_non_overlapping_loader_owned_reservations() {
        let map = map(MemoryRegionKind::LoaderData);
        let mut plan = TransitionMemoryPlan::new();
        assert_eq!(
            plan.reserve(&map, ReservationKind::KernelImage, 0x10_0000, 0x2000),
            Ok(())
        );
        assert_eq!(
            plan.reserve(&map, ReservationKind::PageTables, 0x10_2000, 0x1000),
            Ok(())
        );
        assert_eq!(plan.len(), 2);
    }

    #[test]
    fn rejects_overlapping_reservations() {
        let map = map(MemoryRegionKind::LoaderData);
        let mut plan = TransitionMemoryPlan::new();
        plan.reserve(&map, ReservationKind::KernelImage, 0x10_0000, 0x3000)
            .unwrap();
        assert_eq!(
            plan.reserve(&map, ReservationKind::PageTables, 0x10_2000, 0x1000),
            Err(TransitionPlanError::OverlappingReservations),
        );
    }

    #[test]
    fn rejects_runtime_and_mmio_ranges() {
        let firmware_map = map(MemoryRegionKind::RuntimeServicesData);
        let mut plan = TransitionMemoryPlan::new();
        assert_eq!(
            plan.reserve(&firmware_map, ReservationKind::Other, 0x10_0000, 0x1000),
            Err(TransitionPlanError::NotLoaderOwned),
        );
        let mmio_map = map(MemoryRegionKind::Mmio);
        assert_eq!(
            plan.reserve(&mmio_map, ReservationKind::Other, 0x10_0000, 0x1000),
            Err(TransitionPlanError::NotLoaderOwned),
        );
    }

    #[test]
    fn rejects_unaligned_and_out_of_map_ranges() {
        let map = map(MemoryRegionKind::LoaderData);
        let mut plan = TransitionMemoryPlan::new();
        assert_eq!(
            plan.reserve(&map, ReservationKind::Other, 0x10_0001, 0x1000),
            Err(TransitionPlanError::UnalignedRange),
        );
        assert_eq!(
            plan.reserve(&map, ReservationKind::Other, 0x20_0000, 0x1000),
            Err(TransitionPlanError::OutsideMemoryMap),
        );
    }
}
