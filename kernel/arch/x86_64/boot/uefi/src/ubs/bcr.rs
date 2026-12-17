//! UBS 1.0 Boot Context Record (BCR) encoder.
use super::record::{RECORD_FLAG_CRITICAL, RECORD_HEADER_SIZE, RecordHeader};

pub const BCR_TYPE_ID: u32 = 1;
pub const BCR_FIXED_PAYLOAD_SIZE: usize = 64;
pub const BCR_FIXED_RECORD_SIZE: usize = RECORD_HEADER_SIZE + BCR_FIXED_PAYLOAD_SIZE;
pub const BCR_MAX_COVERAGE_INDICES: usize = 4096;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum BcrError {
    InvalidIdentity,
    InvalidEnum,
    InvalidProtocol,
    InvalidProducer,
    InvalidCoverage,
    SizeOverflow,
    BufferTooSmall,
}

#[derive(Clone, Copy, Debug)]
pub struct BootContext<'a> {
    pub instance_id: u32,
    pub architecture_id: u16,
    pub execution_environment: u16,
    pub boot_path_class: u16,
    pub source_protocol_state: u16,
    pub source_protocol_registry_id: u32,
    pub source_protocol_id: u32,
    pub source_protocol_major: u16,
    pub source_protocol_minor: u16,
    pub producer_class: u16,
    pub producer_identity_state: u16,
    pub producer_registry_id: u32,
    pub producer_id: u32,
    pub producer_revision: u32,
    pub observation_provenance: u16,
    pub inventory_scope_mode: u16,
    pub mrid_instance_id: u32,
    /// Zero-based MRID coverage indices, strictly ascending.
    pub coverage_indices: &'a [u16],
}

impl BootContext<'_> {
    /// Emits a critical BCR with a canonical coverage-index array.
    pub fn encode(&self, out: &mut [u8]) -> Result<usize, BcrError> {
        validate(self)?;
        let selection_bytes = self
            .coverage_indices
            .len()
            .checked_mul(2)
            .ok_or(BcrError::SizeOverflow)?;
        let size = BCR_FIXED_RECORD_SIZE
            .checked_add(selection_bytes)
            .ok_or(BcrError::SizeOverflow)?;
        if size > u32::MAX as usize || out.len() < size {
            return Err(BcrError::BufferTooSmall);
        }
        out[..size].fill(0);
        let header = RecordHeader {
            type_id: BCR_TYPE_ID,
            schema_major: 1,
            schema_minor: 0,
            flags: RECORD_FLAG_CRITICAL,
            record_size: size as u32,
            instance_id: self.instance_id,
        }
        .encode()
        .map_err(|_| BcrError::InvalidIdentity)?;
        out[..RECORD_HEADER_SIZE].copy_from_slice(&header);

        put16(out, 24, self.architecture_id);
        put16(out, 26, self.execution_environment);
        put16(out, 28, self.boot_path_class);
        put16(out, 30, self.source_protocol_state);
        put32(out, 32, self.source_protocol_registry_id);
        put32(out, 36, self.source_protocol_id);
        put16(out, 40, self.source_protocol_major);
        put16(out, 42, self.source_protocol_minor);
        put16(out, 44, self.producer_class);
        put16(out, 46, self.producer_identity_state);
        put32(out, 48, self.producer_registry_id);
        put32(out, 52, self.producer_id);
        put32(out, 56, self.producer_revision);
        put16(out, 60, self.observation_provenance);
        put16(out, 62, self.inventory_scope_mode);
        put32(out, 64, self.mrid_instance_id);
        put16(out, 68, self.coverage_indices.len() as u16);
        put16(
            out,
            70,
            if self.coverage_indices.is_empty() {
                0
            } else {
                2
            },
        );
        put64(
            out,
            72,
            if self.coverage_indices.is_empty() {
                0
            } else {
                BCR_FIXED_RECORD_SIZE as u64
            },
        );
        // observation_flags and reserved fields remain zero.
        for (index, value) in self.coverage_indices.iter().copied().enumerate() {
            put16(out, BCR_FIXED_RECORD_SIZE + index * 2, value);
        }
        Ok(size)
    }
}

fn validate(b: &BootContext<'_>) -> Result<(), BcrError> {
    if b.instance_id == 0 || !(1..=3).contains(&b.architecture_id) || b.mrid_instance_id == 0 {
        return Err(BcrError::InvalidIdentity);
    }
    if !(1..=3).contains(&b.execution_environment)
        || !(1..=7).contains(&b.boot_path_class)
        || !(1..=3).contains(&b.source_protocol_state)
        || !(1..=8).contains(&b.producer_class)
        || !(1..=3).contains(&b.producer_identity_state)
        || b.observation_provenance > 7
        || !(1..=2).contains(&b.inventory_scope_mode)
    {
        return Err(BcrError::InvalidEnum);
    }
    if b.source_protocol_state == 1 {
        if b.source_protocol_registry_id == 0
            || b.source_protocol_id == 0
            || b.source_protocol_major == 0 && b.source_protocol_minor != 0
        {
            return Err(BcrError::InvalidProtocol);
        }
    } else if b.source_protocol_registry_id != 0
        || b.source_protocol_id != 0
        || b.source_protocol_major != 0
        || b.source_protocol_minor != 0
    {
        return Err(BcrError::InvalidProtocol);
    }
    if b.producer_identity_state == 1 {
        if b.producer_registry_id == 0 || b.producer_id == 0 {
            return Err(BcrError::InvalidProducer);
        }
    } else if b.producer_registry_id != 0 || b.producer_id != 0 || b.producer_revision != 0 {
        return Err(BcrError::InvalidProducer);
    }
    if b.coverage_indices.len() > BCR_MAX_COVERAGE_INDICES
        || b.coverage_indices.len() > u16::MAX as usize
    {
        return Err(BcrError::InvalidCoverage);
    }
    match b.inventory_scope_mode {
        1 if !b.coverage_indices.is_empty() => return Err(BcrError::InvalidCoverage),
        2 if b.coverage_indices.is_empty() => return Err(BcrError::InvalidCoverage),
        _ => {}
    }
    let mut previous = None;
    for index in b.coverage_indices.iter().copied() {
        if previous.is_some_and(|p| index <= p) {
            return Err(BcrError::InvalidCoverage);
        }
        previous = Some(index);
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
    fn sample<'a>() -> BootContext<'a> {
        BootContext {
            instance_id: 11,
            architecture_id: 1,
            execution_environment: 2,
            boot_path_class: 3,
            source_protocol_state: 2,
            source_protocol_registry_id: 0,
            source_protocol_id: 0,
            source_protocol_major: 0,
            source_protocol_minor: 0,
            producer_class: 2,
            producer_identity_state: 2,
            producer_registry_id: 0,
            producer_id: 0,
            producer_revision: 0,
            observation_provenance: 2,
            inventory_scope_mode: 1,
            mrid_instance_id: 14,
            coverage_indices: &[],
        }
    }
    #[test]
    fn emits_exact_critical_fixed_layout() {
        let mut out = [0u8; 128];
        let n = sample().encode(&mut out).unwrap();
        assert_eq!(n, 88);
        assert_eq!(&out[..4], &1u32.to_le_bytes());
        assert_eq!(&out[10..12], &1u16.to_le_bytes());
        assert_eq!(&out[64..68], &14u32.to_le_bytes());
        assert_eq!(&out[68..88], &[0; 20]);
    }
    #[test]
    fn emits_selected_coverage_indices() {
        let mut b = sample();
        b.inventory_scope_mode = 2;
        b.coverage_indices = &[0, 2, 7];
        let mut out = [0u8; 128];
        assert_eq!(b.encode(&mut out), Ok(94));
        assert_eq!(&out[68..72], &[3, 0, 2, 0]);
        assert_eq!(&out[72..80], &88u64.to_le_bytes());
        assert_eq!(&out[88..94], &[0, 0, 2, 0, 7, 0]);
    }
    #[test]
    fn rejects_invalid_protocol_and_noncanonical_selection() {
        let mut b = sample();
        b.source_protocol_state = 1;
        assert_eq!(b.encode(&mut [0; 128]), Err(BcrError::InvalidProtocol));
        b = sample();
        b.inventory_scope_mode = 2;
        b.coverage_indices = &[2, 1];
        assert_eq!(b.encode(&mut [0; 128]), Err(BcrError::InvalidCoverage));
    }
}
