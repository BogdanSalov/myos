//! UBS 1.0 Memory/Resource Inventory Descriptor (MRID) encoder.
use super::record::{RECORD_FLAG_CRITICAL, RECORD_HEADER_SIZE, RecordHeader};

pub const MRID_TYPE_ID: u32 = 4;
pub const MRID_FIXED_PAYLOAD_SIZE: usize = 40;
pub const MRID_FIXED_END: usize = RECORD_HEADER_SIZE + MRID_FIXED_PAYLOAD_SIZE;
pub const MRID_COVERAGE_ENTRY_SIZE: usize = 40;
pub const MRID_MAX_COVERAGE_ENTRIES: usize = 4096;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum MridError {
    InvalidIdentity,
    InvalidRegistry,
    InvalidPolicy,
    InvalidCoverage,
    UnsortedCoverage,
    OverlappingCoverage,
    SizeOverflow,
    BufferTooSmall,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct CoverageEntry {
    pub address_space_id: u16,
    pub coverage_kind: u16,
    pub completeness: u16,
    pub provenance_kind: u16,
    pub scope_base: u64,
    pub scope_length: u64,
    pub provenance_source_id: u32,
}

impl CoverageEntry {
    fn validate(self) -> Result<(), MridError> {
        if self.address_space_id == 0
            || !(1..=2).contains(&self.coverage_kind)
            || !matches!(self.completeness, 0..=3)
            || !matches!(self.provenance_kind, 0..=7)
        {
            return Err(MridError::InvalidCoverage);
        }
        match self.coverage_kind {
            1 if self.scope_base != 0 || self.scope_length != 0 => Err(MridError::InvalidCoverage),
            2 if self.scope_length == 0
                || self.scope_base.checked_add(self.scope_length).is_none() =>
            {
                Err(MridError::InvalidCoverage)
            }
            _ => Ok(()),
        }
    }

    fn end(self) -> Option<u64> {
        if self.coverage_kind == 1 {
            None
        } else {
            self.scope_base.checked_add(self.scope_length)
        }
    }
}

#[derive(Clone, Copy, Debug)]
pub struct MemoryResourceInventory<'a> {
    pub instance_id: u32,
    pub classification_registry_id: u32,
    pub classification_registry_version: u16,
    /// 1 = UNAVAILABLE, 2 = EXTERNAL_CONTRACT.
    pub unreported_range_policy: u16,
    pub unreported_policy_contract_id: u64,
    /// Entries must already be in canonical order.
    pub coverage: &'a [CoverageEntry],
}

impl MemoryResourceInventory<'_> {
    /// Writes a critical MRID record and returns its exact record_size.
    pub fn encode(&self, out: &mut [u8]) -> Result<usize, MridError> {
        validate(self)?;
        let coverage_bytes = self
            .coverage
            .len()
            .checked_mul(MRID_COVERAGE_ENTRY_SIZE)
            .ok_or(MridError::SizeOverflow)?;
        let size = MRID_FIXED_END
            .checked_add(coverage_bytes)
            .ok_or(MridError::SizeOverflow)?;
        if size > u32::MAX as usize || out.len() < size {
            return Err(MridError::BufferTooSmall);
        }
        out[..size].fill(0);
        let header = RecordHeader {
            type_id: MRID_TYPE_ID,
            schema_major: 1,
            schema_minor: 0,
            flags: RECORD_FLAG_CRITICAL,
            record_size: size as u32,
            instance_id: self.instance_id,
        }
        .encode()
        .map_err(|_| MridError::InvalidIdentity)?;
        out[..RECORD_HEADER_SIZE].copy_from_slice(&header);
        put32(out, 24, 0);
        put16(out, 28, MRID_COVERAGE_ENTRY_SIZE as u16);
        put16(out, 30, self.coverage.len() as u16);
        put64(out, 32, MRID_FIXED_END as u64);
        put32(out, 40, self.classification_registry_id);
        put16(out, 44, self.classification_registry_version);
        put16(out, 46, self.unreported_range_policy);
        put64(out, 48, self.unreported_policy_contract_id);
        // [56,64) reserved and zero.
        for (index, entry) in self.coverage.iter().copied().enumerate() {
            let o = MRID_FIXED_END + index * MRID_COVERAGE_ENTRY_SIZE;
            put16(out, o, entry.address_space_id);
            put16(out, o + 2, entry.coverage_kind);
            put16(out, o + 4, entry.completeness);
            put16(out, o + 6, entry.provenance_kind);
            // coverage_flags [8,12) and reserved [12,16) are zero.
            put64(out, o + 16, entry.scope_base);
            put64(out, o + 24, entry.scope_length);
            put32(out, o + 32, entry.provenance_source_id);
            // [36,40) reserved and zero.
        }
        Ok(size)
    }
}

/// Decodes and validates a wire-format MRID into caller-provided coverage storage.
pub fn decode_record(
    record: super::record::RecordView<'_>,
    out: &mut [CoverageEntry],
) -> Result<usize, MridError> {
    if record.type_id != MRID_TYPE_ID
        || record.schema_major != 1
        || record.schema_minor != 0
        || record.flags & RECORD_FLAG_CRITICAL == 0
        || record.record.len() < MRID_FIXED_END
    {
        return Err(MridError::InvalidIdentity);
    }
    let b = record.record;
    if g32(b, 24) != 0
        || g16(b, 28) as usize != MRID_COVERAGE_ENTRY_SIZE
        || g64(b, 32) as usize != MRID_FIXED_END
        || b[56..64].iter().any(|v| *v != 0)
    {
        return Err(MridError::InvalidCoverage);
    }
    let count = g16(b, 30) as usize;
    if count == 0 || count > MRID_MAX_COVERAGE_ENTRIES || out.len() < count {
        return Err(MridError::InvalidCoverage);
    }
    let expected = MRID_FIXED_END
        .checked_add(
            count
                .checked_mul(MRID_COVERAGE_ENTRY_SIZE)
                .ok_or(MridError::SizeOverflow)?,
        )
        .ok_or(MridError::SizeOverflow)?;
    if expected != b.len() {
        return Err(MridError::InvalidCoverage);
    }
    for (index, entry_bytes) in b[MRID_FIXED_END..]
        .as_chunks::<MRID_COVERAGE_ENTRY_SIZE>()
        .0
        .iter()
        .map(|entry| entry.as_slice())
        .enumerate()
    {
        if entry_bytes[8..16].iter().any(|v| *v != 0) || entry_bytes[36..40].iter().any(|v| *v != 0)
        {
            return Err(MridError::InvalidCoverage);
        }
        out[index] = CoverageEntry {
            address_space_id: g16(entry_bytes, 0),
            coverage_kind: g16(entry_bytes, 2),
            completeness: g16(entry_bytes, 4),
            provenance_kind: g16(entry_bytes, 6),
            scope_base: g64(entry_bytes, 16),
            scope_length: g64(entry_bytes, 24),
            provenance_source_id: g32(entry_bytes, 32),
        };
    }
    let inventory = MemoryResourceInventory {
        instance_id: record.instance_id,
        classification_registry_id: g32(b, 40),
        classification_registry_version: g16(b, 44),
        unreported_range_policy: g16(b, 46),
        unreported_policy_contract_id: g64(b, 48),
        coverage: &out[..count],
    };
    validate(&inventory)?;
    Ok(count)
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

fn validate(m: &MemoryResourceInventory<'_>) -> Result<(), MridError> {
    if m.instance_id == 0 {
        return Err(MridError::InvalidIdentity);
    }
    if m.classification_registry_id == 0 || m.classification_registry_version == 0 {
        return Err(MridError::InvalidRegistry);
    }
    match m.unreported_range_policy {
        1 if m.unreported_policy_contract_id == 0 => {}
        2 if m.unreported_policy_contract_id != 0 => {}
        _ => return Err(MridError::InvalidPolicy),
    }
    if m.coverage.is_empty()
        || m.coverage.len() > MRID_MAX_COVERAGE_ENTRIES
        || m.coverage.len() > u16::MAX as usize
    {
        return Err(MridError::InvalidCoverage);
    }
    validate_coverage_entries(m.coverage)
}

/// Validates canonical MRID coverage ordering and non-overlap without
/// requiring a wire buffer. Producers can run this before allocating the
/// final handoff-record storage.
pub fn validate_coverage_entries(coverage: &[CoverageEntry]) -> Result<(), MridError> {
    if coverage.is_empty()
        || coverage.len() > MRID_MAX_COVERAGE_ENTRIES
        || coverage.len() > u16::MAX as usize
    {
        return Err(MridError::InvalidCoverage);
    }
    let mut previous: Option<CoverageEntry> = None;
    for entry in coverage.iter().copied() {
        entry.validate()?;
        if let Some(prev) = previous {
            if entry.address_space_id < prev.address_space_id
                || entry.address_space_id == prev.address_space_id
                    && (prev.coverage_kind == 1
                        || entry.coverage_kind == 1
                        || entry.scope_base <= prev.scope_base)
            {
                return Err(MridError::UnsortedCoverage);
            }
            if entry.address_space_id == prev.address_space_id {
                let prev_end = prev.end().ok_or(MridError::OverlappingCoverage)?;
                if entry.scope_base < prev_end {
                    return Err(MridError::OverlappingCoverage);
                }
            }
        }
        previous = Some(entry);
    }
    Ok(())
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
    const FULL: CoverageEntry = CoverageEntry {
        address_space_id: 1,
        coverage_kind: 1,
        completeness: 2,
        provenance_kind: 1,
        scope_base: 0,
        scope_length: 0,
        provenance_source_id: 0,
    };
    #[test]
    fn emits_exact_fixed_and_coverage_layout() {
        let m = MemoryResourceInventory {
            instance_id: 9,
            classification_registry_id: 1,
            classification_registry_version: 1,
            unreported_range_policy: 1,
            unreported_policy_contract_id: 0,
            coverage: &[FULL],
        };
        let mut b = [0u8; 128];
        assert_eq!(m.encode(&mut b).unwrap(), 104);
        assert_eq!(&b[..4], &4u32.to_le_bytes());
        assert_eq!(&b[24..28], &[0; 4]);
        assert_eq!(&b[28..30], &40u16.to_le_bytes());
        assert_eq!(&b[30..32], &1u16.to_le_bytes());
        assert_eq!(&b[32..40], &64u64.to_le_bytes());
        assert_eq!(&b[56..64], &[0; 8]);
        assert_eq!(&b[64..66], &1u16.to_le_bytes());
        assert_eq!(&b[104..], &[0; 24]);
    }
    #[test]
    fn rejects_policy_mismatch_and_bad_scope() {
        let mut m = MemoryResourceInventory {
            instance_id: 1,
            classification_registry_id: 1,
            classification_registry_version: 1,
            unreported_range_policy: 1,
            unreported_policy_contract_id: 2,
            coverage: &[FULL],
        };
        assert_eq!(m.encode(&mut [0; 128]), Err(MridError::InvalidPolicy));
        let bad = CoverageEntry {
            coverage_kind: 2,
            scope_base: u64::MAX - 4,
            scope_length: 8,
            ..FULL
        };
        let bad_entries = [bad];
        m.unreported_policy_contract_id = 0;
        m.coverage = &bad_entries;
        assert_eq!(m.encode(&mut [0; 128]), Err(MridError::InvalidCoverage));
    }
    #[test]
    fn rejects_reserved_mrid_enum_gaps() {
        let mut m = MemoryResourceInventory {
            instance_id: 1,
            classification_registry_id: 1,
            classification_registry_version: 1,
            unreported_range_policy: 1,
            unreported_policy_contract_id: 0,
            coverage: &[FULL],
        };
        let bad = CoverageEntry {
            completeness: 4,
            ..FULL
        };
        let bad_entries = [bad];
        m.coverage = &bad_entries;
        assert_eq!(m.encode(&mut [0; 128]), Err(MridError::InvalidCoverage));
        let bad = CoverageEntry {
            provenance_kind: 8,
            ..FULL
        };
        let bad_entries = [bad];
        m.coverage = &bad_entries;
        assert_eq!(m.encode(&mut [0; 128]), Err(MridError::InvalidCoverage));
    }
    #[test]
    fn rejects_overlap_and_noncanonical_order() {
        let a = CoverageEntry {
            coverage_kind: 2,
            scope_base: 0x1000,
            scope_length: 0x2000,
            ..FULL
        };
        let b = CoverageEntry {
            coverage_kind: 2,
            scope_base: 0x2000,
            scope_length: 0x1000,
            ..FULL
        };
        let mut m = MemoryResourceInventory {
            instance_id: 1,
            classification_registry_id: 1,
            classification_registry_version: 1,
            unreported_range_policy: 1,
            unreported_policy_contract_id: 0,
            coverage: &[a, b],
        };
        assert_eq!(m.encode(&mut [0; 256]), Err(MridError::OverlappingCoverage));
        let reversed = [b, a];
        m.coverage = &reversed;
        assert_eq!(m.encode(&mut [0; 256]), Err(MridError::UnsortedCoverage));
    }
}
