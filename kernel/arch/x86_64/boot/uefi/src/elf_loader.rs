//! Strict ELF64 image planning for the first x86_64 kernel loader.
//!
//! This module builds a bounded, relocation-free ET_EXEC load plan and
//! allocates/copies identity-linked PT_LOAD ranges through UEFI Boot Services.
//! It does not create the final page tables or transfer control.
//! The initial loader accepts identity-linked segments only; high-half and
//! position-independent kernels require a later explicit mapping/relocation
//! contract and are rejected here.

use crate::elf::{ElfImage, LoadSegment};
use uefi::Status;
use uefi::boot::{self, AllocateType, MemoryType};

pub const MAX_LOAD_SEGMENTS: usize = 32;
pub const MAX_IMAGE_SPAN: u64 = 64 * 1024 * 1024;
pub const PAGE_SIZE: u64 = 4096;

const PF_W: u32 = 2;
const PF_R: u32 = 4;
const KNOWN_P_FLAGS: u32 = PF_R | PF_W | 1;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum LoadPlanError {
    UnsupportedRelocatableImage,
    TooManySegments,
    UnsupportedProgramHeader,
    InvalidSegmentFlags,
    NonIdentitySegment,
    InvalidPageAlignment,
    OverlappingSegments,
    ImageTooLarge,
    EntryNotInExecutableSegment,
    ArithmeticOverflow,
    DestinationTooSmall,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct PlannedSegment {
    pub file_offset: usize,
    pub file_size: usize,
    pub virtual_address: u64,
    pub physical_address: u64,
    pub memory_size: usize,
    pub flags: u32,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct ElfLoadPlan {
    segments: [Option<PlannedSegment>; MAX_LOAD_SEGMENTS],
    count: usize,
    pub entry: u64,
    pub image_base: u64,
    pub image_end: u64,
}

/// Owns the final physical PT_LOAD allocations while UEFI Boot Services run.
/// Keep this value alive through ExitBootServices. Do not drop it afterwards.
pub struct LoadedKernelImage {
    segments: [Option<AllocatedSegment>; MAX_LOAD_SEGMENTS],
    count: usize,
    pub entry: u64,
}

/// Non-freeing identity for PT_LOAD allocations retained after ExitBootServices.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct RetainedKernelImage {
    segments: [Option<(u64, usize)>; MAX_LOAD_SEGMENTS],
    count: usize,
    pub entry: u64,
}

impl RetainedKernelImage {
    pub const fn segment_count(&self) -> usize {
        self.count
    }

    pub fn allocation_range(&self, index: usize) -> Option<(u64, u64)> {
        let (base, pages) = self.segments.get(index).copied().flatten()?;
        Some((base, (pages as u64).checked_mul(PAGE_SIZE)?))
    }
}

#[derive(Clone, Copy)]
struct AllocatedSegment {
    base: core::ptr::NonNull<u8>,
    pages: usize,
}

impl LoadedKernelImage {
    /// Returns the page-rounded physical allocation backing a loaded PT_LOAD.
    /// This is the exact allocation extent, not merely p_memsz.
    pub fn allocation_range(&self, index: usize) -> Option<(u64, u64)> {
        let segment = self.segments.get(index).copied().flatten()?;
        let start = segment.base.as_ptr() as u64;
        let length = (segment.pages as u64).checked_mul(PAGE_SIZE)?;
        Some((start, length))
    }

    pub const fn segment_count(&self) -> usize {
        self.count
    }

    /// Transfers all PT_LOAD pages to permanent handoff ownership. Dropping
    /// the returned identity never invokes UEFI Boot Services.
    pub fn into_retained(self) -> RetainedKernelImage {
        let mut segments = [None; MAX_LOAD_SEGMENTS];
        for (index, segment) in self.segments[..self.count].iter().flatten().enumerate() {
            segments[index] = Some((segment.base.as_ptr() as u64, segment.pages));
        }
        let retained = RetainedKernelImage {
            segments,
            count: self.count,
            entry: self.entry,
        };
        core::mem::forget(self);
        retained
    }
}

impl Drop for LoadedKernelImage {
    fn drop(&mut self) {
        // Before ExitBootServices, this releases allocations on an aborted
        // load. A successful handoff must retain ownership past EBS instead.
        for segment in self.segments[..self.count].iter().flatten() {
            // SAFETY: each range was allocated by allocate_pages below and
            // remains owned by this object until Drop.
            let _ = unsafe { boot::free_pages(segment.base, segment.pages) };
        }
    }
}

impl ElfLoadPlan {
    pub fn build(image: &ElfImage<'_>) -> Result<Self, LoadPlanError> {
        if image.image_type != 2 {
            // ET_DYN requires a defined relocation model and load bias.
            return Err(LoadPlanError::UnsupportedRelocatableImage);
        }

        let mut plan = Self {
            segments: [None; MAX_LOAD_SEGMENTS],
            count: 0,
            entry: image.entry,
            image_base: u64::MAX,
            image_end: 0,
        };

        for index in 0..image.program_header_count() {
            let Some(segment) = image
                .program_header(index)
                .map_err(|_| LoadPlanError::ArithmeticOverflow)?
            else {
                continue;
            };
            if plan.count == MAX_LOAD_SEGMENTS {
                return Err(LoadPlanError::TooManySegments);
            }
            let planned = validate_segment(segment)?;
            let end = planned
                .virtual_address
                .checked_add(planned.memory_size as u64)
                .ok_or(LoadPlanError::ArithmeticOverflow)?;
            plan.image_base = plan.image_base.min(planned.virtual_address);
            plan.image_end = plan.image_end.max(end);

            for previous in plan.segments[..plan.count].iter().flatten() {
                let previous_end = previous
                    .virtual_address
                    .checked_add(previous.memory_size as u64)
                    .ok_or(LoadPlanError::ArithmeticOverflow)?;
                if planned.virtual_address < previous_end && previous.virtual_address < end {
                    return Err(LoadPlanError::OverlappingSegments);
                }
                let a0 = planned.virtual_address & !(PAGE_SIZE - 1);
                let a1 = end
                    .checked_add(PAGE_SIZE - 1)
                    .ok_or(LoadPlanError::ArithmeticOverflow)?
                    & !(PAGE_SIZE - 1);
                let b0 = previous.virtual_address & !(PAGE_SIZE - 1);
                let b1 = previous_end
                    .checked_add(PAGE_SIZE - 1)
                    .ok_or(LoadPlanError::ArithmeticOverflow)?
                    & !(PAGE_SIZE - 1);
                if a0 < b1 && b0 < a1 {
                    // Separate segments sharing a page cannot receive distinct
                    // page permissions without violating the W^X policy.
                    return Err(LoadPlanError::OverlappingSegments);
                }
            }

            plan.segments[plan.count] = Some(planned);
            plan.count += 1;
        }

        if plan.count == 0 {
            return Err(LoadPlanError::EntryNotInExecutableSegment);
        }
        let span = plan
            .image_end
            .checked_sub(plan.image_base)
            .ok_or(LoadPlanError::ArithmeticOverflow)?;
        if span > MAX_IMAGE_SPAN {
            return Err(LoadPlanError::ImageTooLarge);
        }
        if !plan.segments[..plan.count].iter().flatten().any(|segment| {
            segment.flags & 1 != 0
                && plan.entry >= segment.virtual_address
                && plan.entry < segment.virtual_address + segment.file_size as u64
        }) {
            return Err(LoadPlanError::EntryNotInExecutableSegment);
        }
        Ok(plan)
    }

    /// Allocates every PT_LOAD at its linked physical address and copies its
    /// file bytes, zero-filling the complete memory extent first.
    ///
    /// The initial profile requires identity-linked segments. UEFI x64 starts
    /// with firmware page tables active; this routine does not build or alter
    /// page tables and does not make the image ready for kernel entry.
    pub fn allocate_and_load(&self, source: &[u8]) -> Result<LoadedKernelImage, Status> {
        let mut loaded = LoadedKernelImage {
            segments: [None; MAX_LOAD_SEGMENTS],
            count: 0,
            entry: self.entry,
        };

        for segment in self.segments[..self.count].iter().flatten() {
            let rounded = (segment.memory_size as u64)
                .checked_add(PAGE_SIZE - 1)
                .ok_or(Status::LOAD_ERROR)?
                & !(PAGE_SIZE - 1);
            segment
                .physical_address
                .checked_add(rounded)
                .ok_or(Status::LOAD_ERROR)?;
            let pages = usize::try_from(rounded / PAGE_SIZE).map_err(|_| Status::LOAD_ERROR)?;
            let allocation_len = pages
                .checked_mul(PAGE_SIZE as usize)
                .ok_or(Status::LOAD_ERROR)?;
            if pages == 0 {
                return Err(Status::LOAD_ERROR);
            }

            let allocation = boot::allocate_pages(
                AllocateType::Address(segment.physical_address),
                MemoryType::LOADER_DATA,
                pages,
            )
            .map_err(|_| Status::OUT_OF_RESOURCES)?;

            if allocation.as_ptr() as u64 != segment.physical_address {
                // SAFETY: allocation is the exact range returned above.
                let _ = unsafe { boot::free_pages(allocation, pages) };
                return Err(Status::LOAD_ERROR);
            }

            // Record ownership immediately so every later error path frees
            // this allocation through LoadedKernelImage::drop.
            loaded.segments[loaded.count] = Some(AllocatedSegment {
                base: allocation,
                pages,
            });
            loaded.count += 1;

            // UEFI x64's firmware execution environment maps system memory
            // identity-wise. The allocation is writable LoaderData.
            let destination = unsafe {
                allocation.as_ptr().write_bytes(0, allocation_len);
                core::slice::from_raw_parts_mut(allocation.as_ptr(), allocation_len)
            };

            let source_end = segment
                .file_offset
                .checked_add(segment.file_size)
                .ok_or(Status::LOAD_ERROR)?;
            let source_bytes = source
                .get(segment.file_offset..source_end)
                .ok_or(Status::LOAD_ERROR)?;
            destination[..segment.file_size].copy_from_slice(source_bytes);
        }

        Ok(loaded)
    }

    pub const fn segment_count(&self) -> usize {
        self.count
    }

    pub fn segment(&self, index: usize) -> Option<PlannedSegment> {
        self.segments.get(index).copied().flatten()
    }

    /// Copies the validated image into a caller-provided contiguous staging
    /// window whose first byte represents image_base. The window is zeroed
    /// first, so every PT_LOAD memory tail (and inter-segment gap) is zero.
    /// This is not a physical allocator and does not establish executable
    /// mappings; the caller must provide an appropriately owned destination.
    pub fn materialize(&self, source: &[u8], destination: &mut [u8]) -> Result<(), LoadPlanError> {
        let span = usize::try_from(self.image_end - self.image_base)
            .map_err(|_| LoadPlanError::ArithmeticOverflow)?;
        if destination.len() < span {
            return Err(LoadPlanError::DestinationTooSmall);
        }
        destination[..span].fill(0);

        for segment in self.segments[..self.count].iter().flatten() {
            let destination_offset = usize::try_from(segment.virtual_address - self.image_base)
                .map_err(|_| LoadPlanError::ArithmeticOverflow)?;
            let destination_end = destination_offset
                .checked_add(segment.file_size)
                .ok_or(LoadPlanError::ArithmeticOverflow)?;
            let source_end = segment
                .file_offset
                .checked_add(segment.file_size)
                .ok_or(LoadPlanError::ArithmeticOverflow)?;
            let src = source
                .get(segment.file_offset..source_end)
                .ok_or(LoadPlanError::ArithmeticOverflow)?;
            let dst = destination
                .get_mut(destination_offset..destination_end)
                .ok_or(LoadPlanError::DestinationTooSmall)?;
            dst.copy_from_slice(src);
        }
        Ok(())
    }
}

fn validate_segment(segment: LoadSegment) -> Result<PlannedSegment, LoadPlanError> {
    if segment.flags & !KNOWN_P_FLAGS != 0 || segment.flags & 4 == 0 {
        return Err(LoadPlanError::InvalidSegmentFlags);
    }
    if segment.flags & PF_W != 0 && segment.flags & 1 != 0 {
        return Err(LoadPlanError::InvalidSegmentFlags);
    }
    if segment.virtual_address != segment.physical_address {
        return Err(LoadPlanError::NonIdentitySegment);
    }
    if !segment.virtual_address.is_multiple_of(PAGE_SIZE)
        || segment.alignment < PAGE_SIZE
        || !segment.alignment.is_power_of_two()
    {
        return Err(LoadPlanError::InvalidPageAlignment);
    }
    let memory_size =
        usize::try_from(segment.memory_size).map_err(|_| LoadPlanError::ArithmeticOverflow)?;
    let file_size =
        usize::try_from(segment.file_size).map_err(|_| LoadPlanError::ArithmeticOverflow)?;
    Ok(PlannedSegment {
        file_offset: segment.file_range.start,
        file_size,
        virtual_address: segment.virtual_address,
        physical_address: segment.physical_address,
        memory_size,
        flags: segment.flags,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn fixture(image_type: u16, flags: u32) -> [u8; 120] {
        let mut bytes = [0u8; 120];
        bytes[0..4].copy_from_slice(b"\x7fELF");
        bytes[4] = 2; // ELFCLASS64
        bytes[5] = 1; // ELFDATA2LSB
        bytes[6] = 1; // EV_CURRENT
        bytes[16..18].copy_from_slice(&image_type.to_le_bytes());
        bytes[18..20].copy_from_slice(&0x3eu16.to_le_bytes());
        bytes[20..24].copy_from_slice(&1u32.to_le_bytes());
        bytes[24..32].copy_from_slice(&0x20_0000u64.to_le_bytes());
        bytes[32..40].copy_from_slice(&64u64.to_le_bytes());
        bytes[52..54].copy_from_slice(&64u16.to_le_bytes());
        bytes[54..56].copy_from_slice(&56u16.to_le_bytes());
        bytes[56..58].copy_from_slice(&1u16.to_le_bytes());

        let ph = &mut bytes[64..120];
        ph[0..4].copy_from_slice(&1u32.to_le_bytes()); // PT_LOAD
        ph[4..8].copy_from_slice(&flags.to_le_bytes());
        ph[8..16].copy_from_slice(&0u64.to_le_bytes());
        ph[16..24].copy_from_slice(&0x20_0000u64.to_le_bytes());
        ph[24..32].copy_from_slice(&0x20_0000u64.to_le_bytes());
        ph[32..40].copy_from_slice(&120u64.to_le_bytes());
        ph[40..48].copy_from_slice(&4096u64.to_le_bytes());
        ph[48..56].copy_from_slice(&4096u64.to_le_bytes());
        bytes
    }

    #[test]
    fn rejects_et_dyn_until_relocation_model_is_defined() {
        let bytes = fixture(3, 5);
        let image = ElfImage::parse(&bytes).expect("well-formed ET_DYN");
        assert_eq!(
            ElfLoadPlan::build(&image),
            Err(LoadPlanError::UnsupportedRelocatableImage),
        );
    }

    #[test]
    fn rejects_writable_executable_segment() {
        let bytes = fixture(2, 7);
        let image = ElfImage::parse(&bytes).expect("well-formed ELF");
        assert_eq!(
            ElfLoadPlan::build(&image),
            Err(LoadPlanError::InvalidSegmentFlags),
        );
    }

    #[test]
    fn rejects_entry_in_zero_filled_tail() {
        let mut bytes = fixture(2, 5);
        bytes[24..32].copy_from_slice(&0x20_0100u64.to_le_bytes());
        let image = ElfImage::parse(&bytes).expect("well-formed ELF");
        assert_eq!(
            ElfLoadPlan::build(&image),
            Err(LoadPlanError::EntryNotInExecutableSegment),
        );
    }

    #[test]
    fn materialize_copies_file_bytes_and_zero_fills_bss() {
        let bytes = fixture(2, 5);
        let image = ElfImage::parse(&bytes).expect("well-formed ELF");
        let plan = ElfLoadPlan::build(&image).expect("valid load plan");
        let mut destination = [0xa5u8; 4096];

        plan.materialize(&bytes, &mut destination)
            .expect("materialize");

        assert_eq!(&destination[..bytes.len()], &bytes);
        assert!(destination[bytes.len()..].iter().all(|byte| *byte == 0));
    }

    #[test]
    fn rejects_writable_executable_segment_at_field_level() {
        let segment = LoadSegment {
            file_range: 0..16,
            virtual_address: 0x20_0000,
            physical_address: 0x20_0000,
            file_size: 16,
            memory_size: 4096,
            flags: 7,
            alignment: 4096,
        };
        assert_eq!(
            validate_segment(segment),
            Err(LoadPlanError::InvalidSegmentFlags)
        );
    }

    #[test]
    fn rejects_non_identity_segments() {
        let segment = LoadSegment {
            file_range: 0..16,
            virtual_address: 0xffff_8000_0020_0000,
            physical_address: 0x20_0000,
            file_size: 16,
            memory_size: 4096,
            flags: 5,
            alignment: 4096,
        };
        assert_eq!(
            validate_segment(segment),
            Err(LoadPlanError::NonIdentitySegment)
        );
    }
}
