//! x86_64 normalized GDT, 64-bit TSS, and early IDT wire builders.
//! Constructs bytes only; LGDT, LTR, and LIDT are intentionally not executed here.

pub const PAGE_SIZE: u64 = 4096;
pub const TSS_SIZE: usize = 104;
pub const IDT_ENTRY_COUNT: usize = 32;
pub const IDT_ENTRY_SIZE: usize = 16;
pub const IDT_SIZE: usize = IDT_ENTRY_COUNT * IDT_ENTRY_SIZE;
pub const GDT_SIZE: usize = 32;
const KERNEL_CODE_DESCRIPTOR: u64 = 0x00AF_9B00_0000_FFFF;
const CODE_SELECTOR: u16 = 0x0008;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct StackRange {
    pub base: u64,
    pub length: u64,
}
impl StackRange {
    pub fn top(self) -> Option<u64> {
        self.base.checked_add(self.length)
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct DescriptorTableExtents {
    pub gdt_base: u64,
    pub gdt_length: u64,
    pub tss_base: u64,
    pub tss_length: u64,
    pub idt_base: u64,
    pub idt_length: u64,
}

impl DescriptorTableExtents {
    /// Derives exact, non-overlapping wire-table extents from the allocation
    /// base and the compiler-checked C layout of EarlyDescriptorTables.
    pub fn for_allocation(base: u64) -> Option<Self> {
        let gdt_offset = core::mem::offset_of!(EarlyDescriptorTables, gdt) as u64;
        let tss_offset = core::mem::offset_of!(EarlyDescriptorTables, tss) as u64;
        let idt_offset = core::mem::offset_of!(EarlyDescriptorTables, idt) as u64;
        let extents = Self {
            gdt_base: base.checked_add(gdt_offset)?,
            gdt_length: GDT_SIZE as u64,
            tss_base: base.checked_add(tss_offset)?,
            tss_length: TSS_SIZE as u64,
            idt_base: base.checked_add(idt_offset)?,
            idt_length: IDT_SIZE as u64,
        };
        let gdt_end = extents.gdt_base.checked_add(extents.gdt_length)?;
        let tss_end = extents.tss_base.checked_add(extents.tss_length)?;
        let idt_end = extents.idt_base.checked_add(extents.idt_length)?;
        let allocation_end =
            base.checked_add(core::mem::size_of::<EarlyDescriptorTables>() as u64)?;
        if base & 15 != 0
            || extents.gdt_base & 7 != 0
            || extents.tss_base & 15 != 0
            || extents.idt_base & 15 != 0
            || gdt_end > extents.tss_base
            || tss_end > extents.idt_base
            || idt_end > allocation_end
        {
            return None;
        }
        Some(extents)
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum DescriptorError {
    NonCanonicalAddress,
    AddressOverflow,
    MisalignedAddress,
    InvalidStackSize,
    StackTopMisaligned,
    OverlappingStacks,
    InvalidHandlerAddress,
    InvalidTssAddress,
    InvalidEncoding,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(C, align(16))]
pub struct AlignedTss(pub [u8; TSS_SIZE]);

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(C, align(16))]
pub struct AlignedIdt(pub [[u8; IDT_ENTRY_SIZE]; IDT_ENTRY_COUNT]);

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(C, align(16))]
pub struct EarlyDescriptorTables {
    pub gdt: [u64; 4],
    pub tss: AlignedTss,
    pub idt: AlignedIdt,
}

impl EarlyDescriptorTables {
    pub fn build(
        tss_address: u64,
        entry_stack: StackRange,
        ist_stacks: [StackRange; 4],
        handlers: [u64; IDT_ENTRY_COUNT],
    ) -> Result<Self, DescriptorError> {
        validate_extent(tss_address, TSS_SIZE as u64, 16)
            .map_err(|_| DescriptorError::InvalidTssAddress)?;
        validate_stack(entry_stack, false)?;
        for stack in ist_stacks {
            validate_stack(stack, true)?;
        }

        let mut stacks = [entry_stack; 5];
        stacks[1..].copy_from_slice(&ist_stacks);
        for i in 0..stacks.len() {
            let end = stacks[i].top().ok_or(DescriptorError::AddressOverflow)?;
            for other in stacks.iter().skip(i + 1) {
                let other_end = other.top().ok_or(DescriptorError::AddressOverflow)?;
                if stacks[i].base < other_end && other.base < end {
                    return Err(DescriptorError::OverlappingStacks);
                }
            }
        }
        for handler in handlers {
            if !is_canonical(handler) {
                return Err(DescriptorError::InvalidHandlerAddress);
            }
        }

        let mut result = Self {
            gdt: [0; 4],
            tss: AlignedTss([0; TSS_SIZE]),
            idt: AlignedIdt([[0; IDT_ENTRY_SIZE]; IDT_ENTRY_COUNT]),
        };
        result.gdt[1] = KERNEL_CODE_DESCRIPTOR;
        result.gdt[2] = encode_tss_low(tss_address);
        result.gdt[3] = (tss_address >> 32) & 0xFFFF_FFFF;

        write_u64(&mut result.tss.0, 0x04, entry_stack.top().unwrap());
        for (offset, stack) in [0x24usize, 0x2C, 0x34, 0x3C].into_iter().zip(ist_stacks) {
            write_u64(&mut result.tss.0, offset, stack.top().unwrap());
        }
        write_u16(&mut result.tss.0, 0x66, 0x0068);

        for (vector, handler) in handlers.into_iter().enumerate() {
            let ist = match vector {
                8 => 1,
                2 => 2,
                18 => 3,
                14 => 4,
                _ => 0,
            };
            result.idt.0[vector] = encode_gate(handler, ist);
        }
        Ok(result)
    }

    /// Verifies every descriptor byte against the normalized initial profile.
    /// When `tss_busy` is true, the expected image includes the busy TSS
    /// descriptor bit that must be observed only after a successful LTR.
    pub fn validate_encoding(
        &self,
        tss_address: u64,
        entry_stack: StackRange,
        ist_stacks: [StackRange; 4],
        handlers: [u64; IDT_ENTRY_COUNT],
        tss_busy: bool,
    ) -> Result<(), DescriptorError> {
        let mut expected = Self::build(tss_address, entry_stack, ist_stacks, handlers)?;
        if tss_busy {
            expected.mark_tss_busy_after_ltr();
        }
        if *self != expected {
            return Err(DescriptorError::InvalidEncoding);
        }
        Ok(())
    }

    /// Call only after the processor has successfully executed LTR.
    pub fn mark_tss_busy_after_ltr(&mut self) {
        let access = ((self.gdt[2] >> 40) & 0xFF) as u8;
        self.gdt[2] = (self.gdt[2] & !(0xFFu64 << 40)) | (((access | 0x02) as u64) << 40);
    }
}

fn validate_stack(stack: StackRange, ist: bool) -> Result<(), DescriptorError> {
    if stack.length == 0 || (ist && stack.length < PAGE_SIZE) {
        return Err(DescriptorError::InvalidStackSize);
    }
    if !stack.base.is_multiple_of(16) {
        return Err(DescriptorError::MisalignedAddress);
    }
    let top = stack.top().ok_or(DescriptorError::AddressOverflow)?;
    if !is_canonical(stack.base) || !is_canonical(top) {
        return Err(DescriptorError::NonCanonicalAddress);
    }
    if top % 16 != 0 {
        return Err(DescriptorError::StackTopMisaligned);
    }
    Ok(())
}

fn validate_extent(base: u64, length: u64, alignment: u64) -> Result<(), DescriptorError> {
    if !base.is_multiple_of(alignment) {
        return Err(DescriptorError::MisalignedAddress);
    }
    let end = base
        .checked_add(length)
        .ok_or(DescriptorError::AddressOverflow)?;
    if !is_canonical(base) || !is_canonical(end - 1) {
        return Err(DescriptorError::NonCanonicalAddress);
    }
    Ok(())
}

pub const fn is_canonical(address: u64) -> bool {
    let upper = address >> 48;
    let sign = (address >> 47) & 1;
    if sign == 0 {
        upper == 0
    } else {
        upper == 0xFFFF
    }
}

fn encode_tss_low(base: u64) -> u64 {
    0x67 | ((base & 0xFFFF) << 16)
        | (((base >> 16) & 0xFF) << 32)
        | (0x89u64 << 40)
        | (((base >> 24) & 0xFF) << 56)
}

fn encode_gate(handler: u64, ist: u8) -> [u8; IDT_ENTRY_SIZE] {
    let mut gate = [0u8; IDT_ENTRY_SIZE];
    gate[0..2].copy_from_slice(&(handler as u16).to_le_bytes());
    gate[2..4].copy_from_slice(&CODE_SELECTOR.to_le_bytes());
    gate[4] = ist & 7;
    gate[5] = 0x8E;
    gate[6..8].copy_from_slice(&((handler >> 16) as u16).to_le_bytes());
    gate[8..12].copy_from_slice(&((handler >> 32) as u32).to_le_bytes());
    gate
}
fn write_u16(bytes: &mut [u8], offset: usize, value: u16) {
    bytes[offset..offset + 2].copy_from_slice(&value.to_le_bytes());
}
fn write_u64(bytes: &mut [u8], offset: usize, value: u64) {
    bytes[offset..offset + 8].copy_from_slice(&value.to_le_bytes());
}

const _: () = {
    assert!(core::mem::offset_of!(EarlyDescriptorTables, gdt) % 8 == 0);
    assert!(core::mem::offset_of!(EarlyDescriptorTables, tss) % 16 == 0);
    assert!(core::mem::offset_of!(EarlyDescriptorTables, idt) % 16 == 0);
};

#[cfg(test)]
mod tests {
    use super::*;
    fn fixtures() -> (StackRange, [StackRange; 4]) {
        (
            StackRange {
                base: 0x20_0000,
                length: 0x4000,
            },
            [
                StackRange {
                    base: 0x21_0000,
                    length: 0x1000,
                },
                StackRange {
                    base: 0x22_0000,
                    length: 0x1000,
                },
                StackRange {
                    base: 0x23_0000,
                    length: 0x1000,
                },
                StackRange {
                    base: 0x24_0000,
                    length: 0x1000,
                },
            ],
        )
    }
    #[test]
    fn builds_normalized_gdt_and_tss() {
        let (entry, ist) = fixtures();
        let t = EarlyDescriptorTables::build(0x25_0000, entry, ist, [0xFFFF_8000_0010_0000; 32])
            .unwrap();
        assert_eq!(t.gdt[0], 0);
        assert_eq!(t.gdt[1], KERNEL_CODE_DESCRIPTOR);
        assert_eq!((t.gdt[2] >> 40) & 0xFF, 0x89);
        assert_eq!(t.gdt[2] & 0xFFFF, 0x67);
        assert_eq!(
            u64::from_le_bytes(t.tss.0[4..12].try_into().unwrap()),
            entry.top().unwrap()
        );
        assert_eq!(
            u16::from_le_bytes(t.tss.0[0x66..0x68].try_into().unwrap()),
            0x68
        );
    }
    #[test]
    fn builds_idt_with_fixed_ist_assignments() {
        let (entry, ist) = fixtures();
        let t = EarlyDescriptorTables::build(0x25_0000, entry, ist, [0xFFFF_8000_0010_0000; 32])
            .unwrap();
        for (v, gate) in t.idt.0.iter().enumerate() {
            assert_eq!(t.idt.0[v][2..4], 8u16.to_le_bytes());
            assert_eq!(t.idt.0[v][5], 0x8E);
            assert_eq!(&t.idt.0[v][12..16], &[0; 4]);
            assert_eq!(
                gate[4],
                match v {
                    8 => 1,
                    2 => 2,
                    18 => 3,
                    14 => 4,
                    _ => 0,
                }
            );
        }
    }
    #[test]
    fn rejects_overlapping_stacks_and_invalid_handlers() {
        let (entry, mut ist) = fixtures();
        ist[0] = StackRange {
            base: entry.base + 0x1000,
            length: 0x1000,
        };
        assert_eq!(
            EarlyDescriptorTables::build(0x25_0000, entry, ist, [0xFFFF_8000_0010_0000; 32]),
            Err(DescriptorError::OverlappingStacks)
        );
        let (_, ist) = fixtures();
        let mut handlers = [0xFFFF_8000_0010_0000; 32];
        handlers[0] = 0x0001_8000_0000_0000;
        assert_eq!(
            EarlyDescriptorTables::build(0x25_0000, entry, ist, handlers),
            Err(DescriptorError::InvalidHandlerAddress)
        );
    }
    #[test]
    fn reports_exact_non_overlapping_descriptor_extents() {
        let extents = DescriptorTableExtents::for_allocation(0x1000_0000).unwrap();
        assert_eq!(extents.gdt_base, 0x1000_0000);
        assert_eq!(extents.gdt_length, 32);
        assert_eq!(extents.tss_base, 0x1000_0020);
        assert_eq!(extents.tss_length, 104);
        assert_eq!(extents.idt_base, 0x1000_0090);
        assert_eq!(extents.idt_length, 512);
    }

    #[test]
    fn descriptor_extent_arithmetic_rejects_wrapping_allocation() {
        assert_eq!(
            DescriptorTableExtents::for_allocation(u64::MAX - 0x100),
            None
        );
    }

    #[test]
    fn descriptor_table_regions_meet_architectural_alignment() {
        let idt_offset = core::mem::offset_of!(EarlyDescriptorTables, idt);
        let tss_offset = core::mem::offset_of!(EarlyDescriptorTables, tss);
        assert_eq!(tss_offset, 32);
        assert_eq!(idt_offset, 144);
        assert_eq!(tss_offset % 16, 0);
        assert_eq!(idt_offset % 16, 0);
        assert!(idt_offset + IDT_SIZE <= 4096);
        assert_eq!(core::mem::size_of::<EarlyDescriptorTables>() % 16, 0);
    }

    #[test]
    fn validates_every_descriptor_byte_and_busy_state() {
        let (entry, ist) = fixtures();
        let handlers = [0xFFFF_8000_0010_0000; 32];
        let mut tables = EarlyDescriptorTables::build(0x25_0000, entry, ist, handlers).unwrap();
        assert_eq!(
            tables.validate_encoding(0x25_0000, entry, ist, handlers, false),
            Ok(())
        );
        assert_eq!(
            tables.validate_encoding(0x25_0000, entry, ist, handlers, true),
            Err(DescriptorError::InvalidEncoding)
        );
        tables.mark_tss_busy_after_ltr();
        assert_eq!(
            tables.validate_encoding(0x25_0000, entry, ist, handlers, true),
            Ok(())
        );
        tables.tss.0[0x5C] = 1;
        assert_eq!(
            tables.validate_encoding(0x25_0000, entry, ist, handlers, true),
            Err(DescriptorError::InvalidEncoding)
        );
    }

    #[test]
    fn marks_tss_busy_only_after_ltr_notification() {
        let (entry, ist) = fixtures();
        let mut t =
            EarlyDescriptorTables::build(0x25_0000, entry, ist, [0xFFFF_8000_0010_0000; 32])
                .unwrap();
        t.mark_tss_busy_after_ltr();
        assert_eq!((t.gdt[2] >> 40) & 0xFF, 0x8B);
    }
}
