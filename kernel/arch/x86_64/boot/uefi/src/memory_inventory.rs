//! Bounded, lossless splitting of firmware memory descriptors around live reservations.
//!
//! This is an intermediate inventory, not an RDR producer. The base entries
//! preserve raw firmware attributes and do not infer ownership, access rights,
//! or post-ExitBootServices reclamation. An optional bounded stream derives
//! effective x86 cache-policy segments from a validated PAT/MTRR snapshot.

use crate::memory_map::{
    MAX_MEMORY_REGIONS, MAX_TRANSITION_RESERVATIONS, MemoryMapSnapshot, MemoryRegion,
    MemoryRegionKind, TransitionMemoryPlan,
};
use crate::paging::{EffectiveCachePolicySegments, MtrrSnapshot};

pub const CLASS_UNKNOWN: u16 = 0;
pub const CLASS_USABLE_RAM: u16 = 1;
pub const CLASS_RESERVED_RAM: u16 = 2;
pub const CLASS_BOOT_ALLOCATION: u16 = 3;
pub const CLASS_FIRMWARE_OWNED: u16 = 4;
pub const CLASS_PERSISTENT_MEMORY: u16 = 5;
pub const CLASS_DEVICE_MEMORY: u16 = 6;
pub const CLASS_UNUSABLE: u16 = 7;
pub const CLASS_SPECIAL_PURPOSE: u16 = 8;

/// At most two extra fragments are introduced by each non-overlapping
/// reservation (one free prefix and one reserved fragment).
pub const MAX_MEMORY_INVENTORY_ENTRIES: usize =
    MAX_MEMORY_REGIONS + (MAX_TRANSITION_RESERVATIONS * 2);

/// Builds conservative MRID coverage scopes from the exact firmware descriptors.
///
/// Each scope is bounded to one descriptor, never bridges firmware-map gaps,
/// and is marked PARTIAL: a UEFI memory map alone does not prove completeness
/// for every resource class or every possible physical address. Unreported
/// ranges remain unavailable under the MRID's UNAVAILABLE policy.
pub fn build_mrid_coverage(
    map: &MemoryMapSnapshot,
    out: &mut [crate::ubs::mrid::CoverageEntry],
) -> Result<usize, MemoryInventoryError> {
    if map.len() > MAX_MEMORY_REGIONS {
        return Err(MemoryInventoryError::TooManyRegions);
    }
    if out.len() < map.len() {
        return Err(MemoryInventoryError::CoverageOutputTooSmall);
    }
    let mut previous_end = None;
    for (index, output) in out.iter_mut().take(map.len()).enumerate() {
        let region = map
            .region(index)
            .ok_or(MemoryInventoryError::PartitionMismatch)?;
        let end = region
            .physical_end()
            .ok_or(MemoryInventoryError::AddressOverflow)?;
        if region.length == 0 || previous_end.is_some_and(|prior| region.physical_start < prior) {
            return Err(MemoryInventoryError::PartitionMismatch);
        }
        *output = crate::ubs::mrid::CoverageEntry {
            address_space_id: 1, // SYSTEM_PHYSICAL
            coverage_kind: 2,    // BOUNDED_RANGE
            completeness: 2,     // PARTIAL: firmware map is not a universal inventory proof
            provenance_kind: 1,  // FIRMWARE_REPORTED
            scope_base: region.physical_start,
            scope_length: region.length,
            provenance_source_id: 0,
        };
        previous_end = Some(end);
    }
    Ok(map.len())
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct MemoryInventoryEntry {
    /// Fragment of the original firmware descriptor; attributes are unchanged.
    pub region: MemoryRegion,
    /// Candidate ABI 1.0 classification registry value.
    pub classification: u16,
    /// Only unreserved conventional RAM is an allocator candidate.
    pub allocator_candidate: bool,
    /// This exact fragment is covered by a live transition reservation.
    pub reserved_by_loader: bool,
    /// Exact reservation-ledger category; `None` means firmware inventory only.
    pub reservation_kind: Option<crate::memory_map::ReservationKind>,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum MemoryInventoryError {
    TooManyRegions,
    InvalidReservation,
    AddressOverflow,
    CapacityExceeded,
    PartitionMismatch,
    ClassificationMismatch,
    ReservationMismatch,
    CoverageOutputTooSmall,
    CachePolicyUnavailable,
    CoverageMismatch,
}

#[derive(Debug)]
pub struct MemoryInventory {
    entries: [Option<MemoryInventoryEntry>; MAX_MEMORY_INVENTORY_ENTRIES],
    count: usize,
}

impl MemoryInventory {
    pub fn build(
        map: &MemoryMapSnapshot,
        reservations: &TransitionMemoryPlan,
    ) -> Result<Self, MemoryInventoryError> {
        if map.len() > MAX_MEMORY_REGIONS {
            return Err(MemoryInventoryError::TooManyRegions);
        }

        // Validate the complete ledger before emitting any fragment. A stale
        // reservation must never silently disappear from the inventory.
        for reservation_index in 0..reservations.len() {
            let reservation = reservations
                .reservation(reservation_index)
                .ok_or(MemoryInventoryError::InvalidReservation)?;
            if reservation.length == 0
                || reservation.physical_start % crate::memory_map::PAGE_SIZE != 0
                || reservation.length % crate::memory_map::PAGE_SIZE != 0
            {
                return Err(MemoryInventoryError::InvalidReservation);
            }
            let end = reservation
                .physical_start
                .checked_add(reservation.length)
                .ok_or(MemoryInventoryError::AddressOverflow)?;
            let containing = (0..map.len())
                .filter(|&i| {
                    map.region(i).is_some_and(|r| {
                        r.physical_start <= reservation.physical_start
                            && r.physical_end().is_some_and(|re| end <= re)
                    })
                })
                .count();
            if containing != 1 {
                return Err(MemoryInventoryError::InvalidReservation);
            }
        }

        let mut inventory = Self {
            entries: [None; MAX_MEMORY_INVENTORY_ENTRIES],
            count: 0,
        };

        for index in 0..map.len() {
            let original = map
                .region(index)
                .ok_or(MemoryInventoryError::TooManyRegions)?;
            let region_end = original
                .physical_end()
                .ok_or(MemoryInventoryError::AddressOverflow)?;
            let mut cursor = original.physical_start;

            loop {
                // Find the lowest reservation start at or after cursor that
                // intersects this descriptor. Ledger order is intentionally
                // irrelevant.
                let mut next: Option<(u64, u64, crate::memory_map::ReservationKind)> = None;
                for reservation_index in 0..reservations.len() {
                    let r = reservations
                        .reservation(reservation_index)
                        .ok_or(MemoryInventoryError::InvalidReservation)?;
                    let r_end = r
                        .physical_start
                        .checked_add(r.length)
                        .ok_or(MemoryInventoryError::AddressOverflow)?;
                    if r.physical_start >= cursor
                        && r.physical_start < region_end
                        && next.is_none_or(|(start, _, _)| r.physical_start < start)
                    {
                        next = Some((r.physical_start, r_end, r.kind));
                    }
                }

                let Some((reserved_start, reserved_end, reservation_kind)) = next else {
                    if cursor < region_end {
                        inventory.push_fragment(original, cursor, region_end, None)?;
                    }
                    break;
                };

                if reserved_start > cursor {
                    inventory.push_fragment(original, cursor, reserved_start, None)?;
                }
                inventory.push_fragment(
                    original,
                    reserved_start,
                    reserved_end,
                    Some(reservation_kind),
                )?;
                cursor = reserved_end;
            }
        }

        Ok(inventory)
    }

    fn push_fragment(
        &mut self,
        original: MemoryRegion,
        start: u64,
        end: u64,
        reservation_kind: Option<crate::memory_map::ReservationKind>,
    ) -> Result<(), MemoryInventoryError> {
        if start >= end || self.count == MAX_MEMORY_INVENTORY_ENTRIES {
            return Err(MemoryInventoryError::CapacityExceeded);
        }
        let region = MemoryRegion {
            physical_start: start,
            length: end
                .checked_sub(start)
                .ok_or(MemoryInventoryError::AddressOverflow)?,
            kind: original.kind,
            attributes: original.attributes,
        };
        let reserved = reservation_kind.is_some();
        let classification = if reserved {
            CLASS_BOOT_ALLOCATION
        } else {
            classify_region(original.kind)
        };
        let allocator_candidate = !reserved && original.kind == MemoryRegionKind::Conventional;
        self.entries[self.count] = Some(MemoryInventoryEntry {
            region,
            classification,
            allocator_candidate,
            reserved_by_loader: reserved,
            reservation_kind,
        });
        self.count += 1;
        Ok(())
    }

    /// Revalidates the inventory as an exact, ordered partition of the source
    /// firmware map. Every original descriptor must be represented without
    /// gaps, overlaps, attribute loss, or invented bytes; reservation flags
    /// must match the authoritative transition ledger exactly.
    pub fn validate_against(
        &self,
        map: &MemoryMapSnapshot,
        reservations: &TransitionMemoryPlan,
    ) -> Result<(), MemoryInventoryError> {
        if map.len() > MAX_MEMORY_REGIONS {
            return Err(MemoryInventoryError::TooManyRegions);
        }
        let mut entry_index = 0usize;
        for region_index in 0..map.len() {
            let original = map
                .region(region_index)
                .ok_or(MemoryInventoryError::PartitionMismatch)?;
            let original_end = original
                .physical_end()
                .ok_or(MemoryInventoryError::AddressOverflow)?;
            let mut cursor = original.physical_start;
            while cursor < original_end {
                let entry = self
                    .entry(entry_index)
                    .ok_or(MemoryInventoryError::PartitionMismatch)?;
                let fragment = entry.region;
                if fragment.physical_start != cursor
                    || fragment.length == 0
                    || fragment.kind != original.kind
                    || fragment.attributes != original.attributes
                {
                    return Err(MemoryInventoryError::PartitionMismatch);
                }
                let fragment_end = fragment
                    .physical_end()
                    .ok_or(MemoryInventoryError::AddressOverflow)?;
                if fragment_end > original_end {
                    return Err(MemoryInventoryError::PartitionMismatch);
                }

                let mut matched_reservation = None;
                for index in 0..reservations.len() {
                    let reservation = reservations
                        .reservation(index)
                        .ok_or(MemoryInventoryError::InvalidReservation)?;
                    let reservation_end = reservation
                        .physical_start
                        .checked_add(reservation.length)
                        .ok_or(MemoryInventoryError::AddressOverflow)?;
                    if fragment.physical_start >= reservation.physical_start
                        && fragment_end <= reservation_end
                    {
                        if matched_reservation.is_some() {
                            return Err(MemoryInventoryError::ReservationMismatch);
                        }
                        matched_reservation = Some(reservation.kind);
                    } else if fragment.physical_start < reservation_end
                        && reservation.physical_start < fragment_end
                    {
                        return Err(MemoryInventoryError::ReservationMismatch);
                    }
                }
                let reserved = matched_reservation.is_some();
                if entry.reserved_by_loader != reserved
                    || entry.reservation_kind != matched_reservation
                {
                    return Err(MemoryInventoryError::ReservationMismatch);
                }
                let expected_class = if reserved {
                    CLASS_BOOT_ALLOCATION
                } else {
                    classify_region(original.kind)
                };
                let expected_candidate =
                    !reserved && original.kind == MemoryRegionKind::Conventional;
                if entry.classification != expected_class
                    || entry.allocator_candidate != expected_candidate
                {
                    return Err(MemoryInventoryError::ClassificationMismatch);
                }
                cursor = fragment_end;
                entry_index += 1;
            }
        }
        if entry_index != self.count || self.entries[entry_index..].iter().any(Option::is_some) {
            return Err(MemoryInventoryError::PartitionMismatch);
        }
        Ok(())
    }

    pub const fn len(&self) -> usize {
        self.count
    }
    pub const fn is_empty(&self) -> bool {
        self.count == 0
    }

    pub fn entry(&self, index: usize) -> Option<MemoryInventoryEntry> {
        self.entries.get(index).copied().flatten()
    }

    /// Emits RDR records only for unreserved conventional RAM. Other firmware
    /// classes and loader reservations are deliberately omitted: their owner,
    /// lifetime, and access contracts need resource-specific evidence that the
    /// generic firmware descriptor does not provide.
    ///
    /// The caller supplies non-zero starting IDs from its global RDR ID
    /// allocator. Each emitted record is critical and carries exactly one
    /// effective CACHE_POLICY TLV. Records are concatenated in `out`.
    #[allow(clippy::too_many_arguments)] // Keep the caller-supplied wire IDs and cache inputs explicit.
    pub fn encode_conventional_ram_rdrs(
        &self,
        snapshot: &MtrrSnapshot,
        pat_msr: u64,
        pat_index: u8,
        coverage: &[crate::ubs::mrid::CoverageEntry],
        first_instance_id: u32,
        first_resource_id: u64,
        out: &mut [u8],
    ) -> Result<EncodedRdrBatch, MemoryInventoryError> {
        if first_instance_id == 0 || first_resource_id == 0 {
            return Err(MemoryInventoryError::InvalidReservation);
        }
        crate::ubs::mrid::validate_coverage_entries(coverage)
            .map_err(|_| MemoryInventoryError::CoverageMismatch)?;
        let mut offset = 0usize;
        let mut count = 0usize;
        // Filter before touching MTRR state: device, firmware, and special
        // descriptors are not candidates for this intentionally narrow producer.
        for entry_index in 0..self.count {
            let entry = self
                .entry(entry_index)
                .ok_or(MemoryInventoryError::PartitionMismatch)?;
            if !entry.allocator_candidate || entry.region.kind != MemoryRegionKind::Conventional {
                continue;
            }
            let segments = EffectiveCachePolicySegments::new(
                snapshot,
                entry.region.physical_start,
                entry.region.length,
                pat_msr,
                pat_index,
            )
            .ok_or(MemoryInventoryError::CachePolicyUnavailable)?;
            for segment in segments {
                let segment = segment.map_err(|_| MemoryInventoryError::CachePolicyUnavailable)?;
                let ordinal =
                    u32::try_from(count).map_err(|_| MemoryInventoryError::CapacityExceeded)?;
                let instance_id = first_instance_id
                    .checked_add(ordinal)
                    .ok_or(MemoryInventoryError::CapacityExceeded)?;
                let resource_id = first_resource_id
                    .checked_add(count as u64)
                    .ok_or(MemoryInventoryError::CapacityExceeded)?;
                let mut attributes = [0u8; 16];
                crate::ubs::rdr::encode_x86_cache_policy_attribute(
                    segment.memory_type,
                    &mut attributes,
                )
                .map_err(|_| MemoryInventoryError::CachePolicyUnavailable)?;
                let resource = crate::ubs::rdr::ResourceDescription {
                    instance_id,
                    critical: true,
                    resource_id,
                    resource_kind: 1,    // MEMORY
                    locator_kind: 1,     // ADDRESS_RANGE
                    address_space_id: 1, // SYSTEM_PHYSICAL
                    unit_id: 1,          // BYTE
                    locator_base: segment.base,
                    locator_length: segment.length,
                    classification: CLASS_USABLE_RAM,
                    ownership_state: 2, // TRANSFERRED_TO_KERNEL
                    access_flags: 0x1b, // READ | WRITE | MAP | ALLOCATE
                    sharing_policy: 0,  // EXCLUSIVE
                    lifetime_class: 2,  // KERNEL_LIFETIME
                    release_event: 0,
                    owner_kind: 5, // KERNEL; owner_id 0 = current CHP consumer
                    owner_id: 0,
                    consumer_scope_id: 0,
                    resource_flags: 1, // CONTIGUOUS
                    alignment: crate::memory_map::PAGE_SIZE,
                    granularity: crate::memory_map::PAGE_SIZE,
                    attributes: &attributes,
                    relationships: &[],
                };
                crate::ubs::rdr::validate_coverage(&resource, coverage)
                    .map_err(|_| MemoryInventoryError::CoverageMismatch)?;
                let remaining = out
                    .get_mut(offset..)
                    .ok_or(MemoryInventoryError::CapacityExceeded)?;
                let written = resource
                    .encode(remaining)
                    .map_err(|_| MemoryInventoryError::CapacityExceeded)?;
                offset = offset
                    .checked_add(written)
                    .ok_or(MemoryInventoryError::CapacityExceeded)?;
                count += 1;
            }
        }
        Ok(EncodedRdrBatch {
            records: count,
            bytes: offset,
        })
    }

    /// Streams memory-inventory fragments split at effective cache-type
    /// transitions. The iterator is allocation-free and preserves all
    /// classification/reservation metadata on every resulting fragment.
    pub fn cache_policy_segments<'a>(
        &'a self,
        snapshot: &'a MtrrSnapshot,
        pat_msr: u64,
        pat_index: u8,
    ) -> MemoryInventoryCacheSegments<'a> {
        MemoryInventoryCacheSegments {
            inventory: self,
            snapshot,
            pat_msr,
            pat_index,
            next_entry: 0,
            current_entry: None,
            current_segments: None,
            failed: false,
        }
    }

    pub fn allocatable_bytes(&self) -> u64 {
        self.entries[..self.count]
            .iter()
            .flatten()
            .filter(|entry| entry.allocator_candidate)
            .fold(0u64, |total, entry| {
                total.saturating_add(entry.region.length)
            })
    }
}

/// Result of a bounded concatenated RDR emission operation.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct EncodedRdrBatch {
    pub records: usize,
    pub bytes: usize,
}

/// One memory-inventory fragment with a uniform effective x86 cache type.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct MemoryInventoryCacheSegment {
    pub region: MemoryRegion,
    pub classification: u16,
    pub allocator_candidate: bool,
    pub reserved_by_loader: bool,
    pub reservation_kind: Option<crate::memory_map::ReservationKind>,
    pub effective_memory_type: u8,
}

/// Allocation-free adapter from firmware inventory entries to cache-policy
/// segments suitable for subsequent RDR construction.
pub struct MemoryInventoryCacheSegments<'a> {
    inventory: &'a MemoryInventory,
    snapshot: &'a MtrrSnapshot,
    pat_msr: u64,
    pat_index: u8,
    next_entry: usize,
    current_entry: Option<MemoryInventoryEntry>,
    current_segments: Option<EffectiveCachePolicySegments<'a>>,
    failed: bool,
}

impl Iterator for MemoryInventoryCacheSegments<'_> {
    type Item = Result<MemoryInventoryCacheSegment, MemoryInventoryError>;

    fn next(&mut self) -> Option<Self::Item> {
        if self.failed {
            return None;
        }
        loop {
            if let Some(segments) = self.current_segments.as_mut() {
                match segments.next() {
                    Some(Ok(segment)) => {
                        let entry = self.current_entry?;
                        let mut region = entry.region;
                        region.physical_start = segment.base;
                        region.length = segment.length;
                        return Some(Ok(MemoryInventoryCacheSegment {
                            region,
                            classification: entry.classification,
                            allocator_candidate: entry.allocator_candidate,
                            reserved_by_loader: entry.reserved_by_loader,
                            reservation_kind: entry.reservation_kind,
                            effective_memory_type: segment.memory_type,
                        }));
                    }
                    Some(Err(_)) => {
                        self.failed = true;
                        return Some(Err(MemoryInventoryError::CachePolicyUnavailable));
                    }
                    None => {
                        self.current_segments = None;
                        self.current_entry = None;
                    }
                }
            }

            if self.next_entry >= self.inventory.len() {
                return None;
            }
            let entry = self.inventory.entry(self.next_entry)?;
            self.next_entry += 1;
            let segments = match EffectiveCachePolicySegments::new(
                self.snapshot,
                entry.region.physical_start,
                entry.region.length,
                self.pat_msr,
                self.pat_index,
            ) {
                Some(value) => value,
                None => {
                    self.failed = true;
                    return Some(Err(MemoryInventoryError::CachePolicyUnavailable));
                }
            };
            self.current_entry = Some(entry);
            self.current_segments = Some(segments);
        }
    }
}

fn classify_region(kind: MemoryRegionKind) -> u16 {
    match kind {
        MemoryRegionKind::Conventional => CLASS_USABLE_RAM,
        MemoryRegionKind::LoaderCode | MemoryRegionKind::LoaderData => CLASS_BOOT_ALLOCATION,
        MemoryRegionKind::BootServicesCode
        | MemoryRegionKind::BootServicesData
        | MemoryRegionKind::RuntimeServicesCode
        | MemoryRegionKind::RuntimeServicesData => CLASS_FIRMWARE_OWNED,
        MemoryRegionKind::AcpiReclaim | MemoryRegionKind::AcpiNvs => CLASS_RESERVED_RAM,
        MemoryRegionKind::Persistent => CLASS_PERSISTENT_MEMORY,
        MemoryRegionKind::Mmio => CLASS_DEVICE_MEMORY,
        MemoryRegionKind::Unusable => CLASS_UNUSABLE,
        MemoryRegionKind::Reserved
        | MemoryRegionKind::MmioPortSpace
        | MemoryRegionKind::PalCode
        | MemoryRegionKind::Unaccepted => CLASS_SPECIAL_PURPOSE,
        MemoryRegionKind::Unknown(_) => CLASS_UNKNOWN,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::memory_map::{MemoryRegion, PAGE_SIZE, ReservationKind, TransitionMemoryPlan};

    fn map(regions: &[MemoryRegion]) -> MemoryMapSnapshot {
        let mut slots = [None; MAX_MEMORY_REGIONS];
        for (index, region) in regions.iter().copied().enumerate() {
            slots[index] = Some(region);
        }
        MemoryMapSnapshot {
            regions: slots,
            count: regions.len(),
            descriptor_size: 40,
            descriptor_version: 1,
        }
    }

    fn region(start: u64, pages: u64, kind: MemoryRegionKind) -> MemoryRegion {
        MemoryRegion {
            physical_start: start,
            length: pages * PAGE_SIZE,
            kind,
            attributes: 0x8000_0000_0000_0008,
        }
    }

    #[test]
    fn emits_conventional_ram_as_critical_rdr_records_with_effective_cache_policy() {
        let snapshot = map(&[region(0x1000, 2, MemoryRegionKind::Conventional)]);
        let reservations = TransitionMemoryPlan::new();
        let inventory = MemoryInventory::build(&snapshot, &reservations).unwrap();
        let coverage = [crate::ubs::mrid::CoverageEntry {
            address_space_id: 1,
            coverage_kind: 2,
            completeness: 2,
            provenance_kind: 1,
            scope_base: 0x1000,
            scope_length: 2 * PAGE_SIZE,
            provenance_source_id: 0,
        }; 1];
        crate::ubs::mrid::validate_coverage_entries(&coverage).unwrap();
        let mtrr = MtrrSnapshot {
            capabilities: crate::paging::MtrrCapabilities {
                variable_count: 0,
                fixed_supported: false,
                write_combining_supported: false,
                smrr_supported: false,
            },
            enabled: true,
            default_memory_type: 6,
            physical_address_bits: 36,
            fixed_ranges_enabled: false,
            variable_ranges: [None; crate::paging::MAX_VARIABLE_MTRRS],
            fixed_types: [0; 88],
        };
        let pat = 0x0007_0406_0007_0406;
        let mut output = [0u8; 512];
        let batch = inventory
            .encode_conventional_ram_rdrs(&mtrr, pat, 0, &coverage, 10, 0x100, &mut output)
            .unwrap();
        assert_eq!(batch.records, 1);
        assert_eq!(batch.bytes, crate::ubs::rdr::RDR_FIXED_RECORD_SIZE + 16);
        assert_eq!(
            u32::from_le_bytes(output[0..4].try_into().unwrap()),
            crate::ubs::rdr::RDR_TYPE_ID
        );
        assert_eq!(u32::from_le_bytes(output[16..20].try_into().unwrap()), 10);
        assert_eq!(
            u64::from_le_bytes(output[24..32].try_into().unwrap()),
            0x100
        );
        assert_eq!(
            u64::from_le_bytes(output[40..48].try_into().unwrap()),
            0x1000
        );
        assert_eq!(
            u64::from_le_bytes(output[48..56].try_into().unwrap()),
            2 * PAGE_SIZE
        );
        assert_eq!(
            u16::from_le_bytes(output[136 + 8..136 + 10].try_into().unwrap()),
            5
        ); // WB
        let mut parsed = [None; 1];
        assert_eq!(
            crate::ubs::record::parse_record_stream(&output[..batch.bytes], 1, &mut parsed)
                .unwrap(),
            1
        );
        let decoded = crate::ubs::rdr::decode_record(parsed[0].unwrap()).unwrap();
        crate::ubs::rdr::validate_x86_memory_cache_policy(&decoded).unwrap();
    }

    #[test]
    fn streams_cache_uniform_inventory_fragments_without_allocation() {
        let snapshot = map(&[region(0x1000, 4, MemoryRegionKind::Conventional)]);
        let reservations = TransitionMemoryPlan::new();
        let inventory = MemoryInventory::build(&snapshot, &reservations).unwrap();
        let mut variable_ranges = [None; crate::paging::MAX_VARIABLE_MTRRS];
        variable_ranges[0] = Some(crate::paging::VariableMtrrRange {
            base: 0x2000,
            length: PAGE_SIZE,
            memory_type: 4,
        });
        let mtrr = MtrrSnapshot {
            capabilities: crate::paging::MtrrCapabilities {
                variable_count: 1,
                fixed_supported: false,
                write_combining_supported: false,
                smrr_supported: false,
            },
            enabled: true,
            default_memory_type: 6,
            physical_address_bits: 36,
            fixed_ranges_enabled: false,
            variable_ranges,
            fixed_types: [0; 88],
        };
        let pat = 0x0007_0406_0007_0406;
        let mut segments = inventory.cache_policy_segments(&mtrr, pat, 0);
        let first = segments.next().unwrap().unwrap();
        let second = segments.next().unwrap().unwrap();
        let third = segments.next().unwrap().unwrap();
        assert_eq!(
            (
                first.region.physical_start,
                first.region.length,
                first.effective_memory_type
            ),
            (0x1000, PAGE_SIZE, 6)
        );
        assert_eq!(
            (
                second.region.physical_start,
                second.region.length,
                second.effective_memory_type
            ),
            (0x2000, PAGE_SIZE, 4)
        );
        assert_eq!(
            (
                third.region.physical_start,
                third.region.length,
                third.effective_memory_type
            ),
            (0x3000, 2 * PAGE_SIZE, 6)
        );
        assert_eq!(first.classification, CLASS_USABLE_RAM);
        assert!(first.allocator_candidate);
        assert_eq!(segments.next(), None);
    }

    #[test]
    fn creates_bounded_partial_firmware_coverage_without_bridging_gaps() {
        let snapshot = map(&[
            region(0x100000, 2, MemoryRegionKind::Conventional),
            region(0x200000, 1, MemoryRegionKind::Mmio),
        ]);
        let mut coverage = [crate::ubs::mrid::CoverageEntry {
            address_space_id: 0,
            coverage_kind: 0,
            completeness: 0,
            provenance_kind: 0,
            scope_base: 0,
            scope_length: 0,
            provenance_source_id: 0,
        }; 2];
        assert_eq!(build_mrid_coverage(&snapshot, &mut coverage), Ok(2));
        assert_eq!(coverage[0].address_space_id, 1);
        assert_eq!(coverage[0].coverage_kind, 2);
        assert_eq!(coverage[0].completeness, 2);
        assert_eq!(coverage[0].provenance_kind, 1);
        assert_eq!(
            (coverage[0].scope_base, coverage[0].scope_length),
            (0x100000, 2 * PAGE_SIZE)
        );
        assert_eq!(
            (coverage[1].scope_base, coverage[1].scope_length),
            (0x200000, PAGE_SIZE)
        );
        assert_eq!(coverage[1].scope_base, 0x200000);

        // The producer-derived scopes must pass the actual MRID wire encoder,
        // not merely look plausible as an in-memory array.
        let mrid = crate::ubs::mrid::MemoryResourceInventory {
            instance_id: 1,
            classification_registry_id: 1,
            classification_registry_version: 1,
            unreported_range_policy: 1,
            unreported_policy_contract_id: 0,
            coverage: &coverage,
        };
        let mut wire = [0u8; 64 + 2 * crate::ubs::mrid::MRID_COVERAGE_ENTRY_SIZE];
        assert_eq!(mrid.encode(&mut wire), Ok(wire.len()));
    }

    #[test]
    fn mrid_coverage_requires_capacity_for_every_firmware_descriptor() {
        let snapshot = map(&[region(0x100000, 1, MemoryRegionKind::Conventional)]);
        let mut coverage = [];
        assert_eq!(
            build_mrid_coverage(&snapshot, &mut coverage),
            Err(MemoryInventoryError::CoverageOutputTooSmall),
        );
    }

    #[test]
    fn conventional_descriptor_is_split_around_reservation() {
        let snapshot = map(&[region(0x100000, 8, MemoryRegionKind::LoaderData)]);
        let mut reservations = TransitionMemoryPlan::new();
        reservations
            .reserve(&snapshot, ReservationKind::Other, 0x102000, 2 * PAGE_SIZE)
            .unwrap();
        let inventory = MemoryInventory::build(&snapshot, &reservations).unwrap();
        assert_eq!(inventory.len(), 3);
        let before = inventory.entry(0).unwrap();
        let reserved = inventory.entry(1).unwrap();
        let after = inventory.entry(2).unwrap();
        assert_eq!(
            (before.region.physical_start, before.region.length),
            (0x100000, 2 * PAGE_SIZE)
        );
        assert_eq!(
            (reserved.region.physical_start, reserved.region.length),
            (0x102000, 2 * PAGE_SIZE)
        );
        assert_eq!(
            (after.region.physical_start, after.region.length),
            (0x104000, 4 * PAGE_SIZE)
        );
        assert!(!before.allocator_candidate && !after.allocator_candidate);
        assert!(!reserved.allocator_candidate && reserved.reserved_by_loader);
        assert_eq!(reserved.classification, CLASS_BOOT_ALLOCATION);
        assert_eq!(reserved.reservation_kind, Some(ReservationKind::Other));
        assert_eq!(before.reservation_kind, None);
        assert_eq!(after.reservation_kind, None);
        assert_eq!(inventory.allocatable_bytes(), 0);
        assert!(inventory.entry(0).unwrap().region.attributes == 0x8000_0000_0000_0008);
    }

    #[test]
    fn multiple_reservations_are_sorted_and_split_without_gaps_or_overlap() {
        let snapshot = map(&[region(0x100000, 10, MemoryRegionKind::LoaderData)]);
        let mut reservations = TransitionMemoryPlan::new();
        reservations
            .reserve(&snapshot, ReservationKind::Other, 0x106000, PAGE_SIZE)
            .unwrap();
        reservations
            .reserve(&snapshot, ReservationKind::Other, 0x102000, PAGE_SIZE)
            .unwrap();
        let inventory = MemoryInventory::build(&snapshot, &reservations).unwrap();
        assert_eq!(inventory.len(), 5);
        let expected = [
            (0x100000, 2),
            (0x102000, 1),
            (0x103000, 3),
            (0x106000, 1),
            (0x107000, 3),
        ];
        for (i, (start, pages)) in expected.into_iter().enumerate() {
            let entry = inventory.entry(i).unwrap();
            assert_eq!(entry.region.physical_start, start);
            assert_eq!(entry.region.length, pages * PAGE_SIZE);
        }
    }

    #[test]
    fn firmware_and_device_memory_are_never_allocator_candidates() {
        let snapshot = map(&[
            region(0x100000, 1, MemoryRegionKind::BootServicesData),
            region(0x200000, 1, MemoryRegionKind::RuntimeServicesData),
            region(0x300000, 1, MemoryRegionKind::Mmio),
            region(0x400000, 1, MemoryRegionKind::AcpiReclaim),
            region(0x500000, 1, MemoryRegionKind::Persistent),
        ]);
        let inventory = MemoryInventory::build(&snapshot, &TransitionMemoryPlan::new()).unwrap();
        assert_eq!(
            inventory.entry(0).unwrap().classification,
            CLASS_FIRMWARE_OWNED
        );
        assert_eq!(
            inventory.entry(1).unwrap().classification,
            CLASS_FIRMWARE_OWNED
        );
        assert_eq!(
            inventory.entry(2).unwrap().classification,
            CLASS_DEVICE_MEMORY
        );
        assert_eq!(
            inventory.entry(3).unwrap().classification,
            CLASS_RESERVED_RAM
        );
        assert_eq!(
            inventory.entry(4).unwrap().classification,
            CLASS_PERSISTENT_MEMORY
        );
        assert_eq!(inventory.allocatable_bytes(), 0);
    }

    #[test]
    fn reservation_in_boot_services_splits_firmware_ownership_only_for_live_fragment() {
        let snapshot = map(&[region(0x200000, 4, MemoryRegionKind::BootServicesData)]);
        let mut reservations = TransitionMemoryPlan::new();
        reservations
            .reserve(&snapshot, ReservationKind::ActiveStack, 0x201000, PAGE_SIZE)
            .unwrap();
        let inventory = MemoryInventory::build(&snapshot, &reservations).unwrap();
        assert_eq!(inventory.len(), 3);
        assert_eq!(
            inventory.entry(0).unwrap().classification,
            CLASS_FIRMWARE_OWNED
        );
        assert_eq!(
            inventory.entry(1).unwrap().classification,
            CLASS_BOOT_ALLOCATION
        );
        assert_eq!(
            inventory.entry(2).unwrap().classification,
            CLASS_FIRMWARE_OWNED
        );
        assert!(!inventory.entry(0).unwrap().reserved_by_loader);
        assert!(inventory.entry(1).unwrap().reserved_by_loader);
        assert_eq!(
            inventory.entry(1).unwrap().reservation_kind,
            Some(ReservationKind::ActiveStack)
        );
        assert_eq!(inventory.entry(0).unwrap().reservation_kind, None);
        assert_eq!(inventory.entry(2).unwrap().reservation_kind, None);
    }

    #[test]
    fn validates_exact_partition_and_rejects_missing_fragments() {
        let snapshot = map(&[
            region(0x100000, 4, MemoryRegionKind::LoaderData),
            region(0x200000, 2, MemoryRegionKind::Conventional),
        ]);
        let mut reservations = TransitionMemoryPlan::new();
        reservations
            .reserve(&snapshot, ReservationKind::Other, 0x101000, PAGE_SIZE)
            .unwrap();
        let mut inventory = MemoryInventory::build(&snapshot, &reservations).unwrap();
        assert_eq!(inventory.validate_against(&snapshot, &reservations), Ok(()));

        inventory.count -= 1;
        assert_eq!(
            inventory.validate_against(&snapshot, &reservations),
            Err(MemoryInventoryError::PartitionMismatch),
        );
    }

    #[test]
    fn rejects_invented_reservation_classification_and_attribute_loss() {
        let snapshot = map(&[region(0x100000, 4, MemoryRegionKind::LoaderData)]);
        let mut reservations = TransitionMemoryPlan::new();
        reservations
            .reserve(&snapshot, ReservationKind::Other, 0x102000, PAGE_SIZE)
            .unwrap();
        let mut inventory = MemoryInventory::build(&snapshot, &reservations).unwrap();

        inventory.entries[1].as_mut().unwrap().reserved_by_loader = false;
        assert_eq!(
            inventory.validate_against(&snapshot, &reservations),
            Err(MemoryInventoryError::ReservationMismatch),
        );

        inventory.entries[1].as_mut().unwrap().reserved_by_loader = true;
        inventory.entries[1].as_mut().unwrap().region.attributes ^= 1;
        assert_eq!(
            inventory.validate_against(&snapshot, &reservations),
            Err(MemoryInventoryError::PartitionMismatch),
        );
    }

    #[test]
    fn stale_reservations_outside_snapshot_are_rejected() {
        let snapshot = map(&[region(0x100000, 2, MemoryRegionKind::LoaderData)]);
        let mut reservations = TransitionMemoryPlan::new();
        reservations
            .reserve(&snapshot, ReservationKind::Other, 0x100000, PAGE_SIZE)
            .unwrap();
        let other = map(&[region(0x300000, 2, MemoryRegionKind::LoaderData)]);
        assert_eq!(
            MemoryInventory::build(&other, &reservations).unwrap_err(),
            MemoryInventoryError::InvalidReservation
        );
    }
}
