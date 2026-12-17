//! Common UBS 1.0 record framing primitives.
//!
//! This module deliberately encodes only the common 24-byte record header.
//! Type-specific payloads must be validated by their own schema encoders; this
//! layer never guesses a payload layout or treats unknown records as known.

pub const RECORD_HEADER_SIZE: usize = 24;
pub const RECORD_ALIGNMENT: usize = 8;
pub const RECORD_SCHEMA_MAJOR: u16 = 1;
pub const RECORD_SCHEMA_MINOR: u16 = 0;
pub const RECORD_FLAG_CRITICAL: u16 = 1;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum RecordHeaderError {
    ZeroType,
    ZeroInstanceId,
    InvalidRecordSize,
    UnsupportedSchema,
    ReservedFlags,
}

/// Semantic inputs for the common record header. record_size includes this
/// header and payload but excludes stream-alignment padding.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct RecordHeader {
    pub type_id: u32,
    pub schema_major: u16,
    pub schema_minor: u16,
    pub flags: u16,
    pub record_size: u32,
    pub instance_id: u32,
}

impl RecordHeader {
    pub fn encode(self) -> Result<[u8; RECORD_HEADER_SIZE], RecordHeaderError> {
        if self.type_id == 0 {
            return Err(RecordHeaderError::ZeroType);
        }
        if self.instance_id == 0 {
            return Err(RecordHeaderError::ZeroInstanceId);
        }
        if self.record_size < RECORD_HEADER_SIZE as u32 {
            return Err(RecordHeaderError::InvalidRecordSize);
        }
        if self.schema_major != RECORD_SCHEMA_MAJOR || self.schema_minor > RECORD_SCHEMA_MINOR {
            return Err(RecordHeaderError::UnsupportedSchema);
        }
        if self.flags & !RECORD_FLAG_CRITICAL != 0 {
            return Err(RecordHeaderError::ReservedFlags);
        }
        let mut bytes = [0u8; RECORD_HEADER_SIZE];
        bytes[0..4].copy_from_slice(&self.type_id.to_le_bytes());
        bytes[4..6].copy_from_slice(&self.schema_major.to_le_bytes());
        bytes[6..8].copy_from_slice(&self.schema_minor.to_le_bytes());
        bytes[8..10].copy_from_slice(&(RECORD_HEADER_SIZE as u16).to_le_bytes());
        bytes[10..12].copy_from_slice(&self.flags.to_le_bytes());
        bytes[12..16].copy_from_slice(&self.record_size.to_le_bytes());
        bytes[16..20].copy_from_slice(&self.instance_id.to_le_bytes());
        // bytes [20,24) are reserved and remain zero.
        Ok(bytes)
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum RecordStreamError {
    Header(RecordHeaderError),
    SizeMismatch,
    DuplicateInstanceId,
    CapacityExceeded,
    ArithmeticOverflow,
}

/// Bounded record-stream builder. It zero-fills inter-record alignment and
/// exposes the final unpadded end, as required by the ABI stream framing.
pub struct RecordStream<const N: usize> {
    bytes: [u8; N],
    used: usize,
    last_record_end: usize,
    count: u32,
    instance_ids: [u32; 128],
}

impl<const N: usize> RecordStream<N> {
    pub const fn new() -> Self {
        Self {
            bytes: [0; N],
            used: 0,
            last_record_end: 0,
            count: 0,
            instance_ids: [0; 128],
        }
    }

    pub fn push(&mut self, header: RecordHeader, payload: &[u8]) -> Result<(), RecordStreamError> {
        let expected = RECORD_HEADER_SIZE
            .checked_add(payload.len())
            .ok_or(RecordStreamError::ArithmeticOverflow)?;
        if header.record_size as usize != expected {
            return Err(RecordStreamError::SizeMismatch);
        }
        let encoded = header.encode().map_err(RecordStreamError::Header)?;
        if self.count as usize == self.instance_ids.len() {
            return Err(RecordStreamError::CapacityExceeded);
        }
        if self.instance_ids[..self.count as usize].contains(&header.instance_id) {
            return Err(RecordStreamError::DuplicateInstanceId);
        }
        let start = if self.count == 0 {
            0
        } else {
            self.used
                .checked_add(RECORD_ALIGNMENT - 1)
                .ok_or(RecordStreamError::ArithmeticOverflow)?
                & !(RECORD_ALIGNMENT - 1)
        };
        let end = start
            .checked_add(expected)
            .ok_or(RecordStreamError::ArithmeticOverflow)?;
        if end > N {
            return Err(RecordStreamError::CapacityExceeded);
        }
        // The entire backing array starts zeroed; explicitly clear any gap in
        // case a future API permits reuse or non-monotonic writes.
        self.bytes[self.used..start].fill(0);
        self.bytes[start..start + RECORD_HEADER_SIZE].copy_from_slice(&encoded);
        self.bytes[start + RECORD_HEADER_SIZE..end].copy_from_slice(payload);
        self.used = end;
        self.last_record_end = end;
        self.instance_ids[self.count as usize] = header.instance_id;
        self.count += 1;
        Ok(())
    }

    /// Exact record stream bytes, excluding padding after the final record.
    pub fn as_bytes(&self) -> &[u8] {
        &self.bytes[..self.last_record_end]
    }
    pub const fn len(&self) -> usize {
        self.last_record_end
    }
    pub const fn is_empty(&self) -> bool {
        self.count == 0
    }
    pub const fn record_count(&self) -> u32 {
        self.count
    }
}

impl<const N: usize> Default for RecordStream<N> {
    fn default() -> Self {
        Self::new()
    }
}

/// Borrowed, framing-validated record view. Offsets are relative to the stream.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct RecordView<'a> {
    pub type_id: u32,
    pub schema_major: u16,
    pub schema_minor: u16,
    pub flags: u16,
    pub instance_id: u32,
    pub record: &'a [u8],
}
impl RecordView<'_> {
    pub fn payload(&self) -> &[u8] {
        &self.record[RECORD_HEADER_SIZE..]
    }
}
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum RecordParseError {
    InvalidCount,
    OutputTooSmall,
    TruncatedHeader,
    InvalidHeaderSize,
    InvalidFlags,
    InvalidReserved,
    InvalidRecordSize,
    InvalidAlignment,
    NonZeroPadding,
    CountExtentMismatch,
    DuplicateInstanceId,
    UnsupportedCriticalRecord,
    UnsupportedCoreSchema,
    MissingMandatoryRecord,
    DuplicateMandatoryRecord,
    NonCriticalMandatoryRecord,
}
/// Parses exactly record_count records into caller-provided storage without allocation.
pub fn parse_record_stream<'a>(
    bytes: &'a [u8],
    record_count: usize,
    out: &mut [Option<RecordView<'a>>],
) -> Result<usize, RecordParseError> {
    if record_count == 0 {
        return Err(RecordParseError::InvalidCount);
    }
    if out.len() < record_count {
        return Err(RecordParseError::OutputTooSmall);
    }
    let mut offset = 0usize;
    for index in 0..record_count {
        let header_end = offset
            .checked_add(RECORD_HEADER_SIZE)
            .ok_or(RecordParseError::InvalidRecordSize)?;
        if header_end > bytes.len() {
            return Err(RecordParseError::TruncatedHeader);
        }
        let h = &bytes[offset..header_end];
        if read_u16(h, 8) as usize != RECORD_HEADER_SIZE {
            return Err(RecordParseError::InvalidHeaderSize);
        }
        let flags = read_u16(h, 10);
        if flags & !RECORD_FLAG_CRITICAL != 0 {
            return Err(RecordParseError::InvalidFlags);
        }
        if read_u32(h, 20) != 0 {
            return Err(RecordParseError::InvalidReserved);
        }
        let size = read_u32(h, 12) as usize;
        if size < RECORD_HEADER_SIZE {
            return Err(RecordParseError::InvalidRecordSize);
        }
        let end = offset
            .checked_add(size)
            .ok_or(RecordParseError::InvalidRecordSize)?;
        if end > bytes.len() {
            return Err(RecordParseError::InvalidRecordSize);
        }
        let instance_id = read_u32(h, 16);
        if read_u32(h, 0) == 0 || instance_id == 0 {
            return Err(RecordParseError::InvalidRecordSize);
        }
        if out[..index]
            .iter()
            .flatten()
            .any(|r| r.instance_id == instance_id)
        {
            return Err(RecordParseError::DuplicateInstanceId);
        }
        out[index] = Some(RecordView {
            type_id: read_u32(h, 0),
            schema_major: read_u16(h, 4),
            schema_minor: read_u16(h, 6),
            flags,
            instance_id,
            record: &bytes[offset..end],
        });
        if index + 1 == record_count {
            if end != bytes.len() {
                return Err(RecordParseError::CountExtentMismatch);
            }
            offset = end;
        } else {
            let next = end
                .checked_add(RECORD_ALIGNMENT - 1)
                .ok_or(RecordParseError::InvalidAlignment)?
                & !(RECORD_ALIGNMENT - 1);
            if next > bytes.len() {
                return Err(RecordParseError::InvalidAlignment);
            }
            if bytes[end..next].iter().any(|byte| *byte != 0) {
                return Err(RecordParseError::NonZeroPadding);
            }
            offset = next;
        }
    }
    if offset != bytes.len() {
        return Err(RecordParseError::CountExtentMismatch);
    }
    Ok(record_count)
}
/// Enforces CHP core-record cardinality and criticality; payload semantics are schema-specific.
pub fn validate_chp_core_record_set(records: &[RecordView<'_>]) -> Result<(), RecordParseError> {
    let mut counts = [0u32; 8];
    for record in records {
        if (1..=7).contains(&record.type_id) {
            if record.schema_major != 1 || record.schema_minor != 0 {
                return Err(RecordParseError::UnsupportedCoreSchema);
            }
            if record.type_id != 5
                && record.type_id != 7
                && record.flags & RECORD_FLAG_CRITICAL == 0
            {
                return Err(RecordParseError::NonCriticalMandatoryRecord);
            }
            counts[record.type_id as usize] += 1;
        } else if !(8..=13).contains(&record.type_id) && record.flags & RECORD_FLAG_CRITICAL != 0 {
            return Err(RecordParseError::UnsupportedCriticalRecord);
        }
    }
    for type_id in [1usize, 2, 3, 4, 6] {
        if counts[type_id] == 0 {
            return Err(RecordParseError::MissingMandatoryRecord);
        }
        if counts[type_id] != 1 {
            return Err(RecordParseError::DuplicateMandatoryRecord);
        }
    }
    if counts[5] == 0 {
        return Err(RecordParseError::MissingMandatoryRecord);
    }
    if !records
        .iter()
        .any(|record| record.type_id == 5 && record.flags & RECORD_FLAG_CRITICAL != 0)
    {
        return Err(RecordParseError::NonCriticalMandatoryRecord);
    }
    Ok(())
}
fn read_u16(bytes: &[u8], offset: usize) -> u16 {
    u16::from_le_bytes([bytes[offset], bytes[offset + 1]])
}
fn read_u32(bytes: &[u8], offset: usize) -> u32 {
    u32::from_le_bytes(bytes[offset..offset + 4].try_into().unwrap())
}
/// Returns the next 8-byte-aligned record start using checked arithmetic.
pub fn aligned_record_extent(start: usize, record_size: usize) -> Option<(usize, usize)> {
    if record_size < RECORD_HEADER_SIZE {
        return None;
    }
    let end = start.checked_add(record_size)?;
    let aligned = end.checked_add(RECORD_ALIGNMENT - 1)? & !(RECORD_ALIGNMENT - 1);
    Some((end, aligned))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn header() -> RecordHeader {
        RecordHeader {
            type_id: 5,
            schema_major: 1,
            schema_minor: 0,
            flags: RECORD_FLAG_CRITICAL,
            record_size: 136,
            instance_id: 7,
        }
    }

    #[test]
    fn encodes_common_header_in_little_endian_and_zeroes_reserved() {
        let bytes = header().encode().unwrap();
        assert_eq!(&bytes[0..4], &5u32.to_le_bytes());
        assert_eq!(&bytes[4..6], &1u16.to_le_bytes());
        assert_eq!(&bytes[8..10], &24u16.to_le_bytes());
        assert_eq!(&bytes[10..12], &1u16.to_le_bytes());
        assert_eq!(&bytes[12..16], &136u32.to_le_bytes());
        assert_eq!(&bytes[16..20], &7u32.to_le_bytes());
        assert_eq!(&bytes[20..24], &[0; 4]);
    }

    #[test]
    fn rejects_zero_identity_invalid_size_and_reserved_flags() {
        let mut value = header();
        value.type_id = 0;
        assert_eq!(value.encode(), Err(RecordHeaderError::ZeroType));
        let mut value = header();
        value.instance_id = 0;
        assert_eq!(value.encode(), Err(RecordHeaderError::ZeroInstanceId));
        let mut value = header();
        value.record_size = 23;
        assert_eq!(value.encode(), Err(RecordHeaderError::InvalidRecordSize));
        let mut value = header();
        value.flags = 2;
        assert_eq!(value.encode(), Err(RecordHeaderError::ReservedFlags));
    }

    #[test]
    fn builds_stream_with_inter_record_padding_but_no_final_padding() {
        let mut stream = RecordStream::<512>::new();
        let first = RecordHeader {
            record_size: 25,
            ..header()
        };
        stream.push(first, &[0xaa]).unwrap();
        let second = RecordHeader {
            type_id: 6,
            instance_id: 8,
            record_size: 24,
            ..header()
        };
        stream.push(second, &[]).unwrap();
        assert_eq!(stream.record_count(), 2);
        assert_eq!(stream.len(), 56);
        assert_eq!(&stream.as_bytes()[25..32], &[0; 7]);
        assert_eq!(&stream.as_bytes()[32..36], &6u32.to_le_bytes());
    }

    #[test]
    fn rejects_duplicate_instance_ids_and_payload_size_mismatch() {
        let mut stream = RecordStream::<256>::new();
        stream.push(header(), &[0; 112]).unwrap();
        assert_eq!(
            stream.push(header(), &[0; 112]),
            Err(RecordStreamError::DuplicateInstanceId)
        );
        let bad = RecordHeader {
            record_size: 137,
            ..header()
        };
        assert_eq!(
            stream.push(bad, &[0; 112]),
            Err(RecordStreamError::SizeMismatch)
        );
    }

    #[test]
    fn aligns_record_end_without_trailing_padding_in_record_size() {
        assert_eq!(aligned_record_extent(24, 136), Some((160, 160)));
        assert_eq!(aligned_record_extent(24, 137), Some((161, 168)));
        assert_eq!(aligned_record_extent(usize::MAX - 8, 24), None);
    }
    #[test]
    fn parses_bounded_stream_and_enforces_core_cardinality() {
        let mut stream = RecordStream::<1024>::new();
        for type_id in 1..=6 {
            stream
                .push(
                    RecordHeader {
                        type_id,
                        schema_major: 1,
                        schema_minor: 0,
                        flags: 1,
                        record_size: 24,
                        instance_id: type_id + 10,
                    },
                    &[],
                )
                .unwrap();
        }
        let mut views = [None; 8];
        parse_record_stream(stream.as_bytes(), 6, &mut views).unwrap();
        let records: [RecordView<'_>; 6] = core::array::from_fn(|i| views[i].unwrap());
        assert_eq!(validate_chp_core_record_set(&records), Ok(()));
    }
    #[test]
    fn rejects_missing_duplicate_and_noncritical_core_records() {
        let mut stream = RecordStream::<1024>::new();
        for (type_id, instance_id, flags) in [
            (1, 11, 1),
            (2, 12, 1),
            (3, 13, 1),
            (4, 14, 1),
            (5, 15, 1),
            (6, 16, 0),
        ] {
            stream
                .push(
                    RecordHeader {
                        type_id,
                        schema_major: 1,
                        schema_minor: 0,
                        flags,
                        record_size: 24,
                        instance_id,
                    },
                    &[],
                )
                .unwrap();
        }
        let mut views = [None; 8];
        parse_record_stream(stream.as_bytes(), 6, &mut views).unwrap();
        let records: [RecordView<'_>; 6] = core::array::from_fn(|i| views[i].unwrap());
        assert_eq!(
            validate_chp_core_record_set(&records),
            Err(RecordParseError::NonCriticalMandatoryRecord)
        );
        let mut duplicate = RecordStream::<1024>::new();
        for (i, type_id) in [1, 2, 3, 4, 5, 1, 6].iter().enumerate() {
            duplicate
                .push(
                    RecordHeader {
                        type_id: *type_id,
                        schema_major: 1,
                        schema_minor: 0,
                        flags: 1,
                        record_size: 24,
                        instance_id: i as u32 + 1,
                    },
                    &[],
                )
                .unwrap();
        }
        parse_record_stream(duplicate.as_bytes(), 7, &mut views).unwrap();
        let records: [RecordView<'_>; 7] = core::array::from_fn(|i| views[i].unwrap());
        assert_eq!(
            validate_chp_core_record_set(&records),
            Err(RecordParseError::DuplicateMandatoryRecord)
        );
    }
    #[test]
    fn rejects_nonzero_padding_and_trailing_bytes() {
        let mut stream = RecordStream::<128>::new();
        stream
            .push(
                RecordHeader {
                    record_size: 25,
                    ..header()
                },
                &[0xaa],
            )
            .unwrap();
        stream
            .push(
                RecordHeader {
                    type_id: 6,
                    instance_id: 8,
                    record_size: 24,
                    ..header()
                },
                &[],
            )
            .unwrap();
        let mut bytes = [0u8; 64];
        bytes[..stream.len()].copy_from_slice(stream.as_bytes());
        bytes[25] = 1;
        assert_eq!(
            parse_record_stream(&bytes[..stream.len()], 2, &mut [None; 2]),
            Err(RecordParseError::NonZeroPadding)
        );
        let mut trailing = [0u8; 57];
        trailing[..56].copy_from_slice(stream.as_bytes());
        assert_eq!(
            parse_record_stream(&trailing, 2, &mut [None; 2]),
            Err(RecordParseError::CountExtentMismatch)
        );
    }
}
