//! Explicit, bounded inventory of identity mappings for the x86_64 transition.
//!
//! This is a planning layer only. It does not allocate page tables or activate
//! them. The plan is intentionally incomplete until firmware execution,
//! handoff buffers, and all live loader dependencies are inventoried.

use crate::paging::{PAGE_SIZE, PagePermissions};

// 96 PE sections + up to 32 kernel PT_LOAD segments + transition stacks,
// descriptor tables, and handoff/page-table resources must fit without
// turning a valid, bounded loader image into an artificial capacity failure.
pub const MAX_TRANSITION_MAPPINGS: usize = 256;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum MappingKind {
    KernelText,
    KernelReadOnly,
    KernelData,
    KernelEntryStack,
    ExceptionStack,
    DescriptorTables,
    PageTableArena,
    LoaderCode,
    LoaderData,
    ActiveStack,
    HandoffData,
    Framebuffer,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Mapping {
    pub virtual_start: u64,
    pub physical_start: u64,
    pub length: u64,
    pub permissions: PagePermissions,
    pub kind: MappingKind,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum MappingPlanError {
    EmptyRange,
    UnalignedRange,
    AddressOverflow,
    WritableExecutable,
    InvalidPatIndex,
    NonCanonicalVirtualRange,
    VirtualOverlap,
    PhysicalOverlap,
    TooManyMappings,
    InvalidPhysicalAddressWidth,
    PhysicalAddressOutOfRange,
}

pub struct TransitionMappingPlan {
    entries: [Option<Mapping>; MAX_TRANSITION_MAPPINGS],
    count: usize,
}

impl TransitionMappingPlan {
    pub const fn new() -> Self {
        Self {
            entries: [None; MAX_TRANSITION_MAPPINGS],
            count: 0,
        }
    }

    /// Adds a mapping. Physical aliases are rejected in this initial profile:
    /// the transition map is deliberately identity-linked and one-to-one.
    pub fn add_identity(
        &mut self,
        start: u64,
        length: u64,
        permissions: PagePermissions,
        kind: MappingKind,
    ) -> Result<(), MappingPlanError> {
        if length == 0 {
            return Err(MappingPlanError::EmptyRange);
        }
        if !start.is_multiple_of(PAGE_SIZE) || !length.is_multiple_of(PAGE_SIZE) {
            return Err(MappingPlanError::UnalignedRange);
        }
        if permissions.writable && permissions.executable {
            return Err(MappingPlanError::WritableExecutable);
        }
        if permissions.pat_index > 7 {
            return Err(MappingPlanError::InvalidPatIndex);
        }
        let end = start
            .checked_add(length)
            .ok_or(MappingPlanError::AddressOverflow)?;
        if !canonical(start)
            || !canonical(end - 1)
            || ((start >> 47) & 1) != (((end - 1) >> 47) & 1)
        {
            return Err(MappingPlanError::NonCanonicalVirtualRange);
        }
        if self.count == MAX_TRANSITION_MAPPINGS {
            return Err(MappingPlanError::TooManyMappings);
        }
        for prior in self.entries[..self.count].iter().flatten() {
            let prior_end = prior
                .virtual_start
                .checked_add(prior.length)
                .ok_or(MappingPlanError::AddressOverflow)?;
            if start < prior_end && prior.virtual_start < end {
                return Err(MappingPlanError::VirtualOverlap);
            }
        }
        self.entries[self.count] = Some(Mapping {
            virtual_start: start,
            physical_start: start,
            length,
            permissions,
            kind,
        });
        self.count += 1;
        Ok(())
    }

    /// Verifies every identity-mapped extent against the effective physical
    /// address width reported by the executing processor.
    pub fn validate_physical_address_bits(&self, bits: u8) -> Result<(), MappingPlanError> {
        if !(32..=52).contains(&bits) {
            return Err(MappingPlanError::InvalidPhysicalAddressWidth);
        }
        let maximum = (1u64 << bits) - 1;
        for mapping in self.entries[..self.count].iter().flatten() {
            let end = mapping
                .physical_start
                .checked_add(mapping.length)
                .ok_or(MappingPlanError::AddressOverflow)?;
            if end == 0 || end - 1 > maximum {
                return Err(MappingPlanError::PhysicalAddressOutOfRange);
            }
        }
        Ok(())
    }

    /// Conservative upper bound for a four-level, 4 KiB-only hierarchy.
    ///
    /// Counts table pages independently per mapping, so shared ancestors may
    /// be counted more than once. This intentionally over-allocates rather than
    /// risking an undersized arena. One page is always reserved for the PML4.
    pub fn required_table_pages_upper_bound(&self) -> Result<usize, MappingPlanError> {
        let mut total = 1usize; // PML4 root
        for mapping in self.entries[..self.count].iter().flatten() {
            let start = mapping.virtual_start;
            let length = mapping.length;
            let count_at_granularity = |granularity: u64| -> Result<usize, MappingPlanError> {
                let offset = start & (granularity - 1);
                let span = offset
                    .checked_add(length)
                    .ok_or(MappingPlanError::AddressOverflow)?;
                usize::try_from((span - 1) / granularity + 1)
                    .map_err(|_| MappingPlanError::AddressOverflow)
            };
            // One PT per touched 2 MiB region, one PD per 1 GiB region,
            // and one PDPT per 512 GiB PML4 slot.
            for granularity in [1u64 << 21, 1u64 << 30, 1u64 << 39] {
                total = total
                    .checked_add(count_at_granularity(granularity)?)
                    .ok_or(MappingPlanError::AddressOverflow)?;
            }
        }
        Ok(total)
    }

    /// Upper bound for the page-table arena including the mappings needed
    /// to identity-map the arena itself. The arena's physical alignment within
    /// 2 MiB / 1 GiB / 512 GiB windows is not known before allocation, so each
    /// level uses the worst-case page offset. A monotonic fixed-point iteration
    /// closes the self-hosting size dependency.
    pub fn required_table_pages_with_arena_upper_bound(&self) -> Result<usize, MappingPlanError> {
        let base = self.required_table_pages_upper_bound()?;
        let mut pages = base;
        loop {
            let arena_bytes = (pages as u64)
                .checked_mul(PAGE_SIZE)
                .ok_or(MappingPlanError::AddressOverflow)?;
            let mut arena_tables = 0usize;
            for granularity in [1u64 << 21, 1u64 << 30, 1u64 << 39] {
                // Worst-case offset is granularity - one page, since the
                // arena base is guaranteed page-aligned.
                let span = arena_bytes
                    .checked_add(granularity - PAGE_SIZE)
                    .ok_or(MappingPlanError::AddressOverflow)?;
                let count = usize::try_from((span - 1) / granularity + 1)
                    .map_err(|_| MappingPlanError::AddressOverflow)?;
                arena_tables = arena_tables
                    .checked_add(count)
                    .ok_or(MappingPlanError::AddressOverflow)?;
            }
            let required = base
                .checked_add(arena_tables)
                .ok_or(MappingPlanError::AddressOverflow)?;
            if required <= pages {
                return Ok(pages);
            }
            pages = required;
        }
    }

    /// Applies the validated inventory to the low-level page-table builder.
    /// Caller must ensure NX is enabled and the arena remains identity-mapped.
    pub fn populate(
        &self,
        builder: &mut crate::paging::PageTableBuilder<'_>,
    ) -> Result<(), crate::paging::PagingError> {
        for mapping in self.entries[..self.count].iter().flatten() {
            builder.map_range(
                mapping.virtual_start,
                mapping.physical_start,
                mapping.length,
                mapping.permissions,
            )?;
        }
        Ok(())
    }

    pub const fn len(&self) -> usize {
        self.count
    }
    pub const fn is_empty(&self) -> bool {
        self.count == 0
    }
    pub fn mapping(&self, index: usize) -> Option<Mapping> {
        self.entries.get(index).copied().flatten()
    }
}

impl Default for TransitionMappingPlan {
    fn default() -> Self {
        Self::new()
    }
}

fn canonical(address: u64) -> bool {
    let upper = address >> 48;
    if (address >> 47) & 1 == 0 {
        upper == 0
    } else {
        upper == 0xffff
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn records_identity_mapping_and_permissions() {
        let mut plan = TransitionMappingPlan::new();
        plan.add_identity(
            0x20_0000,
            PAGE_SIZE,
            PagePermissions::READ_EXECUTE,
            MappingKind::KernelText,
        )
        .unwrap();
        let mapping = plan.mapping(0).unwrap();
        assert_eq!(mapping.virtual_start, 0x20_0000);
        assert_eq!(mapping.physical_start, 0x20_0000);
        assert_eq!(mapping.permissions, PagePermissions::READ_EXECUTE);
    }

    #[test]
    fn rejects_writable_executable_and_overlap() {
        let mut plan = TransitionMappingPlan::new();
        assert_eq!(
            plan.add_identity(
                0x20_0000,
                PAGE_SIZE,
                PagePermissions {
                    writable: true,
                    executable: true,
                    pat_index: 0
                },
                MappingKind::KernelText
            ),
            Err(MappingPlanError::WritableExecutable)
        );
        plan.add_identity(
            0x20_0000,
            PAGE_SIZE,
            PagePermissions::READ_ONLY,
            MappingKind::KernelReadOnly,
        )
        .unwrap();
        assert_eq!(
            plan.add_identity(
                0x20_0000,
                PAGE_SIZE,
                PagePermissions::READ_WRITE,
                MappingKind::KernelData
            ),
            Err(MappingPlanError::VirtualOverlap)
        );
    }

    #[test]
    fn rejects_noncanonical_and_unaligned_ranges() {
        let mut plan = TransitionMappingPlan::new();
        assert_eq!(
            plan.add_identity(
                0x0001_0000_0000_0000,
                PAGE_SIZE,
                PagePermissions::READ_ONLY,
                MappingKind::LoaderData
            ),
            Err(MappingPlanError::NonCanonicalVirtualRange)
        );
        assert_eq!(
            plan.add_identity(
                0x20_0001,
                PAGE_SIZE,
                PagePermissions::READ_ONLY,
                MappingKind::LoaderData
            ),
            Err(MappingPlanError::UnalignedRange)
        );
    }
    #[test]
    fn accepts_the_full_bounded_mapping_inventory_and_rejects_overflow() {
        let mut plan = TransitionMappingPlan::new();
        for index in 0..MAX_TRANSITION_MAPPINGS {
            let address = 0x1000_0000 + (index as u64) * PAGE_SIZE;
            plan.add_identity(
                address,
                PAGE_SIZE,
                PagePermissions::READ_ONLY,
                MappingKind::LoaderData,
            )
            .unwrap();
        }
        assert_eq!(plan.len(), MAX_TRANSITION_MAPPINGS);
        let next = 0x1000_0000 + (MAX_TRANSITION_MAPPINGS as u64) * PAGE_SIZE;
        assert_eq!(
            plan.add_identity(
                next,
                PAGE_SIZE,
                PagePermissions::READ_ONLY,
                MappingKind::LoaderData
            ),
            Err(MappingPlanError::TooManyMappings)
        );
    }

    #[test]
    fn validates_physical_width_for_every_mapping() {
        let mut plan = TransitionMappingPlan::new();
        plan.add_identity(
            0x20_0000,
            PAGE_SIZE,
            PagePermissions::READ_ONLY,
            MappingKind::KernelReadOnly,
        )
        .unwrap();
        assert_eq!(plan.validate_physical_address_bits(36), Ok(()));
        assert_eq!(
            plan.validate_physical_address_bits(31),
            Err(MappingPlanError::InvalidPhysicalAddressWidth)
        );
        let mut high = TransitionMappingPlan::new();
        high.add_identity(
            0x1_0000_0000,
            PAGE_SIZE,
            PagePermissions::READ_ONLY,
            MappingKind::KernelReadOnly,
        )
        .unwrap();
        assert_eq!(
            high.validate_physical_address_bits(32),
            Err(MappingPlanError::PhysicalAddressOutOfRange)
        );
    }

    #[test]
    fn computes_safe_table_arena_upper_bound() {
        let mut plan = TransitionMappingPlan::new();
        plan.add_identity(
            0x20_0000,
            0x20_0000,
            PagePermissions::READ_EXECUTE,
            MappingKind::KernelText,
        )
        .unwrap();
        // PML4 + one PDPT + one PD + one PT.
        assert_eq!(plan.required_table_pages_upper_bound(), Ok(4));
    }

    #[test]
    fn arena_upper_bound_includes_its_own_identity_mapping() {
        let mut plan = TransitionMappingPlan::new();
        plan.add_identity(
            0x20_0000,
            0x20_0000,
            PagePermissions::READ_EXECUTE,
            MappingKind::KernelText,
        )
        .unwrap();
        let base = plan.required_table_pages_upper_bound().unwrap();
        let closed = plan.required_table_pages_with_arena_upper_bound().unwrap();
        assert!(closed > base);
        // The result is a fixed point: allocating and mapping this many
        // contiguous pages cannot require another table page at any alignment.
        let arena_bytes = (closed as u64) * PAGE_SIZE;
        let mut extra = 0usize;
        for granularity in [1u64 << 21, 1u64 << 30, 1u64 << 39] {
            extra += ((arena_bytes + granularity - PAGE_SIZE - 1) / granularity + 1) as usize;
        }
        assert!(closed >= base + extra);
    }

    #[test]
    fn populates_low_level_page_table_builder() {
        use crate::paging::{ENTRIES_PER_TABLE, PageTableBuilder};
        #[repr(align(4096))]
        struct Arena([u64; ENTRIES_PER_TABLE * 8]);
        let mut memory = Arena([0; ENTRIES_PER_TABLE * 8]);
        let mut plan = TransitionMappingPlan::new();
        plan.add_identity(
            0x20_0000,
            PAGE_SIZE,
            PagePermissions::READ_EXECUTE,
            MappingKind::KernelText,
        )
        .unwrap();
        let mut builder = PageTableBuilder::new(&mut memory.0, 0x10_0000, true).unwrap();
        plan.populate(&mut builder).unwrap();
        assert_eq!(builder.allocated_table_pages(), 4);
    }
}
