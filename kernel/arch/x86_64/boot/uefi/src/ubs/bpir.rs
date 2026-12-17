//! UBS 1.0 Boot Processor Identity Record (BPIR) encoder.
use super::record::{RECORD_FLAG_CRITICAL, RECORD_HEADER_SIZE, RecordHeader};

pub const BPIR_TYPE_ID: u32 = 3;
pub const BPIR_FIXED_PAYLOAD_SIZE: usize = 44;
pub const BPIR_FIXED_RECORD_SIZE: usize = RECORD_HEADER_SIZE + BPIR_FIXED_PAYLOAD_SIZE;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum BpirError {
    InvalidIdentity,
    InvalidNamespace,
    InvalidWidth,
    InvalidScope,
    BufferTooSmall,
}

#[derive(Clone, Copy, Debug)]
pub struct BootProcessorIdentity {
    pub instance_id: u32,
    pub architecture_id: u16,
    pub identifier_kind: u16,
    pub namespace_registry_id: u32,
    pub namespace_id: u32,
    pub namespace_version: u16,
    pub identifier_width_bits: u16,
    pub scope_kind: u16,
    pub identifier_value: u64,
    pub scope_id: u64,
}

impl BootProcessorIdentity {
    /// Emits a critical BPIR. Baseline ABI 1.0 has no processor inventory,
    /// therefore processor_record_instance_id and all reserved fields are zero.
    pub fn encode(&self, out: &mut [u8], execution_environment: u16) -> Result<usize, BpirError> {
        validate(self, execution_environment)?;
        if out.len() < BPIR_FIXED_RECORD_SIZE {
            return Err(BpirError::BufferTooSmall);
        }
        out[..BPIR_FIXED_RECORD_SIZE].fill(0);
        let header = RecordHeader {
            type_id: BPIR_TYPE_ID,
            schema_major: 1,
            schema_minor: 0,
            flags: RECORD_FLAG_CRITICAL,
            record_size: BPIR_FIXED_RECORD_SIZE as u32,
            instance_id: self.instance_id,
        }
        .encode()
        .map_err(|_| BpirError::InvalidIdentity)?;
        out[..RECORD_HEADER_SIZE].copy_from_slice(&header);
        put16(out, 24, self.architecture_id);
        put16(out, 26, self.identifier_kind);
        put32(out, 28, self.namespace_registry_id);
        put32(out, 32, self.namespace_id);
        put16(out, 36, self.namespace_version);
        put16(out, 38, self.identifier_width_bits);
        put16(out, 40, self.scope_kind); // flags [42,44) remain zero
        put64(out, 44, self.identifier_value);
        put64(out, 52, self.scope_id);
        // processor_record_instance_id [60,64) and reserved [64,68) remain zero.
        Ok(BPIR_FIXED_RECORD_SIZE)
    }
}

fn validate(p: &BootProcessorIdentity, environment: u16) -> Result<(), BpirError> {
    if p.instance_id == 0 || !(1..=3).contains(&p.architecture_id) {
        return Err(BpirError::InvalidIdentity);
    }
    let expected_namespace = match p.architecture_id {
        1 => 1,
        2 => 2,
        3 => 3,
        _ => return Err(BpirError::InvalidIdentity),
    };
    let expected_width = if p.architecture_id == 1 { 32 } else { 64 };
    if p.namespace_registry_id != 1
        || p.namespace_version != 1
        || p.namespace_id != expected_namespace
        || p.identifier_kind as u32 != p.namespace_id
    {
        return Err(BpirError::InvalidNamespace);
    }
    if p.identifier_width_bits != expected_width
        || expected_width == 32 && p.identifier_value >> 32 != 0
    {
        return Err(BpirError::InvalidWidth);
    }
    if !(1..=4).contains(&p.scope_kind)
        || (p.scope_kind == 1 && p.scope_id != 0)
        || (p.scope_kind != 1 && p.scope_id == 0)
    {
        return Err(BpirError::InvalidScope);
    }
    let scope_matches = match environment {
        2 => matches!(p.scope_kind, 1 | 3),
        3 => matches!(p.scope_kind, 2 | 4),
        _ => false,
    };
    if !scope_matches {
        return Err(BpirError::InvalidScope);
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
    fn sample() -> BootProcessorIdentity {
        BootProcessorIdentity {
            instance_id: 13,
            architecture_id: 1,
            identifier_kind: 1,
            namespace_registry_id: 1,
            namespace_id: 1,
            namespace_version: 1,
            identifier_width_bits: 32,
            scope_kind: 1,
            identifier_value: 0,
            scope_id: 0,
        }
    }
    #[test]
    fn emits_exact_critical_bpir_layout() {
        let mut out = [0u8; 80];
        assert_eq!(sample().encode(&mut out, 2), Ok(68));
        assert_eq!(&out[..4], &3u32.to_le_bytes());
        assert_eq!(&out[10..12], &1u16.to_le_bytes());
        assert_eq!(&out[44..52], &[0; 8]);
        assert_eq!(&out[60..68], &[0; 8]);
    }
    #[test]
    fn validates_namespace_width_and_environment_scope() {
        let mut p = sample();
        p.namespace_id = 2;
        assert_eq!(p.encode(&mut [0; 68], 2), Err(BpirError::InvalidNamespace));
        p = sample();
        p.identifier_value = 1u64 << 32;
        assert_eq!(p.encode(&mut [0; 68], 2), Err(BpirError::InvalidWidth));
        p = sample();
        p.scope_kind = 2;
        p.scope_id = 1;
        assert_eq!(p.encode(&mut [0; 68], 2), Err(BpirError::InvalidScope));
    }
}
