//! Bounds-checked parser for ELF64 little-endian x86_64 images.
//! This validates the container only; it does not allocate or map segments.

use core::ops::Range;

const ELF_HEADER_SIZE: usize = 64;
const PROGRAM_HEADER_SIZE: usize = 56;
const MAX_PROGRAM_HEADERS: usize = 128;
const ELFCLASS64: u8 = 2;
const ELFDATA2LSB: u8 = 1;
const ET_EXEC: u16 = 2;
const ET_DYN: u16 = 3;
const EM_X86_64: u16 = 0x3e;
const PT_LOAD: u32 = 1;
const PT_DYNAMIC: u32 = 2;
const PT_INTERP: u32 = 3;
const PF_X: u32 = 1;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum ElfError {
    Truncated,
    BadMagic,
    UnsupportedClassOrEndian,
    UnsupportedType,
    WrongMachine,
    InvalidHeader,
    InvalidProgramHeader,
    ArithmeticOverflow,
    EntryNotExecutable,
    NoLoadSegments,
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct LoadSegment {
    pub file_range: Range<usize>,
    pub virtual_address: u64,
    pub physical_address: u64,
    pub file_size: u64,
    pub memory_size: u64,
    pub flags: u32,
    pub alignment: u64,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct ElfImage<'a> {
    bytes: &'a [u8],
    pub entry: u64,
    pub image_type: u16,
    program_header_offset: usize,
    program_header_entry_size: usize,
    program_header_count: usize,
}

impl<'a> ElfImage<'a> {
    pub fn parse(bytes: &'a [u8]) -> Result<Self, ElfError> {
        if bytes.len() < ELF_HEADER_SIZE {
            return Err(ElfError::Truncated);
        }
        if &bytes[0..4] != b"\x7fELF" {
            return Err(ElfError::BadMagic);
        }
        if bytes[4] != ELFCLASS64 || bytes[5] != ELFDATA2LSB || bytes[6] != 1 {
            return Err(ElfError::UnsupportedClassOrEndian);
        }

        let image_type = read_u16(bytes, 16)?;
        if image_type != ET_EXEC && image_type != ET_DYN {
            return Err(ElfError::UnsupportedType);
        }
        if read_u16(bytes, 18)? != EM_X86_64 {
            return Err(ElfError::WrongMachine);
        }
        if read_u32(bytes, 20)? != 1 || read_u16(bytes, 52)? as usize != ELF_HEADER_SIZE {
            return Err(ElfError::InvalidHeader);
        }

        let entry = read_u64(bytes, 24)?;
        let phoff =
            usize::try_from(read_u64(bytes, 32)?).map_err(|_| ElfError::ArithmeticOverflow)?;
        let phentsize = read_u16(bytes, 54)? as usize;
        let phnum = read_u16(bytes, 56)? as usize;
        if phentsize != PROGRAM_HEADER_SIZE || phnum == 0 || phnum > MAX_PROGRAM_HEADERS {
            return Err(ElfError::InvalidHeader);
        }
        let phbytes = phentsize
            .checked_mul(phnum)
            .ok_or(ElfError::ArithmeticOverflow)?;
        let phend = phoff
            .checked_add(phbytes)
            .ok_or(ElfError::ArithmeticOverflow)?;
        if phoff < ELF_HEADER_SIZE || phend > bytes.len() {
            return Err(ElfError::Truncated);
        }

        let image = Self {
            bytes,
            entry,
            image_type,
            program_header_offset: phoff,
            program_header_entry_size: phentsize,
            program_header_count: phnum,
        };

        let mut load_count = 0usize;
        let mut entry_is_executable = false;
        for index in 0..phnum {
            let header_offset = phoff
                .checked_add(
                    index
                        .checked_mul(phentsize)
                        .ok_or(ElfError::ArithmeticOverflow)?,
                )
                .ok_or(ElfError::ArithmeticOverflow)?;
            let header_type = read_u32(bytes, header_offset)?;
            if header_type == PT_DYNAMIC || header_type == PT_INTERP {
                return Err(ElfError::UnsupportedType);
            }
            if let Some(segment) = image.program_header(index)? {
                load_count += 1;
                let end = segment
                    .virtual_address
                    .checked_add(segment.memory_size)
                    .ok_or(ElfError::ArithmeticOverflow)?;
                if segment.flags & PF_X != 0 && entry >= segment.virtual_address && entry < end {
                    entry_is_executable = true;
                }
            }
        }
        if load_count == 0 {
            return Err(ElfError::NoLoadSegments);
        }
        if !entry_is_executable {
            return Err(ElfError::EntryNotExecutable);
        }
        Ok(image)
    }

    pub const fn program_header_count(&self) -> usize {
        self.program_header_count
    }

    pub fn program_header(&self, index: usize) -> Result<Option<LoadSegment>, ElfError> {
        if index >= self.program_header_count {
            return Ok(None);
        }
        let offset = self
            .program_header_offset
            .checked_add(
                index
                    .checked_mul(self.program_header_entry_size)
                    .ok_or(ElfError::ArithmeticOverflow)?,
            )
            .ok_or(ElfError::ArithmeticOverflow)?;
        let ph = self
            .bytes
            .get(offset..offset + PROGRAM_HEADER_SIZE)
            .ok_or(ElfError::Truncated)?;
        if read_u32(ph, 0)? != PT_LOAD {
            return Ok(None);
        }

        let flags = read_u32(ph, 4)?;
        let file_offset = read_u64(ph, 8)?;
        let virtual_address = read_u64(ph, 16)?;
        let physical_address = read_u64(ph, 24)?;
        let file_size = read_u64(ph, 32)?;
        let memory_size = read_u64(ph, 40)?;
        let alignment = read_u64(ph, 48)?;

        if file_size > memory_size || memory_size == 0 {
            return Err(ElfError::InvalidProgramHeader);
        }
        let file_start = usize::try_from(file_offset).map_err(|_| ElfError::ArithmeticOverflow)?;
        let file_len = usize::try_from(file_size).map_err(|_| ElfError::ArithmeticOverflow)?;
        let file_end = file_start
            .checked_add(file_len)
            .ok_or(ElfError::ArithmeticOverflow)?;
        if file_end > self.bytes.len() {
            return Err(ElfError::Truncated);
        }
        virtual_address
            .checked_add(memory_size)
            .ok_or(ElfError::ArithmeticOverflow)?;
        physical_address
            .checked_add(memory_size)
            .ok_or(ElfError::ArithmeticOverflow)?;
        if alignment > 1
            && (!alignment.is_power_of_two()
                || virtual_address % alignment != file_offset % alignment)
        {
            return Err(ElfError::InvalidProgramHeader);
        }

        Ok(Some(LoadSegment {
            file_range: file_start..file_end,
            virtual_address,
            physical_address,
            file_size,
            memory_size,
            flags,
            alignment,
        }))
    }
}

fn read_u16(bytes: &[u8], offset: usize) -> Result<u16, ElfError> {
    let b = bytes.get(offset..offset + 2).ok_or(ElfError::Truncated)?;
    Ok(u16::from_le_bytes([b[0], b[1]]))
}
fn read_u32(bytes: &[u8], offset: usize) -> Result<u32, ElfError> {
    let b = bytes.get(offset..offset + 4).ok_or(ElfError::Truncated)?;
    Ok(u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
}
fn read_u64(bytes: &[u8], offset: usize) -> Result<u64, ElfError> {
    let b = bytes.get(offset..offset + 8).ok_or(ElfError::Truncated)?;
    Ok(u64::from_le_bytes([
        b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
    ]))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn minimal_elf() -> [u8; 120] {
        let mut bytes = [0u8; 120];
        bytes[0..4].copy_from_slice(b"\x7fELF");
        bytes[4] = ELFCLASS64;
        bytes[5] = ELFDATA2LSB;
        bytes[6] = 1;
        bytes[16..18].copy_from_slice(&ET_EXEC.to_le_bytes());
        bytes[18..20].copy_from_slice(&EM_X86_64.to_le_bytes());
        bytes[20..24].copy_from_slice(&1u32.to_le_bytes());
        bytes[24..32].copy_from_slice(&0x20_0000u64.to_le_bytes());
        bytes[32..40].copy_from_slice(&64u64.to_le_bytes());
        bytes[52..54].copy_from_slice(&(ELF_HEADER_SIZE as u16).to_le_bytes());
        bytes[54..56].copy_from_slice(&(PROGRAM_HEADER_SIZE as u16).to_le_bytes());
        bytes[56..58].copy_from_slice(&1u16.to_le_bytes());

        let ph = &mut bytes[64..120];
        ph[0..4].copy_from_slice(&PT_LOAD.to_le_bytes());
        ph[4..8].copy_from_slice(&PF_X.to_le_bytes());
        ph[8..16].copy_from_slice(&0u64.to_le_bytes());
        ph[16..24].copy_from_slice(&0x20_0000u64.to_le_bytes());
        ph[24..32].copy_from_slice(&0x20_0000u64.to_le_bytes());
        ph[32..40].copy_from_slice(&120u64.to_le_bytes());
        ph[40..48].copy_from_slice(&4096u64.to_le_bytes());
        ph[48..56].copy_from_slice(&1u64.to_le_bytes());
        bytes
    }

    #[test]
    fn accepts_minimal_executable_x86_64_image() {
        let bytes = minimal_elf();
        let image = ElfImage::parse(&bytes).expect("valid ELF");
        assert_eq!(image.entry, 0x20_0000);
        assert_eq!(image.program_header(0).unwrap().unwrap().memory_size, 4096);
    }

    #[test]
    fn rejects_truncated_program_header_table() {
        let bytes = minimal_elf();
        assert_eq!(ElfImage::parse(&bytes[..100]), Err(ElfError::Truncated));
    }

    #[test]
    fn rejects_dynamic_program_header() {
        let mut bytes = minimal_elf();
        bytes[64..68].copy_from_slice(&PT_DYNAMIC.to_le_bytes());
        assert_eq!(ElfImage::parse(&bytes), Err(ElfError::UnsupportedType));
    }

    #[test]
    fn rejects_excessive_program_header_count() {
        let mut bytes = minimal_elf();
        bytes[56..58].copy_from_slice(&129u16.to_le_bytes());
        assert_eq!(ElfImage::parse(&bytes), Err(ElfError::InvalidHeader));
    }

    #[test]
    fn rejects_non_x86_64_machine() {
        let mut bytes = minimal_elf();
        bytes[18..20].copy_from_slice(&183u16.to_le_bytes());
        assert_eq!(ElfImage::parse(&bytes), Err(ElfError::WrongMachine));
    }
}
