//! UBS 1.0 Resource Description Record wire encoder.
use super::record::{RECORD_FLAG_CRITICAL, RECORD_HEADER_SIZE, RecordHeader};

pub const RDR_TYPE_ID: u32 = 5;
pub const RDR_FIXED_PAYLOAD_SIZE: usize = 112;
pub const RDR_FIXED_RECORD_SIZE: usize = RECORD_HEADER_SIZE + RDR_FIXED_PAYLOAD_SIZE;
pub const RDR_RELATIONSHIP_SIZE: usize = 24;
pub const RDR_MAX_VARIABLE_ENTRIES: usize = 4096;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum RdrError {
    BufferTooSmall,
    InvalidIdentity,
    InvalidEnum,
    InvalidLocator,
    InvalidOwnership,
    InvalidAccess,
    InvalidLifetime,
    InvalidAlignment,
    InvalidAttributes,
    InvalidRelationships,
    SizeOverflow,
}

#[derive(Clone, Copy, Debug)]
pub struct ResourceDescription<'a> {
    pub instance_id: u32,
    pub critical: bool,
    pub resource_id: u64,
    pub resource_kind: u16,
    pub locator_kind: u16,
    pub address_space_id: u16,
    pub unit_id: u16,
    pub locator_base: u64,
    pub locator_length: u64,
    pub classification: u16,
    pub ownership_state: u16,
    pub access_flags: u32,
    pub sharing_policy: u16,
    pub lifetime_class: u16,
    pub release_event: u16,
    pub owner_kind: u16,
    pub owner_id: u64,
    pub consumer_scope_id: u32,
    pub resource_flags: u32,
    pub alignment: u64,
    pub granularity: u64,
    pub attributes: &'a [u8],
    pub relationships: &'a [u8],
}

impl ResourceDescription<'_> {
    pub fn encode(&self, out: &mut [u8]) -> Result<usize, RdrError> {
        validate(self)?;
        let attr_off = if self.attributes.is_empty() {
            0
        } else {
            RDR_FIXED_RECORD_SIZE
        };
        let rel_off = if self.relationships.is_empty() {
            0
        } else {
            align8(
                RDR_FIXED_RECORD_SIZE
                    .checked_add(self.attributes.len())
                    .ok_or(RdrError::SizeOverflow)?,
            )
            .ok_or(RdrError::SizeOverflow)?
        };
        let size = if self.relationships.is_empty() {
            RDR_FIXED_RECORD_SIZE
                .checked_add(self.attributes.len())
                .ok_or(RdrError::SizeOverflow)?
        } else {
            rel_off
                .checked_add(self.relationships.len())
                .ok_or(RdrError::SizeOverflow)?
        };
        if size > u32::MAX as usize || out.len() < size {
            return Err(RdrError::BufferTooSmall);
        }
        out[..size].fill(0);
        let header = RecordHeader {
            type_id: RDR_TYPE_ID,
            schema_major: 1,
            schema_minor: 0,
            flags: if self.critical {
                RECORD_FLAG_CRITICAL
            } else {
                0
            },
            record_size: size as u32,
            instance_id: self.instance_id,
        }
        .encode()
        .map_err(|_| RdrError::InvalidIdentity)?;
        out[..RECORD_HEADER_SIZE].copy_from_slice(&header);
        put64(out, 24, self.resource_id);
        put16(out, 32, self.resource_kind);
        put16(out, 34, self.locator_kind);
        put16(out, 36, self.address_space_id);
        put16(out, 38, self.unit_id);
        put64(out, 40, self.locator_base);
        put64(out, 48, self.locator_length);
        put16(out, 56, self.classification);
        put16(out, 58, self.ownership_state);
        put32(out, 60, self.access_flags);
        put16(out, 64, self.sharing_policy);
        put16(out, 66, self.lifetime_class);
        put16(out, 68, self.release_event);
        put16(out, 70, self.owner_kind);
        put64(out, 72, self.owner_id);
        put32(out, 80, self.consumer_scope_id);
        put32(out, 84, self.resource_flags);
        put64(out, 88, self.alignment);
        put64(out, 96, self.granularity);
        put64(out, 104, attr_off as u64);
        put64(out, 112, self.attributes.len() as u64);
        put64(out, 120, rel_off as u64);
        put32(
            out,
            128,
            (self.relationships.len() / RDR_RELATIONSHIP_SIZE) as u32,
        );
        put16(out, 132, if self.relationships.is_empty() { 0 } else { 24 });
        if !self.attributes.is_empty() {
            out[attr_off..attr_off + self.attributes.len()].copy_from_slice(self.attributes);
        }
        if !self.relationships.is_empty() {
            out[rel_off..rel_off + self.relationships.len()].copy_from_slice(self.relationships);
        }
        Ok(size)
    }
}

/// Decodes one bounded RDR record without copying its TLVs or relationships.
pub fn decode_record<'a>(
    record: super::record::RecordView<'a>,
) -> Result<ResourceDescription<'a>, RdrError> {
    let b = record.record;
    if record.type_id != RDR_TYPE_ID
        || record.schema_major != 1
        || record.schema_minor != 0
        || b.len() < RDR_FIXED_RECORD_SIZE
    {
        return Err(RdrError::InvalidIdentity);
    }
    let attr_offset = usize::try_from(g64(b, 104)).map_err(|_| RdrError::SizeOverflow)?;
    let attr_length = usize::try_from(g64(b, 112)).map_err(|_| RdrError::SizeOverflow)?;
    let rel_offset = usize::try_from(g64(b, 120)).map_err(|_| RdrError::SizeOverflow)?;
    let rel_count = g32(b, 128) as usize;
    let rel_entry_size = g16(b, 132) as usize;
    if g16(b, 134) != 0 || rel_count > RDR_MAX_VARIABLE_ENTRIES {
        return Err(RdrError::InvalidRelationships);
    }
    let attributes = if attr_length == 0 {
        if attr_offset != 0 {
            return Err(RdrError::InvalidAttributes);
        }
        &b[0..0]
    } else {
        if attr_offset != RDR_FIXED_RECORD_SIZE {
            return Err(RdrError::InvalidAttributes);
        }
        let end = attr_offset
            .checked_add(attr_length)
            .ok_or(RdrError::SizeOverflow)?;
        if end > b.len() {
            return Err(RdrError::InvalidAttributes);
        }
        &b[attr_offset..end]
    };
    let relationships = if rel_count == 0 {
        if rel_offset != 0 || rel_entry_size != 0 {
            return Err(RdrError::InvalidRelationships);
        }
        &b[0..0]
    } else {
        if rel_entry_size != RDR_RELATIONSHIP_SIZE {
            return Err(RdrError::InvalidRelationships);
        }
        let rel_length = rel_count
            .checked_mul(RDR_RELATIONSHIP_SIZE)
            .ok_or(RdrError::SizeOverflow)?;
        let expected_offset = if attr_length == 0 {
            RDR_FIXED_RECORD_SIZE
        } else {
            align8(
                RDR_FIXED_RECORD_SIZE
                    .checked_add(attr_length)
                    .ok_or(RdrError::SizeOverflow)?,
            )
            .ok_or(RdrError::SizeOverflow)?
        };
        if rel_offset != expected_offset {
            return Err(RdrError::InvalidRelationships);
        }
        let end = rel_offset
            .checked_add(rel_length)
            .ok_or(RdrError::SizeOverflow)?;
        if end != b.len() {
            return Err(RdrError::InvalidRelationships);
        }
        if attr_length != 0
            && b[RDR_FIXED_RECORD_SIZE + attr_length..rel_offset]
                .iter()
                .any(|v| *v != 0)
        {
            return Err(RdrError::InvalidRelationships);
        }
        &b[rel_offset..end]
    };
    if rel_count == 0 {
        let expected_end = if attr_length == 0 {
            RDR_FIXED_RECORD_SIZE
        } else {
            RDR_FIXED_RECORD_SIZE
                .checked_add(attr_length)
                .ok_or(RdrError::SizeOverflow)?
        };
        if expected_end != b.len() {
            return Err(RdrError::InvalidAttributes);
        }
    }
    let decoded = ResourceDescription {
        instance_id: record.instance_id,
        critical: record.flags & RECORD_FLAG_CRITICAL != 0,
        resource_id: g64(b, 24),
        resource_kind: g16(b, 32),
        locator_kind: g16(b, 34),
        address_space_id: g16(b, 36),
        unit_id: g16(b, 38),
        locator_base: g64(b, 40),
        locator_length: g64(b, 48),
        classification: g16(b, 56),
        ownership_state: g16(b, 58),
        access_flags: g32(b, 60),
        sharing_policy: g16(b, 64),
        lifetime_class: g16(b, 66),
        release_event: g16(b, 68),
        owner_kind: g16(b, 70),
        owner_id: g64(b, 72),
        consumer_scope_id: g32(b, 80),
        resource_flags: g32(b, 84),
        alignment: g64(b, 88),
        granularity: g64(b, 96),
        attributes,
        relationships,
    };
    validate(&decoded)?;
    Ok(decoded)
}

/// Encodes one critical common CACHE_POLICY TLV from an already resolved
/// x86 effective memory type. The output is the exact 16-byte aligned TLV.
pub fn encode_x86_cache_policy_attribute(
    effective_memory_type: u8,
    out: &mut [u8],
) -> Result<usize, RdrError> {
    if out.len() < 16 {
        return Err(RdrError::BufferTooSmall);
    }
    let policy: u16 = match effective_memory_type {
        0 => 1, // UC
        1 => 2, // WC
        4 => 3, // WT
        5 => 4, // WP
        6 => 5, // WB
        7 => 6, // UC-
        _ => return Err(RdrError::InvalidAttributes),
    };
    out[..16].fill(0);
    out[0..2].copy_from_slice(&1u16.to_le_bytes()); // CACHE_POLICY
    out[2..4].copy_from_slice(&1u16.to_le_bytes()); // CRITICAL
    out[4..8].copy_from_slice(&2u32.to_le_bytes());
    out[8..10].copy_from_slice(&policy.to_le_bytes());
    Ok(16)
}

/// Resolves a uniform effective type for an entire physical extent and
/// directly emits its critical CACHE_POLICY TLV. This remains a TLV helper,
/// not a complete RDR resource producer.
pub fn encode_x86_cache_policy_for_extent(
    snapshot: &crate::paging::MtrrSnapshot,
    base: u64,
    length: u64,
    pat_msr: u64,
    pat_index: u8,
    out: &mut [u8],
) -> Result<usize, RdrError> {
    let memory_type = crate::paging::resolve_uniform_effective_memory_type(
        snapshot, base, length, pat_msr, pat_index,
    )
    .ok_or(RdrError::InvalidAttributes)?;
    encode_x86_cache_policy_attribute(memory_type, out)
}

/// x86_64 supplement: requires one CRITICAL effective CACHE_POLICY
/// attribute for RAM and memory-mapped DEVICE_MEMORY extents.
pub fn validate_x86_memory_cache_policy(
    resource: &ResourceDescription<'_>,
) -> Result<(), RdrError> {
    let needs_policy =
        resource.resource_kind == 1 || resource.locator_kind == 1 && resource.classification == 6;
    if !needs_policy {
        return Ok(());
    }
    let mut offset = 0usize;
    let mut found = 0usize;
    while offset < resource.attributes.len() {
        if resource.attributes.len() - offset < 8 {
            return Err(RdrError::InvalidAttributes);
        }
        let kind = g16(resource.attributes, offset);
        let flags = g16(resource.attributes, offset + 2);
        let len = g32(resource.attributes, offset + 4) as usize;
        let raw = 8usize.checked_add(len).ok_or(RdrError::SizeOverflow)?;
        let extent = align8(raw).ok_or(RdrError::SizeOverflow)?;
        let end = offset.checked_add(extent).ok_or(RdrError::SizeOverflow)?;
        if end > resource.attributes.len() {
            return Err(RdrError::InvalidAttributes);
        }
        if kind == 1 {
            found += 1;
            if len != 2 || flags & 1 == 0 {
                return Err(RdrError::InvalidAttributes);
            }
            let policy = g16(resource.attributes, offset + 8);
            if !(1..=6).contains(&policy) {
                return Err(RdrError::InvalidAttributes);
            }
        }
        offset = end;
    }
    if found == 1 {
        Ok(())
    } else {
        Err(RdrError::InvalidAttributes)
    }
}

/// Verifies that an ADDRESS_RANGE RDR is contained in exactly one MRID scope.
/// Identifier and opaque locators are intentionally not matched to coverage.
pub fn validate_coverage(
    resource: &ResourceDescription<'_>,
    coverage: &[super::mrid::CoverageEntry],
) -> Result<(), RdrError> {
    if resource.locator_kind != 1 {
        return Ok(());
    }
    let end = resource
        .locator_base
        .checked_add(resource.locator_length)
        .ok_or(RdrError::InvalidLocator)?;
    let mut matches = 0usize;
    for scope in coverage.iter().copied() {
        if scope.address_space_id != resource.address_space_id {
            continue;
        }
        let contains = match scope.coverage_kind {
            1 => true,
            2 => {
                let scope_end = scope
                    .scope_base
                    .checked_add(scope.scope_length)
                    .ok_or(RdrError::InvalidLocator)?;
                resource.locator_base >= scope.scope_base && end <= scope_end
            }
            _ => false,
        };
        if contains {
            matches += 1;
        }
    }
    if matches == 1 {
        Ok(())
    } else {
        Err(RdrError::InvalidLocator)
    }
}

fn validate(r: &ResourceDescription<'_>) -> Result<(), RdrError> {
    if r.instance_id == 0 || r.resource_id == 0 {
        return Err(RdrError::InvalidIdentity);
    }
    if !(1..=6).contains(&r.resource_kind)
        || !(1..=2).contains(&r.locator_kind) && r.locator_kind != 4
        || r.classification > 8
        || r.ownership_state > 4
        || r.sharing_policy > 5
        || r.lifetime_class > 7
        || r.release_event > 5
        || r.owner_kind > 6
        || r.consumer_scope_id != 0
    {
        return Err(RdrError::InvalidEnum);
    }
    if r.access_flags & !0x7f != 0 || r.resource_flags & !0xff != 0 {
        return Err(RdrError::InvalidAccess);
    }
    match r.locator_kind {
        1 => {
            let valid_unit = match r.address_space_id {
                1 | 2 | 3 | 5 => r.unit_id == 1, // BYTE
                4 => r.unit_id == 3,             // IO_PORT
                _ => false,                      // Unknown/extension address spaces need a binding.
            };
            if !valid_unit
                || r.locator_length == 0
                || r.locator_base.checked_add(r.locator_length).is_none()
                || r.resource_flags & 1 == 0
            {
                return Err(RdrError::InvalidLocator);
            }
        }
        2 => {
            if r.address_space_id != 0
                || !matches!(r.unit_id, 2 | 3)
                || r.locator_length == 0
                || r.locator_base.checked_add(r.locator_length).is_none()
                || r.resource_flags & 1 == 0
            {
                return Err(RdrError::InvalidLocator);
            }
        }
        4 => {
            if r.address_space_id != 0
                || r.unit_id != 0
                || r.locator_length != 0
                || r.alignment != 0
                || r.granularity != 0
                || r.resource_flags & 1 != 0
            {
                return Err(RdrError::InvalidLocator);
            }
        }
        _ => return Err(RdrError::InvalidLocator),
    }
    if r.alignment != 0 && r.locator_kind != 4 && !r.locator_base.is_multiple_of(r.alignment)
        || r.granularity != 0
            && (!r.locator_base.is_multiple_of(r.granularity)
                || !r.locator_length.is_multiple_of(r.granularity))
    {
        return Err(RdrError::InvalidAlignment);
    }
    if r.owner_kind == 0 && r.owner_id != 0
        || r.owner_id == 0 && !(r.ownership_state == 2 && r.owner_kind == 5) && r.owner_kind != 0
    {
        return Err(RdrError::InvalidOwnership);
    }
    match r.ownership_state {
        0 if r.owner_kind != 0 || r.owner_id != 0 => return Err(RdrError::InvalidOwnership),
        1 if r.owner_kind == 0 || r.owner_kind == 5 => return Err(RdrError::InvalidOwnership),
        2 if r.owner_kind != 5 => return Err(RdrError::InvalidOwnership),
        3 if r.owner_kind == 0 || r.sharing_policy == 0 || r.sharing_policy == 5 => {
            return Err(RdrError::InvalidOwnership);
        }
        4 if !matches!(r.owner_kind, 2..=4 | 6) => return Err(RdrError::InvalidOwnership),
        _ => {}
    }
    if r.sharing_policy == 1 && r.access_flags & 2 != 0
        || r.access_flags & 4 != 0 && r.resource_kind != 1
        || r.access_flags & 0x10 != 0
            && (r.resource_kind != 1 || r.classification != 1 || r.ownership_state != 2)
        || r.access_flags & 0x20 != 0
            && (r.ownership_state != 2 || !matches!(r.lifetime_class, 2..=6))
        || r.resource_flags & (1 << 3) != 0 && r.access_flags & (1 << 3) == 0
        || r.resource_flags & (1 << 5) != 0
            && (r.resource_kind != 1 || r.resource_flags & (1 << 4) == 0)
    {
        return Err(RdrError::InvalidAccess);
    }
    match r.lifetime_class {
        0 | 1 | 7 if r.release_event != 0 || r.access_flags & 0x20 != 0 => {
            return Err(RdrError::InvalidLifetime);
        }
        2 if !matches!(r.release_event, 0 | 4) => return Err(RdrError::InvalidLifetime),
        3 if r.release_event != 1 => return Err(RdrError::InvalidLifetime),
        4 if r.release_event != 2 => return Err(RdrError::InvalidLifetime),
        5 if r.release_event != 3 => return Err(RdrError::InvalidLifetime),
        6 if !matches!(r.release_event, 4 | 5) => return Err(RdrError::InvalidLifetime),
        _ => {}
    }
    validate_attributes(r)?;
    validate_relationships(r.relationships, r.resource_id)?;
    let release_authorities = r
        .relationships
        .as_chunks::<RDR_RELATIONSHIP_SIZE>()
        .0
        .iter()
        .map(|entry| entry.as_slice())
        .filter(|entry| g16(entry, 8) == 6)
        .count();
    if (r.lifetime_class == 6 && r.release_event == 5 && release_authorities != 1)
        || ((r.lifetime_class != 6 || r.release_event != 5) && release_authorities != 0)
    {
        return Err(RdrError::InvalidLifetime);
    }
    Ok(())
}

fn validate_attributes(r: &ResourceDescription<'_>) -> Result<(), RdrError> {
    let b = r.attributes;
    let mut o = 0usize;
    let mut prev = 0u16;
    let mut count = 0usize;
    let mut previous_artifact_id = 0u64;
    let mut artifact_count = 0usize;
    let mut subsystem_count = 0usize;
    let mut future_owner_count = 0usize;
    let mut has_max_address = false;
    let mut has_suballocation_alignment = false;
    while o < b.len() {
        count += 1;
        if count > RDR_MAX_VARIABLE_ENTRIES || b.len() - o < 8 {
            return Err(RdrError::InvalidAttributes);
        }
        let k = g16(b, o);
        let f = g16(b, o + 2);
        let n = g32(b, o + 4) as usize;
        if k == 0
            || k < prev
            || f & !1 != 0
            || k == prev && k != 11
            || (14..=0x7fff).contains(&k)
            || k >= 0x8000 && f & 1 != 0
        {
            return Err(RdrError::InvalidAttributes);
        }
        let raw = 8usize.checked_add(n).ok_or(RdrError::SizeOverflow)?;
        let extent = align8(raw).ok_or(RdrError::SizeOverflow)?;
        let end = o.checked_add(extent).ok_or(RdrError::SizeOverflow)?;
        if end > b.len() || b[o + raw..end].iter().any(|v| *v != 0) {
            return Err(RdrError::InvalidAttributes);
        }
        let expected = match k {
            1 | 3 | 4 | 5 | 7 | 10 => Some(2),
            6 => Some(4),
            8 | 9 | 11 => Some(8),
            12 => Some(16),
            13 => Some(48),
            2 => return Err(RdrError::InvalidAttributes),
            _ => None,
        };
        if expected.is_some_and(|v| v != n) || matches!(k, 11..=13) && f & 1 == 0 {
            return Err(RdrError::InvalidAttributes);
        }
        match k {
            8 => {
                has_suballocation_alignment = true;
                let alignment = g64(b, o + 8);
                if alignment == 0 || r.resource_kind != 1 {
                    return Err(RdrError::InvalidAttributes);
                }
            }
            9 => {
                has_max_address = true;
                let max_address = g64(b, o + 8);
                if r.locator_kind != 1 || r.address_space_id == 0 || max_address <= r.locator_base {
                    return Err(RdrError::InvalidAttributes);
                }
            }
            11 => {
                let id = g64(b, o + 8);
                if id == 0 || id <= previous_artifact_id {
                    return Err(RdrError::InvalidAttributes);
                }
                previous_artifact_id = id;
                artifact_count += 1;
            }
            12 => {
                subsystem_count += 1;
                if g32(b, o + 8) == 0
                    || g16(b, o + 12) == 0
                    || g16(b, o + 14) != 0
                    || g64(b, o + 16) == 0
                {
                    return Err(RdrError::InvalidAttributes);
                }
            }
            13 => {
                future_owner_count += 1;
                let state = g16(b, o + 8);
                let owner_kind = g16(b, o + 10);
                let event = g16(b, o + 12);
                let sharing = g16(b, o + 14);
                let owner_id = g64(b, o + 16);
                let access = g32(b, o + 24);
                let authority_kind = g16(b, o + 28);
                let authority_id = g64(b, o + 32);
                let contract_registry = g32(b, o + 40);
                let contract_version = g16(b, o + 44);
                let contract_id = g64(b, o + 48);
                if state > 4
                    || sharing > 5
                    || owner_kind > 6
                    || authority_kind == 0
                    || authority_kind > 6
                    || authority_id == 0
                    || g16(b, o + 30) != 0
                    || g16(b, o + 46) != 0
                    || access & !0x7f != 0
                {
                    return Err(RdrError::InvalidAttributes);
                }
                match state {
                    0 if owner_kind != 0 || owner_id != 0 || sharing != 5 || access != 0 => {
                        return Err(RdrError::InvalidAttributes);
                    }
                    1 if owner_kind == 0 || owner_kind == 5 || owner_id == 0 => {
                        return Err(RdrError::InvalidAttributes);
                    }
                    2 if owner_kind != 5 => return Err(RdrError::InvalidAttributes),
                    3 if owner_kind == 0 || owner_id == 0 || sharing == 0 || sharing == 5 => {
                        return Err(RdrError::InvalidAttributes);
                    }
                    4 if !matches!(owner_kind, 2..=4 | 6) || owner_id == 0 => {
                        return Err(RdrError::InvalidAttributes);
                    }
                    _ => {}
                }
                if sharing == 1 && access & 2 != 0
                    || access & 4 != 0 && r.resource_kind != 1
                    || access & 0x10 != 0
                        && (r.resource_kind != 1 || r.classification != 1 || state != 2)
                    || access & 0x20 != 0 && (state != 2 || !matches!(r.lifetime_class, 2..=6))
                    || r.resource_flags & (1 << 3) != 0 && access & (1 << 3) == 0
                    || event == 0
                    || (7..=0x7fff).contains(&event)
                {
                    return Err(RdrError::InvalidAttributes);
                }
                if matches!(event, 1 | 2) {
                    if contract_registry != 0 || contract_version != 0 || contract_id != 0 {
                        return Err(RdrError::InvalidAttributes);
                    }
                } else if !(3..=6).contains(&event)
                    || contract_registry == 0
                    || contract_version == 0
                    || contract_id == 0
                {
                    return Err(RdrError::InvalidAttributes);
                }
            }
            _ => {}
        }
        prev = k;
        o = end;
    }
    if has_max_address && r.locator_kind != 1
        || has_suballocation_alignment && r.resource_kind != 1
        || future_owner_count > 1
        || subsystem_count > 1
        || (r.lifetime_class == 4) != (artifact_count != 0)
        || (r.lifetime_class == 5) != (subsystem_count == 1)
        || (r.lifetime_class != 4 && artifact_count != 0)
        || (r.lifetime_class != 5 && subsystem_count != 0)
    {
        return Err(RdrError::InvalidAttributes);
    }
    Ok(())
}

/// One direct KAD/RAD artifact-to-resource reference supplied by the
/// cross-record index builder. Entries are sorted by (resource_id, artifact_id).
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct ArtifactResourceReference {
    pub resource_id: u64,
    pub artifact_id: u64,
}

/// Checks that each UNTIL_ARTIFACT_CONSUMED RDR names exactly the complete
/// set of artifacts that directly reference it. The caller must build this
/// index from all KAD/RAD payload-resource and source-copy references.
pub fn validate_artifact_release_sets(
    resources: &[ResourceDescription<'_>],
    references: &[ArtifactResourceReference],
) -> Result<(), RdrError> {
    if resources.is_empty()
        || resources.len() > RDR_MAX_VARIABLE_ENTRIES
        || references.len() > RDR_MAX_VARIABLE_ENTRIES
    {
        return Err(RdrError::InvalidAttributes);
    }
    let mut previous = (0u64, 0u64);
    for (index, reference) in references.iter().copied().enumerate() {
        if reference.resource_id == 0
            || reference.artifact_id == 0
            || index != 0 && (reference.resource_id, reference.artifact_id) <= previous
        {
            return Err(RdrError::InvalidAttributes);
        }
        if !resources
            .iter()
            .any(|r| r.resource_id == reference.resource_id)
        {
            return Err(RdrError::InvalidRelationships);
        }
        previous = (reference.resource_id, reference.artifact_id);
    }
    for resource in resources {
        let mut offset = 0usize;
        let mut reference_index =
            references.partition_point(|r| r.resource_id < resource.resource_id);
        let mut declared_count = 0usize;
        while offset < resource.attributes.len() {
            let kind = g16(resource.attributes, offset);
            let len = g32(resource.attributes, offset + 4) as usize;
            let extent = align8(8usize.checked_add(len).ok_or(RdrError::SizeOverflow)?)
                .ok_or(RdrError::SizeOverflow)?;
            if kind == 11 {
                let declared_id = g64(resource.attributes, offset + 8);
                if reference_index >= references.len()
                    || references[reference_index].resource_id != resource.resource_id
                    || references[reference_index].artifact_id != declared_id
                {
                    return Err(RdrError::InvalidAttributes);
                }
                declared_count += 1;
                reference_index += 1;
            }
            offset = offset.checked_add(extent).ok_or(RdrError::SizeOverflow)?;
        }
        let actual_count = references[reference_index..]
            .iter()
            .take_while(|r| r.resource_id == resource.resource_id)
            .count();
        if (actual_count != 0 || resource.lifetime_class == 4)
            && (resource.lifetime_class != 4 || declared_count == 0 || actual_count != 0)
        {
            return Err(RdrError::InvalidAttributes);
        }
    }
    Ok(())
}

/// Validates references and graph invariants across a complete RDR set.
/// Caller-provided scratch keeps the no-allocation producer path bounded.
/// The three scratch slices must each have at least `resources.len()` entries.
/// Decodes every RDR in a handoff and validates its MRID scope, x86 cache
/// policy, resource-ID graph, aliases, and physical range overlaps.
pub fn validate_rdr_record_set<'a>(
    records: &[Option<super::record::RecordView<'a>>],
    coverage: &[super::mrid::CoverageEntry],
    resources: &mut [ResourceDescription<'a>],
    states: &mut [u8],
    stack_nodes: &mut [usize],
    stack_edges: &mut [usize],
) -> Result<usize, RdrError> {
    let count = records
        .iter()
        .flatten()
        .filter(|record| record.type_id == RDR_TYPE_ID)
        .count();
    if count == 0 || count > RDR_MAX_VARIABLE_ENTRIES || resources.len() < count {
        return Err(RdrError::InvalidIdentity);
    }
    let mut has_critical = false;
    for (out, view) in records
        .iter()
        .flatten()
        .filter(|record| record.type_id == RDR_TYPE_ID)
        .enumerate()
    {
        let resource = decode_record(*view)?;
        has_critical |= resource.critical;
        validate_coverage(&resource, coverage)?;
        validate_x86_memory_cache_policy(&resource)?;
        resources[out] = resource;
    }
    if !has_critical {
        return Err(RdrError::InvalidIdentity);
    }
    validate_resource_set(&resources[..count], states, stack_nodes, stack_edges)?;
    Ok(count)
}

pub fn validate_resource_set(
    resources: &[ResourceDescription<'_>],
    states: &mut [u8],
    stack_nodes: &mut [usize],
    stack_edges: &mut [usize],
) -> Result<(), RdrError> {
    let n = resources.len();
    if n == 0
        || n > RDR_MAX_VARIABLE_ENTRIES
        || states.len() < n
        || stack_nodes.len() < n
        || stack_edges.len() < n
    {
        return Err(RdrError::InvalidRelationships);
    }
    for i in 0..n {
        for j in 0..i {
            if resources[i].resource_id == resources[j].resource_id {
                return Err(RdrError::InvalidIdentity);
            }
        }
        for rel in resources[i]
            .relationships
            .as_chunks::<RDR_RELATIONSHIP_SIZE>()
            .0
            .iter()
            .map(|entry| entry.as_slice())
        {
            let target = g64(rel, 0);
            let mut target_index = None;
            for (index, candidate) in resources.iter().enumerate() {
                if candidate.resource_id == target {
                    if target_index.is_some() {
                        return Err(RdrError::InvalidIdentity);
                    }
                    target_index = Some(index);
                }
            }
            let target_index = target_index.ok_or(RdrError::InvalidRelationships)?;
            let kind = g16(rel, 8);
            if kind == 3 {
                let source = &resources[i];
                let target_resource = &resources[target_index];
                let reverse = target_resource
                    .relationships
                    .as_chunks::<RDR_RELATIONSHIP_SIZE>()
                    .0
                    .iter()
                    .map(|entry| entry.as_slice())
                    .any(|entry| g16(entry, 8) == 3 && g64(entry, 0) == source.resource_id);
                let address_alias_is_proven = source.locator_kind != 1
                    || target_resource.locator_kind != 1
                    || source.address_space_id == target_resource.address_space_id
                        && source.unit_id == target_resource.unit_id
                        && source.locator_base == target_resource.locator_base
                        && source.locator_length == target_resource.locator_length;
                if !reverse
                    || !address_alias_is_proven
                    || !alias_compatible(source, target_resource)
                {
                    return Err(RdrError::InvalidRelationships);
                }
            }
        }
    }
    validate_address_range_overlaps(resources)?;
    // Detect cycles in CONTAINS, PARTITION_OF, DEPENDS_ON and BACKING_RESOURCE.
    for kind in [1u16, 2, 4, 7] {
        states[..n].fill(0);
        for root in 0..n {
            if states[root] != 0 {
                continue;
            }
            let mut depth = 1usize;
            stack_nodes[0] = root;
            stack_edges[0] = 0;
            states[root] = 1;
            while depth != 0 {
                let frame = depth - 1;
                let node = stack_nodes[frame];
                let rels = resources[node].relationships;
                let mut next = None;
                while stack_edges[frame] < rels.len() / RDR_RELATIONSHIP_SIZE {
                    let offset = stack_edges[frame] * RDR_RELATIONSHIP_SIZE;
                    stack_edges[frame] += 1;
                    if g16(rels, offset + 8) == kind {
                        let id = g64(rels, offset);
                        next = resources.iter().position(|r| r.resource_id == id);
                        break;
                    }
                }
                if let Some(target) = next {
                    match states[target] {
                        1 => return Err(RdrError::InvalidRelationships),
                        0 => {
                            if depth == n {
                                return Err(RdrError::InvalidRelationships);
                            }
                            states[target] = 1;
                            stack_nodes[depth] = target;
                            stack_edges[depth] = 0;
                            depth += 1;
                        }
                        _ => {}
                    }
                } else {
                    states[node] = 2;
                    depth -= 1;
                }
            }
        }
    }
    Ok(())
}

fn alias_compatible(a: &ResourceDescription<'_>, b: &ResourceDescription<'_>) -> bool {
    a.resource_kind == b.resource_kind
        && a.classification == b.classification
        && a.ownership_state == b.ownership_state
        && a.owner_kind == b.owner_kind
        && a.owner_id == b.owner_id
        && a.access_flags == b.access_flags
        && a.sharing_policy == b.sharing_policy
        && a.lifetime_class == b.lifetime_class
        && a.release_event == b.release_event
        && (a.locator_kind != 1 || b.locator_kind != 1 || a.locator_length == b.locator_length)
        && effective_cache_policy(a) == effective_cache_policy(b)
}

fn effective_cache_policy(resource: &ResourceDescription<'_>) -> Option<u16> {
    let mut offset = 0usize;
    while offset < resource.attributes.len() {
        if resource.attributes.len() - offset < 8 {
            return None;
        }
        let kind = g16(resource.attributes, offset);
        let len = g32(resource.attributes, offset + 4) as usize;
        let extent = align8(8usize.checked_add(len)?)?;
        let end = offset.checked_add(extent)?;
        if end > resource.attributes.len() {
            return None;
        }
        if kind == 1 {
            if len != 2 {
                return None;
            }
            return Some(g16(resource.attributes, offset + 8));
        }
        offset = end;
    }
    None
}

/// Rejects unexplained intersections between ADDRESS_RANGE resources.
/// Numeric addresses are compared only within an identical address-space/unit pair.
fn validate_address_range_overlaps(resources: &[ResourceDescription<'_>]) -> Result<(), RdrError> {
    for i in 0..resources.len() {
        let a = &resources[i];
        if a.locator_kind != 1 {
            continue;
        }
        let a_end = a
            .locator_base
            .checked_add(a.locator_length)
            .ok_or(RdrError::InvalidLocator)?;
        for b in resources.iter().skip(i + 1) {
            if b.locator_kind != 1
                || a.address_space_id != b.address_space_id
                || a.unit_id != b.unit_id
            {
                continue;
            }
            let b_end = b
                .locator_base
                .checked_add(b.locator_length)
                .ok_or(RdrError::InvalidLocator)?;
            if a.locator_base >= b_end || b.locator_base >= a_end {
                continue;
            }

            let a_contains_b = a.locator_base < b.locator_base && a_end > b_end;
            let b_contains_a = b.locator_base < a.locator_base && b_end > a_end;
            let equal = a.locator_base == b.locator_base && a_end == b_end;
            let a_contains_link = has_relationship(a, b.resource_id, 1);
            let a_partition_link = has_relationship(a, b.resource_id, 2);
            let b_contains_link = has_relationship(b, a.resource_id, 1);
            let b_partition_link = has_relationship(b, a.resource_id, 2);
            let alias = has_relationship(a, b.resource_id, 3)
                && has_relationship(b, a.resource_id, 3)
                && alias_compatible(a, b);

            let explained_containment = a_contains_b && (a_contains_link || b_partition_link)
                || b_contains_a && (b_contains_link || a_partition_link);
            if !(alias && equal || explained_containment) {
                return Err(RdrError::InvalidRelationships);
            }
        }
    }
    Ok(())
}

fn has_relationship(
    resource: &ResourceDescription<'_>,
    target_id: u64,
    relationship_kind: u16,
) -> bool {
    resource
        .relationships
        .as_chunks::<RDR_RELATIONSHIP_SIZE>()
        .0
        .iter()
        .map(|entry| entry.as_slice())
        .any(|entry| g64(entry, 0) == target_id && g16(entry, 8) == relationship_kind)
}
fn validate_relationships(b: &[u8], resource_id: u64) -> Result<(), RdrError> {
    if !b.len().is_multiple_of(24) || b.len() / 24 > 4096 {
        return Err(RdrError::InvalidRelationships);
    }
    for (i, e) in b
        .as_chunks::<24>()
        .0
        .iter()
        .map(|entry| entry.as_slice())
        .enumerate()
    {
        // ABI 1.0 common relationships use global scope (zero); extension
        // scopes are not accepted until a corresponding contract is known.
        if g64(e, 0) == 0
            || g64(e, 0) == resource_id
            || !(1..=7).contains(&g16(e, 8))
            || g16(e, 10) & !1 != 0
            || g32(e, 12) != 0
            || g64(e, 16) != 0
            || b.as_chunks::<24>()
                .0
                .iter()
                .map(|entry| entry.as_slice())
                .take(i)
                .any(|p| p == e)
        {
            return Err(RdrError::InvalidRelationships);
        }
    }
    Ok(())
}
fn align8(v: usize) -> Option<usize> {
    v.checked_add(7).map(|x| x & !7)
}
fn g16(b: &[u8], o: usize) -> u16 {
    u16::from_le_bytes([b[o], b[o + 1]])
}
fn g32(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}
fn g64(b: &[u8], o: usize) -> u64 {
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
    fn sample<'a>() -> ResourceDescription<'a> {
        ResourceDescription {
            instance_id: 5,
            critical: true,
            resource_id: 0x100,
            resource_kind: 1,
            locator_kind: 1,
            address_space_id: 1,
            unit_id: 1,
            locator_base: 0x20_0000,
            locator_length: 0x4000,
            classification: 3,
            ownership_state: 2,
            access_flags: 0x0b,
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
        }
    }
    #[test]
    fn exact_fixed_payload() {
        let mut b = [0u8; 256];
        let n = sample().encode(&mut b).unwrap();
        assert_eq!(n, 136);
        assert_eq!(&b[..4], &5u32.to_le_bytes());
        assert_eq!(&b[24..32], &0x100u64.to_le_bytes());
        assert_eq!(&b[134..136], &[0; 2]);
    }
    #[test]
    fn rejects_unregistered_address_space_and_unit_pairs() {
        let mut x = sample();
        x.address_space_id = 6;
        assert_eq!(x.encode(&mut [0; 256]), Err(RdrError::InvalidLocator));
        let mut x = sample();
        x.address_space_id = 4;
        x.unit_id = 1;
        assert_eq!(x.encode(&mut [0; 256]), Err(RdrError::InvalidLocator));
        let mut x = sample();
        x.locator_kind = 2;
        x.address_space_id = 0;
        x.unit_id = 1;
        assert_eq!(x.encode(&mut [0; 256]), Err(RdrError::InvalidLocator));
    }
    #[test]
    fn rejects_reserved_classification_registry_gap() {
        let mut x = sample();
        x.classification = 9;
        assert_eq!(x.encode(&mut [0; 256]), Err(RdrError::InvalidEnum));
        let mut x = sample();
        x.classification = 0x7fff;
        assert_eq!(x.encode(&mut [0; 256]), Err(RdrError::InvalidEnum));
        let mut x = sample();
        x.classification = 0x8000;
        assert_eq!(x.encode(&mut [0; 256]), Err(RdrError::InvalidEnum));
    }
    #[test]
    fn rejects_overflow_and_bad_owner() {
        let mut x = sample();
        x.locator_base = u64::MAX - 2;
        assert_eq!(x.encode(&mut [0; 256]), Err(RdrError::InvalidLocator));
        let mut x = sample();
        x.owner_kind = 1;
        assert_eq!(x.encode(&mut [0; 256]), Err(RdrError::InvalidOwnership));
    }
    #[test]
    fn enforces_resource_flag_and_access_contracts() {
        let mut x = sample();
        x.access_flags &= !(1 << 3);
        x.resource_flags |= 1 << 3;
        assert_eq!(x.encode(&mut [0; 256]), Err(RdrError::InvalidAccess));
        let mut x = sample();
        x.resource_flags |= 1 << 5;
        assert_eq!(x.encode(&mut [0; 256]), Err(RdrError::InvalidAccess));
        let mut x = sample();
        x.access_flags |= 1 << 4;
        x.classification = 2;
        assert_eq!(x.encode(&mut [0; 256]), Err(RdrError::InvalidAccess));
        let mut x = sample();
        x.access_flags |= 1 << 5;
        x.lifetime_class = 3;
        x.release_event = 0;
        assert_eq!(x.encode(&mut [0; 256]), Err(RdrError::InvalidLifetime));
    }
    #[test]
    fn accepts_kernel_lifetime_reclaim_only_with_explicit_release() {
        let mut x = sample();
        x.access_flags |= 1 << 5;
        x.release_event = 4;
        assert!(x.encode(&mut [0; 256]).is_ok());
    }
    #[test]
    fn x86_ram_requires_critical_effective_cache_policy() {
        let mut attr = [0u8; 16];
        attr[..2].copy_from_slice(&1u16.to_le_bytes());
        attr[2..4].copy_from_slice(&1u16.to_le_bytes());
        attr[4..8].copy_from_slice(&2u32.to_le_bytes());
        attr[8..10].copy_from_slice(&5u16.to_le_bytes());
        let mut x = sample();
        x.attributes = &attr;
        assert_eq!(validate_x86_memory_cache_policy(&x), Ok(()));
        attr[2..4].copy_from_slice(&0u16.to_le_bytes());
        let mut x = sample();
        x.attributes = &attr;
        assert_eq!(
            validate_x86_memory_cache_policy(&x),
            Err(RdrError::InvalidAttributes)
        );
        x.attributes = &[];
        assert_eq!(
            validate_x86_memory_cache_policy(&x),
            Err(RdrError::InvalidAttributes)
        );
    }
    #[test]
    fn requires_exactly_one_mrid_scope_for_address_ranges() {
        let full = super::super::mrid::CoverageEntry {
            address_space_id: 1,
            coverage_kind: 1,
            completeness: 1,
            provenance_kind: 2,
            scope_base: 0,
            scope_length: 0,
            provenance_source_id: 0,
        };
        let mut x = sample();
        assert_eq!(validate_coverage(&x, &[full]), Ok(()));
        let bounded = super::super::mrid::CoverageEntry {
            coverage_kind: 2,
            scope_base: 0x20_0000,
            scope_length: 0x1000,
            ..full
        };
        assert_eq!(
            validate_coverage(&x, &[bounded]),
            Err(RdrError::InvalidLocator)
        );
        x.locator_length = 0x800;
        assert_eq!(validate_coverage(&x, &[bounded]), Ok(()));
        x.locator_base = 0x20_0800;
        let adjacent = super::super::mrid::CoverageEntry {
            scope_base: 0x20_0800,
            scope_length: 0x1000,
            ..bounded
        };
        assert_eq!(
            validate_coverage(&x, &[bounded, adjacent]),
            Err(RdrError::InvalidLocator)
        );
    }
    #[test]
    fn rejects_unsupported_relationship_scope() {
        let mut rel = [0u8; 24];
        rel[..8].copy_from_slice(&0x200u64.to_le_bytes());
        rel[8..10].copy_from_slice(&1u16.to_le_bytes());
        rel[12..16].copy_from_slice(&1u32.to_le_bytes());
        let mut x = sample();
        x.relationships = &rel;
        assert_eq!(x.encode(&mut [0; 256]), Err(RdrError::InvalidRelationships));
    }
    #[test]
    fn rejects_self_relationship() {
        let mut rel = [0u8; 24];
        rel[..8].copy_from_slice(&0x100u64.to_le_bytes());
        rel[8..10].copy_from_slice(&1u16.to_le_bytes());
        let mut x = sample();
        x.relationships = &rel;
        assert_eq!(x.encode(&mut [0; 256]), Err(RdrError::InvalidRelationships));
    }
    #[test]
    fn rejects_reserved_and_unsupported_critical_attributes() {
        let mut attr = [0u8; 16];
        attr[..2].copy_from_slice(&14u16.to_le_bytes());
        let mut x = sample();
        x.attributes = &attr;
        assert_eq!(x.encode(&mut [0; 256]), Err(RdrError::InvalidAttributes));
        attr[..2].copy_from_slice(&0x8000u16.to_le_bytes());
        attr[2..4].copy_from_slice(&1u16.to_le_bytes());
        let mut x = sample();
        x.attributes = &attr;
        assert_eq!(x.encode(&mut [0; 256]), Err(RdrError::InvalidAttributes));
    }
    #[test]
    fn validates_relationships() {
        let mut rel = [0u8; 24];
        rel[..8].copy_from_slice(&0x200u64.to_le_bytes());
        rel[8..10].copy_from_slice(&1u16.to_le_bytes());
        let mut x = sample();
        x.relationships = &rel;
        let mut b = [0u8; 256];
        assert_eq!(x.encode(&mut b).unwrap(), 160);
        rel[16] = 1;
        let mut x = sample();
        x.relationships = &rel;
        assert_eq!(x.encode(&mut b), Err(RdrError::InvalidRelationships));
    }
    #[test]
    fn validates_artifact_release_targets_are_sorted_and_nonzero() {
        let mut attr = [0u8; 32];
        for (i, id) in [7u64, 9].iter().enumerate() {
            let o = i * 16;
            attr[o..o + 2].copy_from_slice(&11u16.to_le_bytes());
            attr[o + 2..o + 4].copy_from_slice(&1u16.to_le_bytes());
            attr[o + 4..o + 8].copy_from_slice(&8u32.to_le_bytes());
            attr[o + 8..o + 16].copy_from_slice(&id.to_le_bytes());
        }
        let mut x = sample();
        x.lifetime_class = 4;
        x.release_event = 2;
        x.attributes = &attr;
        assert!(x.encode(&mut [0; 256]).is_ok());
        attr[24..32].copy_from_slice(&7u64.to_le_bytes());
        let mut x = sample();
        x.lifetime_class = 4;
        x.release_event = 2;
        x.attributes = &attr;
        assert_eq!(x.encode(&mut [0; 256]), Err(RdrError::InvalidAttributes));
        attr[24..32].copy_from_slice(&0u64.to_le_bytes());
        let mut x = sample();
        x.lifetime_class = 4;
        x.release_event = 2;
        x.attributes = &attr;
        assert_eq!(x.encode(&mut [0; 256]), Err(RdrError::InvalidAttributes));
    }
    #[test]
    fn validates_subsystem_release_target_tuple() {
        let mut attr = [0u8; 24];
        attr[..2].copy_from_slice(&12u16.to_le_bytes());
        attr[2..4].copy_from_slice(&1u16.to_le_bytes());
        attr[4..8].copy_from_slice(&16u32.to_le_bytes());
        attr[8..12].copy_from_slice(&1u32.to_le_bytes());
        attr[12..14].copy_from_slice(&1u16.to_le_bytes());
        attr[16..24].copy_from_slice(&3u64.to_le_bytes());
        let mut x = sample();
        x.lifetime_class = 5;
        x.release_event = 3;
        x.attributes = &attr;
        assert!(x.encode(&mut [0; 256]).is_ok());
        attr[14..16].copy_from_slice(&1u16.to_le_bytes());
        let mut x = sample();
        x.lifetime_class = 5;
        x.release_event = 3;
        x.attributes = &attr;
        assert_eq!(x.encode(&mut [0; 256]), Err(RdrError::InvalidAttributes));
    }
    #[test]
    fn explicit_external_release_requires_one_authority_relationship() {
        let mut rel = [0u8; 24];
        rel[..8].copy_from_slice(&0x200u64.to_le_bytes());
        rel[8..10].copy_from_slice(&6u16.to_le_bytes());
        let mut x = sample();
        x.lifetime_class = 6;
        x.release_event = 5;
        x.relationships = &rel;
        assert!(x.encode(&mut [0; 256]).is_ok());
        x.relationships = &[];
        assert_eq!(x.encode(&mut [0; 256]), Err(RdrError::InvalidLifetime));
    }
    #[test]
    fn validates_future_owner_tuple_and_reserved_fields() {
        let mut attr = [0u8; 56];
        attr[..2].copy_from_slice(&13u16.to_le_bytes());
        attr[2..4].copy_from_slice(&1u16.to_le_bytes());
        attr[4..8].copy_from_slice(&48u32.to_le_bytes());
        attr[8..10].copy_from_slice(&2u16.to_le_bytes()); // TRANSFERRED_TO_KERNEL
        attr[10..12].copy_from_slice(&5u16.to_le_bytes()); // KERNEL
        attr[12..14].copy_from_slice(&1u16.to_le_bytes()); // HANDOFF_COMPLETE
        attr[28..30].copy_from_slice(&2u16.to_le_bytes()); // authority kind
        attr[32..40].copy_from_slice(&1u64.to_le_bytes()); // authority id
        let mut x = sample();
        x.attributes = &attr;
        assert!(x.encode(&mut [0; 256]).is_ok());
        attr[30..32].copy_from_slice(&1u16.to_le_bytes());
        let mut x = sample();
        x.attributes = &attr;
        assert_eq!(x.encode(&mut [0; 256]), Err(RdrError::InvalidAttributes));
    }

    #[test]
    fn validates_complete_resource_reference_graph() {
        let mut a_rel = [0u8; 24];
        a_rel[..8].copy_from_slice(&0x200u64.to_le_bytes());
        a_rel[8..10].copy_from_slice(&4u16.to_le_bytes());
        let mut a = sample();
        a.relationships = &a_rel;
        let mut b = sample();
        b.resource_id = 0x200;
        b.locator_base = 0x30_0000;
        let resources = [a, b];
        let mut states = [0u8; 2];
        let mut nodes = [0usize; 2];
        let mut edges = [0usize; 2];
        assert_eq!(
            validate_resource_set(&resources, &mut states, &mut nodes, &mut edges),
            Ok(())
        );
        a_rel[..8].copy_from_slice(&0x300u64.to_le_bytes());
        let mut a = sample();
        a.relationships = &a_rel;
        a.relationships = &a_rel;
        let resources = [a, b];
        assert_eq!(
            validate_resource_set(&resources, &mut states, &mut nodes, &mut edges),
            Err(RdrError::InvalidRelationships)
        );
    }
    #[test]
    fn rejects_dependency_cycles_across_resources() {
        let mut ar = [0u8; 24];
        ar[..8].copy_from_slice(&0x200u64.to_le_bytes());
        ar[8..10].copy_from_slice(&4u16.to_le_bytes());
        let mut br = [0u8; 24];
        br[..8].copy_from_slice(&0x100u64.to_le_bytes());
        br[8..10].copy_from_slice(&4u16.to_le_bytes());
        let mut a = sample();
        a.relationships = &ar;
        let mut b = sample();
        b.resource_id = 0x200;
        b.relationships = &br;
        let resources = [a, b];
        let mut states = [0u8; 2];
        let mut nodes = [0usize; 2];
        let mut edges = [0usize; 2];
        assert_eq!(
            validate_resource_set(&resources, &mut states, &mut nodes, &mut edges),
            Err(RdrError::InvalidRelationships)
        );
    }
    #[test]
    fn rejects_asymmetric_alias_relationships() {
        let mut ar = [0u8; 24];
        ar[..8].copy_from_slice(&0x200u64.to_le_bytes());
        ar[8..10].copy_from_slice(&3u16.to_le_bytes());
        let mut a = sample();
        a.relationships = &ar;
        let mut b = sample();
        b.resource_id = 0x200;
        let resources = [a, b];
        let mut states = [0u8; 2];
        let mut nodes = [0usize; 2];
        let mut edges = [0usize; 2];
        assert_eq!(
            validate_resource_set(&resources, &mut states, &mut nodes, &mut edges),
            Err(RdrError::InvalidRelationships)
        );
    }

    #[test]
    fn validates_complete_artifact_release_reference_sets() {
        let mut attr = [0u8; 16];
        attr[..2].copy_from_slice(&11u16.to_le_bytes());
        attr[2..4].copy_from_slice(&1u16.to_le_bytes());
        attr[4..8].copy_from_slice(&8u32.to_le_bytes());
        attr[8..16].copy_from_slice(&7u64.to_le_bytes());
        let mut a = sample();
        a.lifetime_class = 4;
        a.release_event = 2;
        a.attributes = &attr;
        let refs = [ArtifactResourceReference {
            resource_id: 0x100,
            artifact_id: 7,
        }];
        assert_eq!(validate_artifact_release_sets(&[a], &refs), Ok(()));
        let extra = [
            ArtifactResourceReference {
                resource_id: 0x100,
                artifact_id: 7,
            },
            ArtifactResourceReference {
                resource_id: 0x100,
                artifact_id: 9,
            },
        ];
        assert_eq!(
            validate_artifact_release_sets(&[a], &extra),
            Err(RdrError::InvalidAttributes)
        );
        assert_eq!(
            validate_artifact_release_sets(&[a], &[]),
            Err(RdrError::InvalidAttributes)
        );
    }
    #[test]
    fn rejects_artifact_reference_to_unknown_resource() {
        let refs = [ArtifactResourceReference {
            resource_id: 0x999,
            artifact_id: 7,
        }];
        assert_eq!(
            validate_artifact_release_sets(&[sample()], &refs),
            Err(RdrError::InvalidRelationships)
        );
    }

    #[test]
    fn rejects_unexplained_address_range_overlaps_and_partial_aliases() {
        let mut a = sample();
        a.locator_length = 0x4000;
        let mut b = sample();
        b.resource_id = 0x200;
        b.locator_base = 0x20_1000;
        b.locator_length = 0x1000;
        let resources = [a, b];
        assert_eq!(
            validate_resource_set(&resources, &mut [0; 2], &mut [0; 2], &mut [0; 2]),
            Err(RdrError::InvalidRelationships)
        );
        b.locator_base = a.locator_base;
        b.locator_length = a.locator_length;
        let resources = [a, b];
        assert_eq!(
            validate_resource_set(&resources, &mut [0; 2], &mut [0; 2], &mut [0; 2]),
            Err(RdrError::InvalidRelationships)
        );
    }
    #[test]
    fn accepts_only_directionally_valid_strict_containment() {
        let mut rel = [0u8; 24];
        rel[..8].copy_from_slice(&0x200u64.to_le_bytes());
        rel[8..10].copy_from_slice(&1u16.to_le_bytes());
        let mut a = sample();
        a.relationships = &rel;
        let mut b = sample();
        b.resource_id = 0x200;
        b.locator_base = 0x20_1000;
        b.locator_length = 0x1000;
        let resources = [a, b];
        assert_eq!(
            validate_resource_set(&resources, &mut [0; 2], &mut [0; 2], &mut [0; 2]),
            Ok(())
        );
        rel[8..10].copy_from_slice(&2u16.to_le_bytes());
        let mut a = sample();
        a.relationships = &rel;
        let resources = [a, b];
        assert_eq!(
            validate_resource_set(&resources, &mut [0; 2], &mut [0; 2], &mut [0; 2]),
            Err(RdrError::InvalidRelationships)
        );
    }
    #[test]
    fn requires_symmetric_compatible_alias_for_equal_ranges() {
        let mut ar = [0u8; 24];
        ar[..8].copy_from_slice(&0x200u64.to_le_bytes());
        ar[8..10].copy_from_slice(&3u16.to_le_bytes());
        let mut br = [0u8; 24];
        br[..8].copy_from_slice(&0x100u64.to_le_bytes());
        br[8..10].copy_from_slice(&3u16.to_le_bytes());
        let mut a = sample();
        a.relationships = &ar;
        let mut b = sample();
        b.resource_id = 0x200;
        b.relationships = &br;
        let resources = [a, b];
        assert_eq!(
            validate_resource_set(&resources, &mut [0; 2], &mut [0; 2], &mut [0; 2]),
            Ok(())
        );
        b.relationships = &[];
        b.access_flags ^= 1;
        let resources = [a, b];
        assert_eq!(
            validate_resource_set(&resources, &mut [0; 2], &mut [0; 2], &mut [0; 2]),
            Err(RdrError::InvalidRelationships)
        );
    }
    #[test]
    fn rejects_alias_without_same_address_range_or_platform_contract() {
        let mut ar = [0u8; 24];
        ar[..8].copy_from_slice(&0x200u64.to_le_bytes());
        ar[8..10].copy_from_slice(&3u16.to_le_bytes());
        let mut br = [0u8; 24];
        br[..8].copy_from_slice(&0x100u64.to_le_bytes());
        br[8..10].copy_from_slice(&3u16.to_le_bytes());
        let mut a = sample();
        a.relationships = &ar;
        let mut b = sample();
        b.resource_id = 0x200;
        b.locator_base += 0x1000;
        b.relationships = &br;
        let resources = [a, b];
        assert_eq!(
            validate_resource_set(&resources, &mut [0; 2], &mut [0; 2], &mut [0; 2]),
            Err(RdrError::InvalidRelationships)
        );
        b.locator_base = a.locator_base;
        b.address_space_id = 2;
        let resources = [a, b];
        assert_eq!(
            validate_resource_set(&resources, &mut [0; 2], &mut [0; 2], &mut [0; 2]),
            Err(RdrError::InvalidRelationships)
        );
    }
    #[test]
    fn resolves_uniform_resource_cache_policy_before_tlv_encoding() {
        let mut ranges = [None; crate::paging::MAX_VARIABLE_MTRRS];
        ranges[0] = Some(crate::paging::VariableMtrrRange {
            base: 0x1000,
            length: 0x1000,
            memory_type: 1,
        });
        let snapshot = crate::paging::MtrrSnapshot {
            capabilities: crate::paging::MtrrCapabilities {
                variable_count: 1,
                fixed_supported: false,
                write_combining_supported: true,
                smrr_supported: false,
            },
            enabled: true,
            default_memory_type: 6,
            physical_address_bits: 36,
            fixed_ranges_enabled: false,
            variable_ranges: ranges,
            fixed_types: [0; 88],
        };
        let pat = 0x0007_0406_0007_0406;
        let mut out = [0u8; 16];
        assert_eq!(
            encode_x86_cache_policy_for_extent(&snapshot, 0x1000, 0x1000, pat, 0, &mut out),
            Ok(16)
        );
        assert_eq!(g16(&out, 8), 2);
        assert_eq!(
            encode_x86_cache_policy_for_extent(&snapshot, 0x1000, 0x2000, pat, 0, &mut out),
            Err(RdrError::InvalidAttributes)
        );
    }
    #[test]
    fn encodes_x86_effective_cache_policy_tlv_registry_values() {
        for (x86, common) in [(0u8, 1u16), (1, 2), (4, 3), (5, 4), (6, 5), (7, 6)] {
            let mut bytes = [0xaa; 16];
            assert_eq!(encode_x86_cache_policy_attribute(x86, &mut bytes), Ok(16));
            assert_eq!(g16(&bytes, 0), 1);
            assert_eq!(g16(&bytes, 2), 1);
            assert_eq!(g32(&bytes, 4), 2);
            assert_eq!(g16(&bytes, 8), common);
            assert!(bytes[10..].iter().all(|byte| *byte == 0));
        }
        assert_eq!(
            encode_x86_cache_policy_attribute(2, &mut [0; 16]),
            Err(RdrError::InvalidAttributes)
        );
        assert_eq!(
            encode_x86_cache_policy_attribute(6, &mut [0; 15]),
            Err(RdrError::BufferTooSmall)
        );
    }
    #[test]
    fn decodes_valid_wire_record_without_copying_variable_data() {
        let value = sample();
        let mut bytes = [0u8; 256];
        let size = value.encode(&mut bytes).unwrap();
        let view = super::super::record::RecordView {
            type_id: 5,
            schema_major: 1,
            schema_minor: 0,
            flags: RECORD_FLAG_CRITICAL,
            instance_id: value.instance_id,
            record: &bytes[..size],
        };
        let decoded = decode_record(view).unwrap();
        assert_eq!(decoded.resource_id, value.resource_id);
        assert_eq!(decoded.locator_base, value.locator_base);
        assert_eq!(decoded.locator_length, value.locator_length);
    }
}
