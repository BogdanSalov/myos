//! Validated identity-mapping inventory for the currently executing UEFI PE32+ image.
//!
//! The UEFI Loaded Image protocol supplies the loaded image base and extent.
//! This parser reads the in-memory PE headers and emits page-granular section
//! ranges. It deliberately rejects non-page-aligned sections and W^X sections:
//! the transition mapper must never guess permissions for shared pages.

use crate::paging::{PAGE_SIZE, PagePermissions};
use crate::transition_mapping::{MappingKind, TransitionMappingPlan};

pub const MAX_PE_SECTIONS: usize = 96;
const MAX_IMAGE_SIZE: u64 = 128 * 1024 * 1024;
const IMAGE_SCN_MEM_EXECUTE: u32 = 0x2000_0000;
const IMAGE_SCN_MEM_READ: u32 = 0x4000_0000;
const IMAGE_SCN_MEM_WRITE: u32 = 0x8000_0000;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum LoaderImageError {
    NullBase,
    InvalidImageExtent,
    InvalidDosHeader,
    InvalidPeSignature,
    InvalidOptionalHeader,
    UnsupportedPeFormat,
    InvalidSectionCount,
    InvalidSectionTable,
    InvalidSectionExtent,
    UnalignedSection,
    WritableExecutableSection,
    TooManyMappings,
    AddressOverflow,
    MappingConflict,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct LoaderImageSection {
    pub virtual_start: u64,
    pub length: u64,
    pub permissions: PagePermissions,
    pub kind: MappingKind,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct LoaderImageLayout {
    sections: [Option<LoaderImageSection>; MAX_PE_SECTIONS + 1],
    count: usize,
    pub image_base: u64,
    pub image_size: u64,
}

impl LoaderImageLayout {
    /// Parses the already-loaded PE32+ image, not an on-disk PE file.
    ///
    /// # Safety
    /// The supplied image extent must be readable and owned by the executing
    /// UEFI image for the duration of this call.
    pub unsafe fn parse(image_base: *const u8, image_size: u64) -> Result<Self, LoaderImageError> {
        if image_base.is_null() {
            return Err(LoaderImageError::NullBase);
        }
        if image_size == 0 || image_size > MAX_IMAGE_SIZE || image_size > usize::MAX as u64 {
            return Err(LoaderImageError::InvalidImageExtent);
        }
        let base = image_base as u64;
        if !base.is_multiple_of(PAGE_SIZE) || base.checked_add(image_size).is_none() {
            return Err(LoaderImageError::InvalidImageExtent);
        }
        // SAFETY: guaranteed by the caller; all reads are bounds-checked.
        let bytes = unsafe { core::slice::from_raw_parts(image_base, image_size as usize) };
        if read_u16(bytes, 0)? != 0x5a4d {
            return Err(LoaderImageError::InvalidDosHeader);
        }
        let pe_offset = read_u32(bytes, 0x3c)? as usize;
        if read_u32(bytes, pe_offset)? != 0x0000_4550 {
            return Err(LoaderImageError::InvalidPeSignature);
        }

        let coff = pe_offset
            .checked_add(4)
            .ok_or(LoaderImageError::AddressOverflow)?;
        let section_count = read_u16(bytes, coff + 2)? as usize;
        let optional_size = read_u16(bytes, coff + 16)? as usize;
        if section_count == 0 || section_count > MAX_PE_SECTIONS {
            return Err(LoaderImageError::InvalidSectionCount);
        }
        let optional = coff
            .checked_add(20)
            .ok_or(LoaderImageError::AddressOverflow)?;
        let optional_end = optional
            .checked_add(optional_size)
            .ok_or(LoaderImageError::AddressOverflow)?;
        if optional_end > bytes.len() {
            return Err(LoaderImageError::InvalidOptionalHeader);
        }
        if read_u16(bytes, optional)? != 0x20b {
            return Err(LoaderImageError::UnsupportedPeFormat);
        }
        let size_of_image = read_u32(bytes, optional + 56)? as u64;
        let size_of_headers = read_u32(bytes, optional + 60)? as u64;
        if size_of_image == 0
            || size_of_image > image_size
            || size_of_headers == 0
            || size_of_headers > size_of_image
        {
            return Err(LoaderImageError::InvalidImageExtent);
        }

        let section_table = optional_end;
        let table_bytes = section_count
            .checked_mul(40)
            .ok_or(LoaderImageError::AddressOverflow)?;
        let table_end = section_table
            .checked_add(table_bytes)
            .ok_or(LoaderImageError::AddressOverflow)?;
        if table_end > bytes.len() || table_end as u64 > size_of_headers {
            return Err(LoaderImageError::InvalidSectionTable);
        }

        let mut layout = Self {
            sections: [None; MAX_PE_SECTIONS + 1],
            count: 0,
            image_base: base,
            image_size: size_of_image,
        };
        layout.push(LoaderImageSection {
            virtual_start: base,
            length: align_up(size_of_headers)?,
            permissions: PagePermissions::READ_ONLY,
            kind: MappingKind::LoaderData,
        })?;

        for index in 0..section_count {
            let offset = section_table + index * 40;
            let virtual_size = read_u32(bytes, offset + 8)? as u64;
            let virtual_address = read_u32(bytes, offset + 12)? as u64;
            let raw_size = read_u32(bytes, offset + 16)? as u64;
            let characteristics = read_u32(bytes, offset + 36)?;
            let extent = virtual_size.max(raw_size);
            if extent == 0 {
                continue;
            }
            let end = virtual_address
                .checked_add(extent)
                .ok_or(LoaderImageError::AddressOverflow)?;
            if virtual_address == 0 || end > size_of_image {
                return Err(LoaderImageError::InvalidSectionExtent);
            }
            if !virtual_address.is_multiple_of(PAGE_SIZE) {
                return Err(LoaderImageError::UnalignedSection);
            }
            let length = align_up(extent)?;
            if virtual_address
                .checked_add(length)
                .is_none_or(|v| v > size_of_image)
            {
                return Err(LoaderImageError::InvalidSectionExtent);
            }
            let executable = characteristics & IMAGE_SCN_MEM_EXECUTE != 0;
            let writable = characteristics & IMAGE_SCN_MEM_WRITE != 0;
            let _readable = characteristics & IMAGE_SCN_MEM_READ != 0;
            if executable && writable {
                return Err(LoaderImageError::WritableExecutableSection);
            }
            let (permissions, kind) = if executable {
                (PagePermissions::READ_EXECUTE, MappingKind::LoaderCode)
            } else if writable {
                (PagePermissions::READ_WRITE, MappingKind::LoaderData)
            } else {
                (PagePermissions::READ_ONLY, MappingKind::LoaderData)
            };
            let start = base
                .checked_add(virtual_address)
                .ok_or(LoaderImageError::AddressOverflow)?;
            layout.push(LoaderImageSection {
                virtual_start: start,
                length,
                permissions,
                kind,
            })?;
        }
        Ok(layout)
    }

    fn push(&mut self, section: LoaderImageSection) -> Result<(), LoaderImageError> {
        if self.count == self.sections.len() {
            return Err(LoaderImageError::TooManyMappings);
        }
        let end = section
            .virtual_start
            .checked_add(section.length)
            .ok_or(LoaderImageError::AddressOverflow)?;
        for prior in self.sections[..self.count].iter().flatten() {
            let prior_end = prior
                .virtual_start
                .checked_add(prior.length)
                .ok_or(LoaderImageError::AddressOverflow)?;
            if section.virtual_start < prior_end && prior.virtual_start < end {
                return Err(LoaderImageError::MappingConflict);
            }
        }
        self.sections[self.count] = Some(section);
        self.count += 1;
        Ok(())
    }

    pub const fn len(&self) -> usize {
        self.count
    }
    pub const fn is_empty(&self) -> bool {
        self.count == 0
    }

    pub fn section(&self, index: usize) -> Option<LoaderImageSection> {
        self.sections.get(index).copied().flatten()
    }

    pub fn add_to_transition_plan(
        &self,
        plan: &mut TransitionMappingPlan,
    ) -> Result<(), LoaderImageError> {
        for section in self.sections[..self.count].iter().flatten() {
            plan.add_identity(
                section.virtual_start,
                section.length,
                section.permissions,
                section.kind,
            )
            .map_err(|_| LoaderImageError::MappingConflict)?;
        }
        Ok(())
    }
}

fn align_up(value: u64) -> Result<u64, LoaderImageError> {
    value
        .checked_add(PAGE_SIZE - 1)
        .map(|v| v & !(PAGE_SIZE - 1))
        .ok_or(LoaderImageError::AddressOverflow)
}
fn read_u16(bytes: &[u8], offset: usize) -> Result<u16, LoaderImageError> {
    let end = offset
        .checked_add(2)
        .ok_or(LoaderImageError::AddressOverflow)?;
    let data = bytes
        .get(offset..end)
        .ok_or(LoaderImageError::InvalidOptionalHeader)?;
    Ok(u16::from_le_bytes([data[0], data[1]]))
}
fn read_u32(bytes: &[u8], offset: usize) -> Result<u32, LoaderImageError> {
    let end = offset
        .checked_add(4)
        .ok_or(LoaderImageError::AddressOverflow)?;
    let data = bytes
        .get(offset..end)
        .ok_or(LoaderImageError::InvalidOptionalHeader)?;
    Ok(u32::from_le_bytes([data[0], data[1], data[2], data[3]]))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[repr(align(4096))]
    struct Image([u8; 0x4000]);

    fn minimal_pe() -> Image {
        let mut image = Image([0; 0x4000]);
        let b = &mut image.0;
        b[0..2].copy_from_slice(&0x5a4du16.to_le_bytes());
        b[0x3c..0x40].copy_from_slice(&0x80u32.to_le_bytes());
        b[0x80..0x84].copy_from_slice(&0x0000_4550u32.to_le_bytes());
        let coff = 0x84;
        b[coff + 2..coff + 4].copy_from_slice(&2u16.to_le_bytes());
        b[coff + 16..coff + 18].copy_from_slice(&0xf0u16.to_le_bytes());
        let opt = coff + 20;
        b[opt..opt + 2].copy_from_slice(&0x20bu16.to_le_bytes());
        b[opt + 56..opt + 60].copy_from_slice(&0x4000u32.to_le_bytes());
        b[opt + 60..opt + 64].copy_from_slice(&0x1000u32.to_le_bytes());
        let sh = opt + 0xf0;
        b[sh + 8..sh + 12].copy_from_slice(&0x1000u32.to_le_bytes());
        b[sh + 12..sh + 16].copy_from_slice(&0x1000u32.to_le_bytes());
        b[sh + 36..sh + 40].copy_from_slice(&0x6000_0020u32.to_le_bytes());
        let data = sh + 40;
        b[data + 8..data + 12].copy_from_slice(&0x1000u32.to_le_bytes());
        b[data + 12..data + 16].copy_from_slice(&0x2000u32.to_le_bytes());
        b[data + 36..data + 40].copy_from_slice(&0xc000_0040u32.to_le_bytes());
        image
    }

    #[test]
    fn parses_headers_and_rx_rw_sections() {
        let image = minimal_pe();
        let layout =
            unsafe { LoaderImageLayout::parse(image.0.as_ptr(), image.0.len() as u64) }.unwrap();
        assert_eq!(layout.len(), 3);
        assert_eq!(
            layout.section(0).unwrap().permissions,
            PagePermissions::READ_ONLY
        );
        assert_eq!(
            layout.section(1).unwrap().permissions,
            PagePermissions::READ_EXECUTE
        );
        assert_eq!(
            layout.section(2).unwrap().permissions,
            PagePermissions::READ_WRITE
        );
    }

    #[test]
    fn rejects_writable_executable_sections() {
        let mut image = minimal_pe();
        let section_table = 0x84 + 20 + 0xf0;
        image.0[section_table + 36..section_table + 40]
            .copy_from_slice(&0xe000_0020u32.to_le_bytes());
        assert_eq!(
            unsafe { LoaderImageLayout::parse(image.0.as_ptr(), image.0.len() as u64) },
            Err(LoaderImageError::WritableExecutableSection)
        );
    }

    #[test]
    fn rejects_non_page_aligned_sections() {
        let mut image = minimal_pe();
        let section_table = 0x84 + 20 + 0xf0;
        image.0[section_table + 12..section_table + 16].copy_from_slice(&0x1001u32.to_le_bytes());
        assert_eq!(
            unsafe { LoaderImageLayout::parse(image.0.as_ptr(), image.0.len() as u64) },
            Err(LoaderImageError::UnalignedSection)
        );
    }
}
