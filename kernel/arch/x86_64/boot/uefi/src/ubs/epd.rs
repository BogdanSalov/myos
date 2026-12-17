//! UBS 1.0 Entry Profile Descriptor (EPD) encoder.
//!
//! This module serializes the common 136-byte EPD payload and its mandatory
//! 128-byte architecture block. It validates local invariants only; references
//! to RDR/KAD/root records must be checked by the complete CHP validator.
use super::record::{RECORD_FLAG_CRITICAL, RECORD_HEADER_SIZE, RecordHeader};

pub const EPD_TYPE_ID: u32 = 2;
pub const EPD_FIXED_SIZE: usize = 288;
pub const EPD_TRANSLATION_RESOURCE_ENTRY_SIZE: usize = 8;
pub const EPD_MAX_TRANSLATION_RESOURCES: usize = 4096;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum EpdError {
    InvalidIdentity,
    InvalidEnum,
    InvalidAddressSpace,
    InvalidAddress,
    InvalidStack,
    InvalidTranslation,
    InvalidArchitectureBlock,
    SizeOverflow,
    BufferTooSmall,
}

#[derive(Clone, Copy, Debug)]
pub struct EntryProfileDescriptor<'a> {
    pub instance_id: u32,
    pub architecture_id: u16,
    pub architecture_binding_revision: u16,
    pub entry_profile_id: u32,
    pub entry_profile_major: u16,
    pub entry_profile_minor: u16,
    pub execution_mode: u16,
    pub privilege_level: u16,
    pub security_state: u16,
    pub endianness: u16,
    pub address_width_bits: u16,
    pub translation_state: u16,
    pub translation_regime_id: u16,
    pub interrupt_state: u16,
    pub exception_state: u16,
    pub cache_state: u16,
    pub coherency_state: u16,
    pub fp_state: u16,
    pub vector_state: u16,
    pub root_address_space_id: u16,
    pub root_pointer: u64,
    pub entry_address_space_id: u16,
    pub entry_address: u64,
    pub stack_address_space_id: u16,
    pub stack_usage_policy: u16,
    pub stack_pointer: u64,
    pub stack_base: u64,
    pub stack_length: u64,
    pub stack_resource_id: u64,
    pub translation_root_address_space_id: u16,
    pub translation_granule_id: u16,
    pub translation_root_address: u64,
    pub translation_root_resource_id: u64,
    /// Sorted, unique, non-zero RDR resource IDs for all active translation tables.
    pub translation_resources: &'a [u64],
    /// Exact 128-byte architecture-state block.
    pub architecture_state: &'a [u8; 128],
}

impl EntryProfileDescriptor<'_> {
    pub fn encode(&self, out: &mut [u8]) -> Result<usize, EpdError> {
        validate(self)?;
        let list_bytes = self
            .translation_resources
            .len()
            .checked_mul(8)
            .ok_or(EpdError::SizeOverflow)?;
        let size = EPD_FIXED_SIZE
            .checked_add(list_bytes)
            .ok_or(EpdError::SizeOverflow)?;
        if size > u32::MAX as usize {
            return Err(EpdError::SizeOverflow);
        }
        if out.len() < size {
            return Err(EpdError::BufferTooSmall);
        }
        out[..size].fill(0);
        let header = RecordHeader {
            type_id: EPD_TYPE_ID,
            schema_major: 1,
            schema_minor: 0,
            flags: RECORD_FLAG_CRITICAL,
            record_size: size as u32,
            instance_id: self.instance_id,
        }
        .encode()
        .map_err(|_| EpdError::InvalidIdentity)?;
        out[..RECORD_HEADER_SIZE].copy_from_slice(&header);
        put16(out, 24, self.architecture_id);
        put16(out, 26, self.architecture_binding_revision);
        put32(out, 28, self.entry_profile_id);
        put16(out, 32, self.entry_profile_major);
        put16(out, 34, self.entry_profile_minor);
        put16(out, 36, self.execution_mode);
        put16(out, 38, self.privilege_level);
        put16(out, 40, self.security_state);
        put16(out, 42, self.endianness);
        put16(out, 44, self.address_width_bits);
        put16(out, 46, self.translation_state);
        put16(out, 48, self.translation_regime_id);
        put16(out, 50, self.interrupt_state);
        put16(out, 52, self.exception_state);
        put16(out, 54, self.cache_state);
        put16(out, 56, self.coherency_state);
        put16(out, 58, self.fp_state);
        put16(out, 60, self.vector_state);
        put16(out, 62, self.root_address_space_id);
        put64(out, 64, self.root_pointer);
        put16(out, 72, self.entry_address_space_id);
        put64(out, 76, self.entry_address);
        put16(out, 84, self.stack_address_space_id);
        put16(out, 86, self.stack_usage_policy);
        put64(out, 88, self.stack_pointer);
        put64(out, 96, self.stack_base);
        put64(out, 104, self.stack_length);
        put64(out, 112, self.stack_resource_id);
        put16(out, 120, self.translation_root_address_space_id);
        put16(out, 122, self.translation_granule_id);
        put64(out, 124, self.translation_root_address);
        put64(out, 132, self.translation_root_resource_id);
        put16(out, 140, self.translation_resources.len() as u16);
        put16(out, 142, if list_bytes == 0 { 0 } else { 8 });
        put64(
            out,
            144,
            if list_bytes == 0 {
                0
            } else {
                EPD_FIXED_SIZE as u64
            },
        );
        put16(out, 152, self.architecture_id);
        put16(out, 154, 128);
        // entry_flags [156,160) and reserved0 [74,76) remain zero.
        out[160..288].copy_from_slice(self.architecture_state);
        for (i, id) in self.translation_resources.iter().copied().enumerate() {
            put64(out, EPD_FIXED_SIZE + i * 8, id);
        }
        Ok(size)
    }
}

fn validate(e: &EntryProfileDescriptor<'_>) -> Result<(), EpdError> {
    if e.instance_id == 0
        || e.architecture_id == 0
        || e.architecture_binding_revision == 0
        || e.entry_profile_id == 0
        || e.entry_profile_major == 0
    {
        return Err(EpdError::InvalidIdentity);
    }
    if !(1..=3).contains(&e.architecture_id)
        || e.endianness != 1
        || !(1..=5).contains(&e.security_state)
        || e.execution_mode == 0
        || e.privilege_level == u16::MAX
        || !(1..=2).contains(&e.interrupt_state)
        || e.exception_state != 1
        || e.cache_state != 1
        || !(1..=2).contains(&e.coherency_state)
        || !(1..=2).contains(&e.fp_state)
        || !(1..=2).contains(&e.vector_state)
    {
        return Err(EpdError::InvalidEnum);
    }
    if !(1..=5).contains(&e.root_address_space_id)
        || e.root_address_space_id != e.entry_address_space_id
        || e.root_address_space_id != e.stack_address_space_id
    {
        return Err(EpdError::InvalidAddressSpace);
    }
    if e.root_pointer == 0
        || e.entry_address == 0
        || e.stack_resource_id == 0
        || e.root_pointer & 7 != 0
    {
        return Err(EpdError::InvalidAddress);
    }
    let stack_end = e
        .stack_base
        .checked_add(e.stack_length)
        .ok_or(EpdError::InvalidStack)?;
    if e.stack_length == 0
        || e.stack_pointer <= e.stack_base
        || e.stack_pointer > stack_end
        || e.stack_pointer & 15 != 0
        || e.stack_base & 15 != 0
    {
        return Err(EpdError::InvalidStack);
    }
    if e.stack_usage_policy != 1 {
        return Err(EpdError::InvalidEnum);
    }
    if e.translation_state == 1 {
        if e.translation_regime_id != 0
            || e.translation_root_address_space_id != 0
            || e.translation_granule_id != 0
            || e.translation_root_address != 0
            || e.translation_root_resource_id != 0
            || !e.translation_resources.is_empty()
        {
            return Err(EpdError::InvalidTranslation);
        }
    } else if e.translation_state == 2 {
        if e.translation_regime_id == 0
            || !(1..=5).contains(&e.translation_root_address_space_id)
            || e.translation_granule_id == 0
            || e.translation_root_address == 0
            || e.translation_root_resource_id == 0
            || e.translation_resources.is_empty()
            || e.translation_resources.len() > EPD_MAX_TRANSLATION_RESOURCES
            || e.translation_resources.len() > u16::MAX as usize
        {
            return Err(EpdError::InvalidTranslation);
        }
        if e.translation_root_address_space_id != 1 && e.translation_root_address_space_id != 2 {
            return Err(EpdError::InvalidAddressSpace);
        }
        let mut previous = 0u64;
        let mut root_found = false;
        for id in e.translation_resources.iter().copied() {
            if id == 0 || id <= previous {
                return Err(EpdError::InvalidTranslation);
            }
            if id == e.translation_root_resource_id {
                root_found = true;
            }
            previous = id;
        }
        if !root_found {
            return Err(EpdError::InvalidTranslation);
        }
    } else {
        return Err(EpdError::InvalidTranslation);
    }
    if e.architecture_state[0..128].iter().all(|b| *b == 0) {
        return Err(EpdError::InvalidArchitectureBlock);
    }
    if e.architecture_id == 1 {
        // Initial x86_64 baseline profile: long mode, CPL0, little endian,
        // four/five-level paging represented by the common translation fields.
        if !matches!(e.entry_profile_id, 0x0001_0001 | 0x0001_0002)
            || e.execution_mode != 1
            || e.privilege_level != 0
            || e.security_state != 1
            || e.endianness != 1
            || e.interrupt_state != 1
            || e.exception_state != 1
            || e.cache_state != 1
            || !(1..=2).contains(&e.coherency_state)
            || e.fp_state != 1
            || e.vector_state != 1
            || e.root_address_space_id != 3
            || e.translation_state != 2
            || !matches!(e.translation_regime_id, 1 | 2)
            || e.translation_root_address_space_id
                != (if e.entry_profile_id == 0x0001_0001 {
                    1
                } else {
                    2
                })
            || e.translation_granule_id != 1
            || e.architecture_state[74..76]
                != if e.translation_regime_id == 1 {
                    [1, 0]
                } else {
                    [2, 0]
                }
            || e.architecture_state[98..128].iter().any(|v| *v != 0)
            || e.address_width_bits != if e.translation_regime_id == 1 { 48 } else { 57 }
        {
            return Err(EpdError::InvalidArchitectureBlock);
        }
    }
    Ok(())
}

/// Validates an untrusted EPD record and its mandatory KAD entry correlation.
/// Root identity is supplied separately; RDR authority/coverage is checked by the
/// full CHP graph validator, not by this local wire validator.
pub fn validate_record_against_kad(
    epd: super::record::RecordView<'_>,
    kad: super::record::RecordView<'_>,
    root_architecture: u16,
    root_binding_revision: u16,
    root_entry_profile: u32,
    root_profile_major: u16,
    root_profile_minor: u16,
) -> Result<(), EpdError> {
    let b = epd.record;
    if epd.type_id != EPD_TYPE_ID
        || epd.schema_major != 1
        || epd.schema_minor != 0
        || epd.flags & RECORD_FLAG_CRITICAL == 0
        || b.len() < EPD_FIXED_SIZE
        || kad.type_id != 6
        || kad.schema_major != 1
        || kad.schema_minor != 0
        || kad.flags & RECORD_FLAG_CRITICAL == 0
        || kad.record.len() < 112
    {
        return Err(EpdError::InvalidIdentity);
    }
    super::kad::validate_record(kad, root_architecture).map_err(|_| EpdError::InvalidIdentity)?;
    if r16(b, 24) != root_architecture
        || r16(b, 26) != root_binding_revision
        || r32(b, 28) != root_entry_profile
        || r16(b, 32) != root_profile_major
        || r16(b, 34) != root_profile_minor
        || r16(b, 152) != root_architecture
        || r16(b, 154) != 128
        || r32(b, 156) != 0
        || r16(b, 74) != 0
    {
        return Err(EpdError::InvalidIdentity);
    }
    if r16(kad.record, 44) != root_architecture
        || r16(kad.record, 54) != r16(b, 72)
        || r64(kad.record, 72) != r64(b, 76)
    {
        return Err(EpdError::InvalidIdentity);
    }
    let count = r16(b, 140) as usize;
    let entry_size = r16(b, 142) as usize;
    let offset = usize::try_from(r64(b, 144)).map_err(|_| EpdError::SizeOverflow)?;
    let list_bytes = count.checked_mul(8).ok_or(EpdError::SizeOverflow)?;
    if count == 0 {
        if entry_size != 0 || offset != 0 || b.len() != EPD_FIXED_SIZE {
            return Err(EpdError::InvalidTranslation);
        }
    } else {
        if count > EPD_MAX_TRANSLATION_RESOURCES
            || entry_size != 8
            || offset < EPD_FIXED_SIZE
            || offset % 8 != 0
            || offset
                .checked_add(list_bytes)
                .filter(|end| *end == b.len())
                .is_none()
            || b[EPD_FIXED_SIZE..offset].iter().any(|v| *v != 0)
        {
            return Err(EpdError::InvalidTranslation);
        }
        let root_id = r64(b, 132);
        let mut previous = 0;
        let mut found = false;
        for i in 0..count {
            let id = r64(b, offset + i * 8);
            if id == 0 || id <= previous {
                return Err(EpdError::InvalidTranslation);
            }
            if id == root_id {
                found = true;
            }
            previous = id;
        }
        if !found {
            return Err(EpdError::InvalidTranslation);
        }
    }
    let state = r16(b, 46);
    if state == 1 {
        if r16(b, 48) != 0
            || r16(b, 120) != 0
            || r16(b, 122) != 0
            || r64(b, 124) != 0
            || r64(b, 132) != 0
            || count != 0
        {
            return Err(EpdError::InvalidTranslation);
        }
    } else if state == 2 {
        if r16(b, 48) == 0
            || !matches!(r16(b, 120), 1 | 2)
            || r16(b, 122) == 0
            || r64(b, 124) == 0
            || r64(b, 132) == 0
            || count == 0
        {
            return Err(EpdError::InvalidTranslation);
        }
    } else {
        return Err(EpdError::InvalidTranslation);
    }
    let stack_base = r64(b, 96);
    let stack_len = r64(b, 104);
    let stack_end = stack_base
        .checked_add(stack_len)
        .ok_or(EpdError::InvalidStack)?;
    let stack_pointer = r64(b, 88);
    if stack_len == 0
        || r64(b, 112) == 0
        || stack_pointer <= stack_base
        || stack_pointer > stack_end
        || stack_pointer & 15 != 0
        || r16(b, 86) != 1
        || r16(b, 84) != r16(b, 72)
        || r16(b, 62) != r16(b, 72)
        || r64(b, 64) == 0
        || r64(b, 76) == 0
    {
        return Err(EpdError::InvalidStack);
    }
    if root_architecture == 1 {
        if !matches!(root_entry_profile, 0x0001_0001 | 0x0001_0002)
            || r16(b, 36) != 1
            || r16(b, 38) != 0
            || r16(b, 40) != 1
            || r16(b, 42) != 1
            || r16(b, 46) != 2
            || !matches!(r16(b, 48), 1 | 2)
            || r16(b, 50) != 1
            || r16(b, 52) != 1
            || r16(b, 54) != 1
            || !matches!(r16(b, 56), 1 | 2)
            || r16(b, 58) != 1
            || r16(b, 60) != 1
            || r16(b, 62) != 3
            || r16(b, 72) != 3
            || r16(b, 84) != 3
            || r16(b, 120)
                != (if root_entry_profile == 0x0001_0001 {
                    1
                } else {
                    2
                })
            || r16(b, 122) != 1
        {
            return Err(EpdError::InvalidArchitectureBlock);
        }
        let a = &b[160..288];
        let cr0 = r64(a, 0);
        let cr3 = r64(a, 8);
        let cr4 = r64(a, 16);
        let efer = r64(a, 24);
        let rflags = r64(a, 32);
        let phys = a[76];
        let linear = a[77];
        let mode = r16(a, 74);
        let required_cr0 = (1u64 << 0) | (1 << 1) | (1 << 4) | (1 << 5) | (1 << 16) | (1 << 31);
        let allowed_cr4 = (1u64 << 5) | (1 << 6) | (1 << 12) | (1 << 17) | (1 << 20) | (1 << 21);
        let allowed_efer = (1u64 << 8) | (1 << 10) | (1 << 11);
        if !(32..=52).contains(&phys) {
            return Err(EpdError::InvalidArchitectureBlock);
        }
        let physical_mask = (1u64 << phys) - 1;
        let decoded_cr3 = cr3 & physical_mask & !0xfff;
        let pcid_enabled = cr4 & (1 << 17) != 0;
        if cr0 & required_cr0 != required_cr0
            || cr0 & 0xffff_ffff_6004_000c != 0
            || cr4 & (1 << 5) == 0
            || cr4 & (1 << 6) == 0
            || cr4 & !allowed_cr4 != 0
            || efer & (1 << 8) == 0
            || efer & (1 << 10) == 0
            || efer & (1 << 11) == 0
            || efer & !allowed_efer != 0
            || rflags != 2
            || !matches!(mode, 1 | 2)
            || linear != (if mode == 1 { 48 } else { 57 })
            || r16(b, 44) != u16::from(linear)
            || (mode == 1) != (r16(b, 48) == 1)
            || ((cr4 & (1 << 12) != 0) != (mode == 2))
            || cr3 & !physical_mask != 0
            || (!pcid_enabled && cr3 & 0xfe7 != 0)
            || decoded_cr3 != r64(b, 124)
            || r16(a, 78) != (if efer & (1 << 11) != 0 { 2 } else { 1 })
            || r16(a, 80) != (if cr4 & (1 << 20) != 0 { 2 } else { 1 })
            || r16(a, 82) != (if cr4 & (1 << 21) != 0 { 2 } else { 1 })
            || r16(a, 84) != (if cr4 & (1 << 17) != 0 { 2 } else { 1 })
            || !matches!(r16(a, 86), 1..=3)
            || !matches!(r16(a, 88), 1 | 2)
            || a[98..128].iter().any(|v| *v != 0)
        {
            return Err(EpdError::InvalidArchitectureBlock);
        }
        let gdtr = r64(a, 40);
        let idtr = r64(a, 48);
        let canonical = |v: u64| {
            let bits = if mode == 1 { 48 } else { 57 };
            let upper = v >> bits;
            let sign = (v >> (bits - 1)) & 1;
            upper
                == if sign == 0 {
                    0
                } else {
                    (1u64 << (64 - bits)) - 1
                }
        };
        let stack_end = r64(b, 96)
            .checked_add(r64(b, 104))
            .ok_or(EpdError::InvalidStack)?;
        if r16(a, 60) != 8
            || r16(a, 62) != 0
            || r16(a, 64) != 0
            || r16(a, 66) != 0
            || r16(a, 68) != 0
            || r16(a, 70) != 0
            || r16(a, 72) != 0x10
            || r16(a, 56) < 31
            || r16(a, 58) < 511
            || !(r16(a, 58) + 1).is_multiple_of(16)
            || gdtr & 7 != 0
            || idtr & 15 != 0
            || !canonical(gdtr)
            || !canonical(idtr)
            || !canonical(r64(b, 64))
            || !canonical(r64(b, 76))
            || !canonical(r64(b, 96))
            || !canonical(stack_end - 1)
            || !canonical(r64(b, 88))
        {
            return Err(EpdError::InvalidArchitectureBlock);
        }
    }
    Ok(())
}
/// Validates that EPD/KAD resource references resolve to critical RDR
/// MEMORY resources and that their declared extents/access cover the use.
pub fn validate_record_resources(
    epd: super::record::RecordView<'_>,
    kad: super::record::RecordView<'_>,
    resources: &[super::rdr::ResourceDescription<'_>],
    handoff_base: u64,
    handoff_length: u64,
) -> Result<(), EpdError> {
    let b = epd.record;
    let k = kad.record;
    if epd.type_id != EPD_TYPE_ID
        || kad.type_id != super::kad::KAD_TYPE_ID
        || b.len() < EPD_FIXED_SIZE
        || k.len() < super::kad::KAD_FIXED_RECORD_SIZE
    {
        return Err(EpdError::InvalidIdentity);
    }
    let find = |id: u64| resources.iter().find(|r| r.resource_id == id);
    let root_pointer = r64(b, 64);
    let root_end = root_pointer
        .checked_add(handoff_length)
        .ok_or(EpdError::InvalidAddress)?;
    if root_pointer != handoff_base || handoff_length == 0 {
        return Err(EpdError::InvalidAddress);
    }
    let mut root_storage = None;
    for resource in resources
        .iter()
        .filter(|r| r.resource_kind == 1 && r.locator_kind == 1 && r.address_space_id == r16(b, 62))
    {
        let end = resource
            .locator_base
            .checked_add(resource.locator_length)
            .ok_or(EpdError::InvalidAddress)?;
        if resource.locator_base <= root_pointer && end >= root_end {
            if root_storage.is_some() {
                return Err(EpdError::InvalidAddress);
            }
            root_storage = Some(resource);
        }
    }
    let root_storage = root_storage.ok_or(EpdError::InvalidAddress)?;
    if !root_storage.critical
        || root_storage.access_flags & 1 == 0
        || root_storage.access_flags & ((1 << 1) | (1 << 4)) != 0
        || root_storage.ownership_state != 2
        || root_storage.sharing_policy != 0
        || root_storage.owner_kind != 5
        || root_storage.owner_id != 0
        || root_storage.resource_flags & 1 == 0
        || !matches!(root_storage.lifetime_class, 1..=3)
        || (root_storage.lifetime_class == 1 && root_storage.release_event != 0)
        || (root_storage.lifetime_class == 2 && !matches!(root_storage.release_event, 0 | 4))
        || (root_storage.lifetime_class == 3 && root_storage.release_event != 1)
    {
        return Err(EpdError::InvalidAddress);
    }
    if r16(b, 24) == 1 {
        let arch = &b[160..288];
        let gdt_base = r64(arch, 40);
        let gdt_length = u64::from(r16(arch, 56)) + 1;
        let idt_base = r64(arch, 48);
        let idt_length = u64::from(r16(arch, 58)) + 1;
        if gdt_length < 32 || gdt_length % 8 != 0 || idt_length < 512 || idt_length % 16 != 0 {
            return Err(EpdError::InvalidArchitectureBlock);
        }
        let find_table = |base: u64, length: u64| {
            let end = base.checked_add(length)?;
            let mut found = None;
            let mut tied = false;
            for resource in resources
                .iter()
                .filter(|r| r.resource_kind == 1 && r.locator_kind == 1 && r.address_space_id == 3)
            {
                let resource_end = resource.locator_base.checked_add(resource.locator_length)?;
                if resource.locator_base <= base && resource_end >= end {
                    match found {
                        None => found = Some(resource),
                        Some(previous) if resource.locator_length < previous.locator_length => {
                            found = Some(resource);
                            tied = false;
                        }
                        Some(previous) if resource.locator_length == previous.locator_length => {
                            tied = true
                        }
                        _ => {}
                    }
                }
            }
            if tied { None } else { found }
        };
        let gdt = find_table(gdt_base, gdt_length).ok_or(EpdError::InvalidArchitectureBlock)?;
        let idt = find_table(idt_base, idt_length).ok_or(EpdError::InvalidArchitectureBlock)?;
        for table in [gdt, idt] {
            if !table.critical
                || table.access_flags & 0x09 != 0x09
                || table.ownership_state != 2
                || table.sharing_policy != 0
                || !matches!(table.lifetime_class, 1 | 2)
                || table.release_event != 0
                || table.owner_kind != 5
                || table.owner_id != 0
                || table.resource_flags & 1 == 0
            {
                return Err(EpdError::InvalidArchitectureBlock);
            }
        }
        validate_x86_descriptor_resource_graph(gdt, idt, resources, r64(b, 112), b[237])?;
    }
    let stack = find(r64(b, 112)).ok_or(EpdError::InvalidAddress)?;
    let stack_end = r64(b, 96)
        .checked_add(r64(b, 104))
        .ok_or(EpdError::InvalidStack)?;
    let resource_end = stack
        .locator_base
        .checked_add(stack.locator_length)
        .ok_or(EpdError::InvalidAddress)?;
    if !stack.critical
        || stack.resource_kind != 1
        || stack.locator_kind != 1
        || stack.address_space_id != r16(b, 84)
        || stack.locator_base > r64(b, 96)
        || resource_end < stack_end
        || stack.access_flags & 0x0b != 0x0b
        || stack.ownership_state != 2
        || stack.sharing_policy != 0
        || !matches!(stack.lifetime_class, 1 | 2)
        || stack.release_event != 0
        || stack.owner_kind != 5
        || stack.owner_id != 0
        || stack.access_flags & ((1 << 4) | (1 << 5)) != 0
        || stack.resource_flags & 1 == 0
    {
        return Err(EpdError::InvalidStack);
    }
    let physical_space = if r32(b, 28) == 0x0001_0001 { 1 } else { 2 };
    let count = r16(b, 140) as usize;
    let offset = usize::try_from(r64(b, 144)).map_err(|_| EpdError::SizeOverflow)?;
    if r16(b, 46) == 2 {
        for i in 0..count {
            let id = r64(b, offset + i * 8);
            let table = find(id).ok_or(EpdError::InvalidTranslation)?;
            let end = table
                .locator_base
                .checked_add(table.locator_length)
                .ok_or(EpdError::InvalidTranslation)?;
            if !table.critical
                || table.resource_kind != 1
                || table.locator_kind != 1
                || table.address_space_id != physical_space
                || table.address_space_id != r16(b, 120)
                || table.locator_length < 4096
                || table.access_flags & 1 == 0
                || table.ownership_state != 2
                || table.sharing_policy != 0
                || !matches!(table.lifetime_class, 1 | 2)
                || table.release_event != 0
                || table.owner_kind != 5
                || table.owner_id != 0
                || table.access_flags & ((1 << 4) | (1 << 5)) != 0
                || table.resource_flags & 1 == 0
            {
                return Err(EpdError::InvalidTranslation);
            }
            if id == r64(b, 132)
                && (table.locator_base > r64(b, 124)
                    || end
                        < r64(b, 124)
                            .checked_add(4096)
                            .ok_or(EpdError::InvalidTranslation)?)
            {
                return Err(EpdError::InvalidTranslation);
            }
        }
    }
    let segment_count = r16(k, 86) as usize;
    let segment_size = r16(k, 84) as usize;
    let segment_offset = usize::try_from(r64(k, 88)).map_err(|_| EpdError::SizeOverflow)?;
    if segment_size != super::kad::KAD_SEGMENT_SIZE
        || segment_count == 0
        || segment_offset != super::kad::KAD_FIXED_RECORD_SIZE
        || segment_offset
            .checked_add(
                segment_count
                    .checked_mul(segment_size)
                    .ok_or(EpdError::SizeOverflow)?,
            )
            .filter(|v| *v <= k.len())
            .is_none()
    {
        return Err(EpdError::InvalidIdentity);
    }
    for i in 0..segment_count {
        let o = segment_offset + i * segment_size;
        let memory_len = r64(k, o + 16);
        let resource_offset = r64(k, o + 40);
        let end = resource_offset
            .checked_add(memory_len)
            .ok_or(EpdError::InvalidAddress)?;
        let resource = find(r64(k, o + 32)).ok_or(EpdError::InvalidAddress)?;
        if !resource.critical
            || resource.resource_kind != 1
            || resource.locator_kind != 1
            || resource.address_space_id != physical_space
            || end > resource.locator_length
            || resource.ownership_state != 2
            || resource.sharing_policy != 0
            || !matches!(resource.lifetime_class, 1 | 2)
            || resource.release_event != 0
            || resource.owner_kind != 5
            || resource.owner_id != 0
            || resource.access_flags & ((1 << 4) | (1 << 5)) != 0
            || resource.resource_flags & 1 == 0
        {
            return Err(EpdError::InvalidAddress);
        }
        let flags = r16(k, o + 50);
        let required =
            8 | (if flags & super::kad::KAD_SEGMENT_READABLE != 0 {
                1
            } else {
                0
            }) | (if flags & super::kad::KAD_SEGMENT_WRITABLE != 0 {
                2
            } else {
                0
            }) | (if flags & super::kad::KAD_SEGMENT_EXECUTABLE != 0 {
                4
            } else {
                0
            });
        if resource.access_flags & required != required {
            return Err(EpdError::InvalidAddress);
        }
    }
    Ok(())
}

fn validate_x86_descriptor_resource_graph(
    gdt: &super::rdr::ResourceDescription<'_>,
    idt: &super::rdr::ResourceDescription<'_>,
    resources: &[super::rdr::ResourceDescription<'_>],
    entry_stack_id: u64,
    linear_bits: u8,
) -> Result<(), EpdError> {
    if !matches!(linear_bits, 48 | 57) {
        return Err(EpdError::InvalidArchitectureBlock);
    }
    use super::rdr::RDR_RELATIONSHIP_SIZE;
    let relationship_count = |resource: &super::rdr::ResourceDescription<'_>, kind: u16| {
        resource
            .relationships
            .as_chunks::<RDR_RELATIONSHIP_SIZE>()
            .0
            .iter()
            .map(|entry| entry.as_slice())
            .filter(|edge| r16(edge, 8) == kind)
            .count()
    };
    let relationship_target = |resource: &super::rdr::ResourceDescription<'_>, kind: u16| {
        resource
            .relationships
            .as_chunks::<RDR_RELATIONSHIP_SIZE>()
            .0
            .iter()
            .map(|entry| entry.as_slice())
            .find(|edge| r16(edge, 8) == kind)
            .filter(|edge| r16(edge, 10) & 1 != 0)
            .map(|edge| r64(edge, 0))
    };
    let resolve = |id: u64| resources.iter().find(|r| r.resource_id == id);
    if relationship_count(gdt, 4) != 1 {
        return Err(EpdError::InvalidArchitectureBlock);
    }
    let tss_id = relationship_target(gdt, 4).ok_or(EpdError::InvalidArchitectureBlock)?;
    let tss = resolve(tss_id).ok_or(EpdError::InvalidArchitectureBlock)?;
    let tss_end = tss
        .locator_base
        .checked_add(tss.locator_length)
        .ok_or(EpdError::InvalidArchitectureBlock)?;
    if !tss.critical
        || tss.resource_kind != 1
        || tss.locator_kind != 1
        || tss.address_space_id != 3
        || tss.unit_id != 1
        || tss.locator_length != 104
        || tss.locator_base & 15 != 0
        || tss_end <= tss.locator_base
        || tss.access_flags & 0x09 != 0x09
        || tss.access_flags & 0x32 != 0
        || tss.ownership_state != 2
        || tss.sharing_policy != 0
        || !matches!(tss.lifetime_class, 1 | 2)
        || tss.release_event != 0
        || tss.owner_kind != 5
        || tss.owner_id != 0
        || tss.resource_flags & 1 == 0
    {
        return Err(EpdError::InvalidArchitectureBlock);
    }
    if relationship_count(tss, 4) != 5 {
        return Err(EpdError::InvalidArchitectureBlock);
    }
    let entry_stack = resolve(entry_stack_id).ok_or(EpdError::InvalidArchitectureBlock)?;
    let entry_stack_end = entry_stack
        .locator_base
        .checked_add(entry_stack.locator_length)
        .ok_or(EpdError::InvalidArchitectureBlock)?;
    let canonical = |address: u64| {
        let bits = u32::from(linear_bits);
        let upper = address >> bits;
        let sign = (address >> (bits - 1)) & 1;
        upper
            == if sign == 0 {
                0
            } else {
                (1u64 << (64 - bits)) - 1
            }
    };
    let mut ist_ranges = [(0u64, 0u64); 4];
    let mut ist_count = 0usize;
    let mut entry_stack_found = false;
    for edge in tss
        .relationships
        .as_chunks::<RDR_RELATIONSHIP_SIZE>()
        .0
        .iter()
        .map(|entry| entry.as_slice())
        .filter(|edge| r16(edge, 8) == 4)
    {
        if r16(edge, 10) & 1 == 0 {
            return Err(EpdError::InvalidArchitectureBlock);
        }
        let id = r64(edge, 0);
        if id == entry_stack_id {
            if entry_stack_found {
                return Err(EpdError::InvalidArchitectureBlock);
            }
            entry_stack_found = true;
            continue;
        }
        let stack = resolve(id).ok_or(EpdError::InvalidArchitectureBlock)?;
        let end = stack
            .locator_base
            .checked_add(stack.locator_length)
            .ok_or(EpdError::InvalidArchitectureBlock)?;
        if ist_count >= 4
            || !stack.critical
            || stack.resource_kind != 1
            || stack.locator_kind != 1
            || stack.address_space_id != 3
            || stack.unit_id != 1
            || stack.locator_length < 4096
            || stack.locator_base & 15 != 0
            || end <= stack.locator_base
            || !canonical(stack.locator_base)
            || !canonical(end - 1)
            || !canonical(end)
            || (stack.locator_base < entry_stack_end && entry_stack.locator_base < end)
            || stack.access_flags & 0x0b != 0x0b
            || stack.access_flags & 0x30 != 0
            || stack.ownership_state != 2
            || stack.sharing_policy != 0
            || !matches!(stack.lifetime_class, 1 | 2)
            || stack.release_event != 0
            || stack.owner_kind != 5
            || stack.owner_id != 0
            || stack.resource_flags & 1 == 0
        {
            return Err(EpdError::InvalidArchitectureBlock);
        }
        ist_ranges[ist_count] = (stack.locator_base, end);
        ist_count += 1;
    }
    if !entry_stack_found || ist_count != 4 {
        return Err(EpdError::InvalidArchitectureBlock);
    }
    for i in 0..4 {
        for j in i + 1..4 {
            if ist_ranges[i].0 < ist_ranges[j].1 && ist_ranges[j].0 < ist_ranges[i].1 {
                return Err(EpdError::InvalidArchitectureBlock);
            }
        }
    }
    if relationship_count(idt, 4) == 0 {
        return Err(EpdError::InvalidArchitectureBlock);
    }
    for edge in idt
        .relationships
        .as_chunks::<RDR_RELATIONSHIP_SIZE>()
        .0
        .iter()
        .map(|entry| entry.as_slice())
        .filter(|edge| r16(edge, 8) == 4)
    {
        if r16(edge, 10) & 1 == 0 {
            return Err(EpdError::InvalidArchitectureBlock);
        }
        let handler = resolve(r64(edge, 0)).ok_or(EpdError::InvalidArchitectureBlock)?;
        if !handler.critical
            || handler.resource_kind != 1
            || handler.locator_kind != 1
            || handler.address_space_id != 3
            || handler.access_flags & 0x0d != 0x0d
            || handler.ownership_state != 2
            || handler.sharing_policy != 0
            || !matches!(handler.lifetime_class, 1 | 2)
            || handler.release_event != 0
            || handler.owner_kind != 5
            || handler.owner_id != 0
            || handler.resource_flags & 1 == 0
        {
            return Err(EpdError::InvalidArchitectureBlock);
        }
    }
    Ok(())
}

fn r16(b: &[u8], o: usize) -> u16 {
    u16::from_le_bytes([b[o], b[o + 1]])
}
fn r32(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}
fn r64(b: &[u8], o: usize) -> u64 {
    u64::from_le_bytes(b[o..o + 8].try_into().unwrap())
}

fn put16(b: &mut [u8], o: usize, v: u16) {
    b[o..o + 2].copy_from_slice(&v.to_le_bytes());
}
fn put32(b: &mut [u8], o: usize, v: u32) {
    b[o..o + 4].copy_from_slice(&v.to_le_bytes());
}
fn put64(b: &mut [u8], o: usize, v: u64) {
    b[o..o + 8].copy_from_slice(&v.to_le_bytes());
}

#[cfg(test)]
mod tests {
    use super::*;
    const fn arch() -> [u8; 128] {
        let mut a = [0u8; 128];
        a[0] = 1;
        a[74] = 1;
        a
    }
    const ARCH: [u8; 128] = arch();
    fn sample<'a>(ids: &'a [u64]) -> EntryProfileDescriptor<'a> {
        EntryProfileDescriptor {
            instance_id: 22,
            architecture_id: 1,
            architecture_binding_revision: 1,
            entry_profile_id: 0x0001_0001,
            entry_profile_major: 1,
            entry_profile_minor: 0,
            execution_mode: 1,
            privilege_level: 0,
            security_state: 1,
            endianness: 1,
            address_width_bits: 48,
            translation_state: 2,
            translation_regime_id: 1,
            interrupt_state: 1,
            exception_state: 1,
            cache_state: 1,
            coherency_state: 1,
            fp_state: 1,
            vector_state: 1,
            root_address_space_id: 3,
            root_pointer: 0xffff_8000_0010_0000,
            entry_address_space_id: 3,
            entry_address: 0xffff_8000_0020_0000,
            stack_address_space_id: 3,
            stack_usage_policy: 1,
            stack_pointer: 0xffff_8000_0030_4000,
            stack_base: 0xffff_8000_0030_0000,
            stack_length: 0x4000,
            stack_resource_id: 0x101,
            translation_root_address_space_id: 1,
            translation_granule_id: 1,
            translation_root_address: 0x1000,
            translation_root_resource_id: 0x200,
            translation_resources: ids,
            architecture_state: &ARCH,
        }
    }
    #[test]
    fn encodes_exact_fixed_and_translation_fields() {
        let ids = [0x200, 0x201];
        let mut out = [0u8; 320];
        let n = sample(&ids).encode(&mut out).unwrap();
        assert_eq!(n, 304);
        assert_eq!(&out[..4], &2u32.to_le_bytes());
        assert_eq!(&out[140..144], &[2, 0, 8, 0]);
        assert_eq!(&out[144..152], &288u64.to_le_bytes());
        assert_eq!(&out[152..156], &[1, 0, 128, 0]);
        assert_eq!(
            &out[288..304],
            &[0x00, 2, 0, 0, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 0, 0]
        );
    }
    #[test]
    fn accepts_five_level_guest_profile_state() {
        let ids = [0x200u64];
        let mut arch = valid_arch();
        let cr4 = (1u64 << 5) | (1 << 6) | (1 << 12);
        arch[16..24].copy_from_slice(&cr4.to_le_bytes());
        arch[74..76].copy_from_slice(&2u16.to_le_bytes());
        arch[77] = 57;
        let mut e = valid_descriptor(&ids, &arch);
        e.entry_profile_id = 0x0001_0002;
        e.translation_regime_id = 2;
        e.translation_root_address_space_id = 2;
        e.address_width_bits = 57;
        let mut epd = [0u8; 320];
        let epd_len = e.encode(&mut epd).unwrap();
        assert_eq!(epd_len, 296);
        let segment = super::super::kad::KernelSegment {
            logical_offset: 0,
            content_length: 0x1800,
            memory_length: 0x2000,
            runtime_base: e.entry_address - 0x100,
            resource_id: 0x100,
            resource_offset: 0,
            runtime_address_space_id: 3,
            flags: super::super::kad::KAD_SEGMENT_EXECUTABLE
                | super::super::kad::KAD_SEGMENT_READABLE
                | super::super::kad::KAD_SEGMENT_ZERO_FILL_TAIL,
        };
        let segments = [segment];
        let artifact = super::super::kad::KernelArtifact {
            instance_id: 23,
            artifact_id: 7,
            format_registry_id: 1,
            format_id: 1,
            format_version: 1,
            architecture_id: 1,
            representation_kind: 1,
            integrity_status: 0,
            entry_address_space_id: 3,
            logical_size: 0x2000,
            loaded_size: 0x2000,
            entry_address: e.entry_address,
            entry_segment_index: 0,
            segments: &segments,
            source_copies: &[],
        };
        let mut kad = [0u8; 256];
        let kad_len = artifact.encode(&mut kad).unwrap();
        assert_eq!(
            validate_record_against_kad(
                super::super::record::RecordView {
                    type_id: 2,
                    schema_major: 1,
                    schema_minor: 0,
                    flags: 1,
                    instance_id: 22,
                    record: &epd[..epd_len]
                },
                super::super::record::RecordView {
                    type_id: 6,
                    schema_major: 1,
                    schema_minor: 0,
                    flags: 1,
                    instance_id: 23,
                    record: &kad[..kad_len]
                },
                1,
                1,
                0x0001_0002,
                1,
                0
            ),
            Ok(())
        );
    }
    #[test]
    fn rejects_unsorted_or_missing_root_resource() {
        let ids = [0x201, 0x200];
        assert_eq!(
            sample(&ids).encode(&mut [0; 320]),
            Err(EpdError::InvalidTranslation)
        );
        let ids = [0x201];
        assert_eq!(
            sample(&ids).encode(&mut [0; 320]),
            Err(EpdError::InvalidTranslation)
        );
    }
    fn valid_arch() -> [u8; 128] {
        let mut a = [0u8; 128];
        let cr0 = (1u64 << 0) | (1 << 1) | (1 << 4) | (1 << 5) | (1 << 16) | (1 << 31);
        let cr4 = (1u64 << 5) | (1 << 6);
        let efer = (1u64 << 8) | (1 << 10) | (1 << 11);
        a[0..8].copy_from_slice(&cr0.to_le_bytes());
        a[8..16].copy_from_slice(&0x1000u64.to_le_bytes());
        a[16..24].copy_from_slice(&cr4.to_le_bytes());
        a[24..32].copy_from_slice(&efer.to_le_bytes());
        a[32..40].copy_from_slice(&2u64.to_le_bytes());
        a[40..48].copy_from_slice(&0xffff_8000_0000_1000u64.to_le_bytes());
        a[48..56].copy_from_slice(&0xffff_8000_0000_2000u64.to_le_bytes());
        a[56..58].copy_from_slice(&31u16.to_le_bytes());
        a[58..60].copy_from_slice(&511u16.to_le_bytes());
        for (o, v) in [
            (60, 8u16),
            (62, 0),
            (64, 0),
            (66, 0),
            (68, 0),
            (70, 0),
            (72, 16),
            (74, 1),
            (78, 2),
            (80, 1),
            (82, 1),
            (84, 1),
            (86, 2),
            (88, 1),
        ] {
            a[o..o + 2].copy_from_slice(&v.to_le_bytes());
        }
        a[76] = 48;
        a[77] = 48;
        a
    }
    fn valid_descriptor<'a>(ids: &'a [u64], arch: &'a [u8; 128]) -> EntryProfileDescriptor<'a> {
        let mut e = sample(ids);
        e.architecture_state = arch;
        e
    }
    #[test]
    fn validates_epd_and_kad_entry_correlation() {
        let ids = [0x200u64];
        let arch = valid_arch();
        let e = valid_descriptor(&ids, &arch);
        let mut epd = [0u8; 320];
        let n = e.encode(&mut epd).unwrap();
        let epd_view = super::super::record::RecordView {
            type_id: 2,
            schema_major: 1,
            schema_minor: 0,
            flags: 1,
            instance_id: 22,
            record: &epd[..n],
        };
        let segment = super::super::kad::KernelSegment {
            logical_offset: 0,
            content_length: 0x1800,
            memory_length: 0x2000,
            runtime_base: e.entry_address - 0x100,
            resource_id: 0x100,
            resource_offset: 0,
            runtime_address_space_id: 3,
            flags: super::super::kad::KAD_SEGMENT_EXECUTABLE
                | super::super::kad::KAD_SEGMENT_READABLE
                | super::super::kad::KAD_SEGMENT_ZERO_FILL_TAIL,
        };
        let segments = [segment];
        let artifact = super::super::kad::KernelArtifact {
            instance_id: 23,
            artifact_id: 7,
            format_registry_id: 1,
            format_id: 1,
            format_version: 1,
            architecture_id: 1,
            representation_kind: 1,
            integrity_status: 0,
            entry_address_space_id: 3,
            logical_size: 0x2000,
            loaded_size: 0x2000,
            entry_address: e.entry_address,
            entry_segment_index: 0,
            segments: &segments,
            source_copies: &[],
        };
        let mut kad = [0u8; 256];
        let kad_len = artifact.encode(&mut kad).unwrap();
        assert_eq!(
            validate_record_against_kad(
                epd_view,
                super::super::record::RecordView {
                    type_id: 6,
                    schema_major: 1,
                    schema_minor: 0,
                    flags: 1,
                    instance_id: 23,
                    record: &kad[..kad_len]
                },
                1,
                1,
                0x0001_0001,
                1,
                0
            ),
            Ok(())
        );
        kad[72..80].copy_from_slice(&0xdead_beefu64.to_le_bytes());
        let kad_view = super::super::record::RecordView {
            type_id: 6,
            schema_major: 1,
            schema_minor: 0,
            flags: 1,
            instance_id: 23,
            record: &kad[..kad_len],
        };
        assert_eq!(
            validate_record_against_kad(epd_view, kad_view, 1, 1, 0x0001_0001, 1, 0),
            Err(EpdError::InvalidIdentity)
        );
    }
    fn edge(target: u64, kind: u16) -> [u8; 24] {
        let mut e = [0u8; 24];
        e[..8].copy_from_slice(&target.to_le_bytes());
        e[8..10].copy_from_slice(&kind.to_le_bytes());
        e[10..12].copy_from_slice(&1u16.to_le_bytes());
        e
    }
    #[test]
    fn resolves_stack_page_tables_and_kernel_segments_through_rdr() {
        let ids = [0x200u64];
        let arch = valid_arch();
        let e = valid_descriptor(&ids, &arch);
        let mut epd = [0u8; 320];
        let epd_len = e.encode(&mut epd).unwrap();
        let epd_view = super::super::record::RecordView {
            type_id: 2,
            schema_major: 1,
            schema_minor: 0,
            flags: 1,
            instance_id: 22,
            record: &epd[..epd_len],
        };
        let segment = super::super::kad::KernelSegment {
            logical_offset: 0,
            content_length: 0x1800,
            memory_length: 0x2000,
            runtime_base: e.entry_address - 0x100,
            resource_id: 0x100,
            resource_offset: 0,
            runtime_address_space_id: 3,
            flags: super::super::kad::KAD_SEGMENT_EXECUTABLE
                | super::super::kad::KAD_SEGMENT_READABLE
                | super::super::kad::KAD_SEGMENT_ZERO_FILL_TAIL,
        };
        let segments = [segment];
        let artifact = super::super::kad::KernelArtifact {
            instance_id: 23,
            artifact_id: 7,
            format_registry_id: 1,
            format_id: 1,
            format_version: 1,
            architecture_id: 1,
            representation_kind: 1,
            integrity_status: 0,
            entry_address_space_id: 3,
            logical_size: 0x2000,
            loaded_size: 0x2000,
            entry_address: e.entry_address,
            entry_segment_index: 0,
            segments: &segments,
            source_copies: &[],
        };
        let mut kad = [0u8; 256];
        let kad_len = artifact.encode(&mut kad).unwrap();
        let kad_view = super::super::record::RecordView {
            type_id: 6,
            schema_major: 1,
            schema_minor: 0,
            flags: 1,
            instance_id: 23,
            record: &kad[..kad_len],
        };
        let make_resource =
            |id, space, base, length, rights| super::super::rdr::ResourceDescription {
                instance_id: id as u32,
                critical: true,
                resource_id: id,
                resource_kind: 1,
                locator_kind: 1,
                address_space_id: space,
                unit_id: 1,
                locator_base: base,
                locator_length: length,
                classification: 3,
                ownership_state: 2,
                access_flags: rights,
                sharing_policy: 0,
                lifetime_class: 2,
                release_event: 0,
                owner_kind: 5,
                owner_id: 0,
                consumer_scope_id: 0,
                resource_flags: 1,
                alignment: 4096,
                granularity: 4096,
                attributes: &[],
                relationships: &[],
            };
        let root_resource = super::super::rdr::ResourceDescription {
            instance_id: 0x300,
            critical: true,
            resource_id: 0x300,
            resource_kind: 1,
            locator_kind: 1,
            address_space_id: 3,
            unit_id: 1,
            locator_base: e.root_pointer,
            locator_length: 0x1000,
            classification: 3,
            ownership_state: 2,
            access_flags: 0x09,
            sharing_policy: 0,
            lifetime_class: 3,
            release_event: 1,
            owner_kind: 5,
            owner_id: 0,
            consumer_scope_id: 0,
            resource_flags: 1,
            alignment: 4096,
            granularity: 4096,
            attributes: &[],
            relationships: &[],
        };
        let gdt_edge = edge(0x303, 4);
        let idt_edge = edge(0x500, 4);
        let mut tss_edges = [[0u8; 24]; 5];
        for (slot, id) in [0x101u64, 0x401, 0x402, 0x403, 0x404]
            .into_iter()
            .enumerate()
        {
            tss_edges[slot] = edge(id, 4);
        }
        let mut tss_relationships = [0u8; 120];
        for (slot, item) in tss_edges.iter().enumerate() {
            tss_relationships[slot * 24..(slot + 1) * 24].copy_from_slice(item);
        }
        let gdt_resource = super::super::rdr::ResourceDescription {
            relationships: &gdt_edge,
            granularity: 1,
            ..make_resource(0x301, 3, 0xffff_8000_0000_1000, 32, 0x09)
        };
        let idt_resource = super::super::rdr::ResourceDescription {
            relationships: &idt_edge,
            granularity: 1,
            ..make_resource(0x302, 3, 0xffff_8000_0000_2000, 512, 0x09)
        };
        let tss_resource = super::super::rdr::ResourceDescription {
            resource_id: 0x303,
            instance_id: 0x303,
            locator_base: 0xffff_8000_0000_4000,
            locator_length: 104,
            alignment: 16,
            granularity: 1,
            relationships: &tss_relationships,
            access_flags: 0x09,
            ..make_resource(0x303, 3, 0xffff_8000_0000_4000, 104, 0x09)
        };
        let ist_resources = [
            make_resource(0x401, 3, 0xffff_8000_0000_5000, 4096, 0x0b),
            make_resource(0x402, 3, 0xffff_8000_0000_6000, 4096, 0x0b),
            make_resource(0x403, 3, 0xffff_8000_0000_7000, 4096, 0x0b),
            make_resource(0x404, 3, 0xffff_8000_0000_8000, 4096, 0x0b),
        ];
        let handler = make_resource(0x500, 3, 0xffff_8000_0000_9000, 4096, 0x0d);
        let resources = [
            make_resource(0x101, 3, e.stack_base, e.stack_length, 0x0b),
            make_resource(0x200, 1, 0x1000, 0x1000, 0x0b),
            make_resource(0x100, 1, 0x20_0000, 0x2000, 0x0d),
            gdt_resource,
            idt_resource,
            root_resource,
            tss_resource,
            ist_resources[0],
            ist_resources[1],
            ist_resources[2],
            ist_resources[3],
            handler,
        ];
        assert_eq!(
            validate_record_resources(epd_view, kad_view, &resources, e.root_pointer, 0x800),
            Ok(())
        );
        let mut bad = resources;
        bad[2] = make_resource(0x100, 1, 0x20_0000, 0x2000, 0x09);
        assert_eq!(
            validate_record_resources(epd_view, kad_view, &bad, e.root_pointer, 0x800),
            Err(EpdError::InvalidAddress)
        );
        let mut missing_descriptor = resources;
        missing_descriptor[4] = make_resource(0x302, 3, 0xffff_8000_0000_2000, 512, 0x09);
        assert_eq!(
            validate_record_resources(
                epd_view,
                kad_view,
                &missing_descriptor,
                e.root_pointer,
                0x800
            ),
            Err(EpdError::InvalidArchitectureBlock)
        );
        let mut writable_root = resources;
        writable_root[5] = make_resource(0x300, 3, e.root_pointer, 0x1000, 0x0b);
        assert_eq!(
            validate_record_resources(epd_view, kad_view, &writable_root, e.root_pointer, 0x800),
            Err(EpdError::InvalidAddress)
        );
        let mut bad_tss_edges = tss_relationships;
        bad_tss_edges[24..32].copy_from_slice(&0x101u64.to_le_bytes());
        let bad_tss = super::super::rdr::ResourceDescription {
            relationships: &bad_tss_edges,
            ..tss_resource
        };
        let mut missing_ist = resources;
        missing_ist[6] = bad_tss;
        assert_eq!(
            validate_record_resources(epd_view, kad_view, &missing_ist, e.root_pointer, 0x800),
            Err(EpdError::InvalidArchitectureBlock)
        );
        let mut overlapping_ist = resources;
        overlapping_ist[8] = super::super::rdr::ResourceDescription {
            locator_base: ist_resources[0].locator_base,
            ..ist_resources[1]
        };
        assert_eq!(
            validate_record_resources(epd_view, kad_view, &overlapping_ist, e.root_pointer, 0x800),
            Err(EpdError::InvalidArchitectureBlock)
        );
        let mut non_executable_handler = resources;
        non_executable_handler[11] = make_resource(0x500, 3, 0xffff_8000_0000_9000, 4096, 0x09);
        assert_eq!(
            validate_record_resources(
                epd_view,
                kad_view,
                &non_executable_handler,
                e.root_pointer,
                0x800
            ),
            Err(EpdError::InvalidArchitectureBlock)
        );
    }
    #[test]
    fn rejects_stack_overflow_and_unaligned_pointer() {
        let ids = [0x200];
        let mut e = sample(&ids);
        e.stack_base = u64::MAX - 0xfff;
        e.stack_length = 0x2000;
        assert_eq!(e.encode(&mut [0; 320]), Err(EpdError::InvalidStack));
        e = sample(&ids);
        e.stack_pointer -= 1;
        assert_eq!(e.encode(&mut [0; 320]), Err(EpdError::InvalidStack));
    }
}
