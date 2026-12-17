//! UBS 1.0 Kernel Artifact Descriptor (KAD) encoder.
use super::record::{RECORD_FLAG_CRITICAL, RECORD_HEADER_SIZE, RecordHeader};

pub const KAD_TYPE_ID: u32 = 6;
pub const KAD_FIXED_PAYLOAD_SIZE: usize = 88;
pub const KAD_FIXED_RECORD_SIZE: usize = RECORD_HEADER_SIZE + KAD_FIXED_PAYLOAD_SIZE;
pub const KAD_SEGMENT_SIZE: usize = 56;
pub const KAD_MAX_SEGMENTS: usize = 4096;
pub const KAD_MAX_SOURCE_COPIES: usize = 4096;
pub const KAD_SEGMENT_ZERO_FILL_TAIL: u16 = 1 << 0;
pub const KAD_SEGMENT_EXECUTABLE: u16 = 1 << 1;
pub const KAD_SEGMENT_WRITABLE: u16 = 1 << 2;
pub const KAD_SEGMENT_READABLE: u16 = 1 << 3;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum KadError {
    InvalidIdentity,
    InvalidFormat,
    InvalidArchitecture,
    InvalidRepresentation,
    InvalidIntegrity,
    InvalidSegment,
    InvalidEntry,
    InvalidSourceCopies,
    SizeOverflow,
    BufferTooSmall,
}

#[derive(Clone, Copy, Debug)]
pub struct KernelSegment {
    pub logical_offset: u64,
    pub content_length: u64,
    pub memory_length: u64,
    pub runtime_base: u64,
    pub resource_id: u64,
    pub resource_offset: u64,
    pub runtime_address_space_id: u16,
    pub flags: u16,
}

#[derive(Clone, Copy, Debug)]
pub struct KernelArtifact<'a> {
    pub instance_id: u32,
    pub artifact_id: u64,
    pub format_registry_id: u32,
    pub format_id: u32,
    pub format_version: u32,
    pub architecture_id: u16,
    pub representation_kind: u16,
    pub integrity_status: u16,
    pub entry_address_space_id: u16,
    pub logical_size: u64,
    pub loaded_size: u64,
    pub entry_address: u64,
    pub entry_segment_index: u32,
    pub segments: &'a [KernelSegment],
    /// Strictly ascending, non-zero RDR resource IDs.
    pub source_copies: &'a [u64],
}

impl KernelArtifact<'_> {
    /// Emits a critical KAD with packed, canonical segment/source-copy arrays.
    /// Cross-record RDR existence and authority checks are performed by the CHP gate.
    pub fn encode(&self, out: &mut [u8]) -> Result<usize, KadError> {
        validate(self)?;
        let segment_bytes = self
            .segments
            .len()
            .checked_mul(KAD_SEGMENT_SIZE)
            .ok_or(KadError::SizeOverflow)?;
        let segments_offset = KAD_FIXED_RECORD_SIZE;
        let segments_end = segments_offset
            .checked_add(segment_bytes)
            .ok_or(KadError::SizeOverflow)?;
        let source_bytes = self
            .source_copies
            .len()
            .checked_mul(8)
            .ok_or(KadError::SizeOverflow)?;
        let source_offset = if source_bytes == 0 { 0 } else { segments_end };
        let size = segments_end
            .checked_add(source_bytes)
            .ok_or(KadError::SizeOverflow)?;
        if size > u32::MAX as usize || out.len() < size {
            return Err(KadError::BufferTooSmall);
        }
        out[..size].fill(0);
        let header = RecordHeader {
            type_id: KAD_TYPE_ID,
            schema_major: 1,
            schema_minor: 0,
            flags: RECORD_FLAG_CRITICAL,
            record_size: size as u32,
            instance_id: self.instance_id,
        }
        .encode()
        .map_err(|_| KadError::InvalidIdentity)?;
        out[..RECORD_HEADER_SIZE].copy_from_slice(&header);
        put64(out, 24, self.artifact_id);
        put32(out, 32, self.format_registry_id);
        put32(out, 36, self.format_id);
        put32(out, 40, self.format_version);
        put16(out, 44, self.architecture_id);
        put16(out, 46, self.representation_kind);
        put16(out, 52, self.integrity_status);
        put16(out, 54, self.entry_address_space_id);
        put64(out, 56, self.logical_size);
        put64(out, 64, self.loaded_size);
        put64(out, 72, self.entry_address);
        put32(out, 80, self.entry_segment_index);
        put16(out, 84, KAD_SEGMENT_SIZE as u16);
        put16(out, 86, self.segments.len() as u16);
        put64(out, 88, segments_offset as u64);
        put16(out, 96, self.source_copies.len() as u16);
        put16(out, 98, if self.source_copies.is_empty() { 0 } else { 8 });
        put64(out, 104, source_offset as u64);
        for (index, segment) in self.segments.iter().copied().enumerate() {
            let o = segments_offset + index * KAD_SEGMENT_SIZE;
            put64(out, o, segment.logical_offset);
            put64(out, o + 8, segment.content_length);
            put64(out, o + 16, segment.memory_length);
            put64(out, o + 24, segment.runtime_base);
            put64(out, o + 32, segment.resource_id);
            put64(out, o + 40, segment.resource_offset);
            put16(out, o + 48, segment.runtime_address_space_id);
            put16(out, o + 50, segment.flags);
        }
        for (index, id) in self.source_copies.iter().copied().enumerate() {
            put64(out, source_offset + index * 8, id);
        }
        Ok(size)
    }
}

fn validate(k: &KernelArtifact<'_>) -> Result<(), KadError> {
    if k.instance_id == 0 || k.artifact_id == 0 {
        return Err(KadError::InvalidIdentity);
    }
    if !(1..=3).contains(&k.architecture_id) {
        return Err(KadError::InvalidArchitecture);
    }
    if k.format_registry_id == 0 {
        if k.format_id != 0 || k.format_version != 0 {
            return Err(KadError::InvalidFormat);
        }
    } else if k.format_id == 0 || k.format_version == 0 {
        return Err(KadError::InvalidFormat);
    }
    if !matches!(k.integrity_status, 0..=2) {
        return Err(KadError::InvalidIntegrity);
    }
    if !matches!(k.entry_address_space_id, 1..=3) {
        return Err(KadError::InvalidEntry);
    }
    if k.segments.is_empty()
        || k.segments.len() > KAD_MAX_SEGMENTS
        || k.segments.len() > u16::MAX as usize
    {
        return Err(KadError::InvalidSegment);
    }
    match k.representation_kind {
        1 if k.segments.len() != 1 => return Err(KadError::InvalidRepresentation),
        2 if k.segments.len() < 2 => return Err(KadError::InvalidRepresentation),
        1 | 2 => {}
        _ => return Err(KadError::InvalidRepresentation),
    }
    let mut loaded_sum = 0u64;
    let mut logical_end = 0u64;
    let mut previous_logical_end = 0u64;
    let mut entry_matches = 0usize;
    for (index, s) in k.segments.iter().copied().enumerate() {
        if s.memory_length == 0
            || s.content_length > s.memory_length
            || s.resource_id == 0
            || s.flags & !0x0f != 0
            || !(1..=3).contains(&s.runtime_address_space_id)
            || s.runtime_base.checked_add(s.memory_length).is_none()
            || s.resource_offset.checked_add(s.memory_length).is_none()
        {
            return Err(KadError::InvalidSegment);
        }
        let logical_end_i = s
            .logical_offset
            .checked_add(s.memory_length)
            .ok_or(KadError::SizeOverflow)?;
        if index != 0 && s.logical_offset < previous_logical_end {
            return Err(KadError::InvalidSegment);
        }
        previous_logical_end = logical_end_i;
        logical_end = logical_end.max(logical_end_i);
        loaded_sum = loaded_sum
            .checked_add(s.memory_length)
            .ok_or(KadError::SizeOverflow)?;
        let zero_tail = s.content_length < s.memory_length;
        if zero_tail != (s.flags & KAD_SEGMENT_ZERO_FILL_TAIL != 0)
            || s.content_length == 0 && !zero_tail
        {
            return Err(KadError::InvalidSegment);
        }
        if s.runtime_address_space_id == k.entry_address_space_id
            && k.entry_address >= s.runtime_base
            && k.entry_address
                < s.runtime_base
                    .checked_add(s.content_length)
                    .ok_or(KadError::SizeOverflow)?
        {
            entry_matches += 1;
            if s.flags & KAD_SEGMENT_EXECUTABLE == 0 || k.entry_segment_index as usize != index {
                return Err(KadError::InvalidEntry);
            }
        }
        for prior in &k.segments[..index] {
            if prior.runtime_address_space_id == s.runtime_address_space_id {
                let prior_end = prior
                    .runtime_base
                    .checked_add(prior.memory_length)
                    .ok_or(KadError::SizeOverflow)?;
                let this_end = s
                    .runtime_base
                    .checked_add(s.memory_length)
                    .ok_or(KadError::SizeOverflow)?;
                if s.runtime_base < prior_end && prior.runtime_base < this_end {
                    return Err(KadError::InvalidSegment);
                }
            }
        }
    }
    if loaded_sum != k.loaded_size
        || logical_end > k.logical_size
        || k.logical_size == 0
        || k.loaded_size == 0
        || entry_matches != 1
        || k.entry_segment_index as usize >= k.segments.len()
    {
        return Err(KadError::InvalidEntry);
    }
    if k.representation_kind == 1 {
        let s = k.segments[0];
        if s.logical_offset != 0 || s.memory_length != k.loaded_size || k.entry_segment_index != 0 {
            return Err(KadError::InvalidRepresentation);
        }
    }
    if k.source_copies.len() > KAD_MAX_SOURCE_COPIES || k.source_copies.len() > u16::MAX as usize {
        return Err(KadError::InvalidSourceCopies);
    }
    let mut previous = 0u64;
    for id in k.source_copies.iter().copied() {
        if id == 0 || id <= previous {
            return Err(KadError::InvalidSourceCopies);
        }
        previous = id;
    }
    Ok(())
}

/// Validates an untrusted, already-framed KAD record without allocating.
/// Every variable array must exactly occupy its canonical packed extent.
pub fn validate_record(
    view: super::record::RecordView<'_>,
    expected_architecture: u16,
) -> Result<(), KadError> {
    let b = view.record;
    if view.type_id != KAD_TYPE_ID
        || view.schema_major != 1
        || view.schema_minor != 0
        || view.flags & RECORD_FLAG_CRITICAL == 0
        || b.len() < KAD_FIXED_RECORD_SIZE
        || g64(b, 24) == 0
        || g16(b, 44) != expected_architecture
        || !(1..=3).contains(&expected_architecture)
    {
        return Err(KadError::InvalidIdentity);
    }
    let registry = g32(b, 32);
    let format = g32(b, 36);
    let version = g32(b, 40);
    if (registry == 0 && (format != 0 || version != 0))
        || (registry != 0 && (format == 0 || version == 0))
        || g16(b, 48) != 0
        || g32(b, 100) != 0
    {
        return Err(KadError::InvalidFormat);
    }
    if !matches!(g16(b, 52), 0..=2) || !(1..=3).contains(&g16(b, 54)) {
        return Err(KadError::InvalidIntegrity);
    }
    let logical_size = g64(b, 56);
    let loaded_size = g64(b, 64);
    let entry = g64(b, 72);
    let entry_index = g32(b, 80) as usize;
    let segment_size = g16(b, 84) as usize;
    let segment_count = g16(b, 86) as usize;
    let segment_offset = usize::try_from(g64(b, 88)).map_err(|_| KadError::SizeOverflow)?;
    let source_count = g16(b, 96) as usize;
    let source_size = g16(b, 98) as usize;
    let source_offset = usize::try_from(g64(b, 104)).map_err(|_| KadError::SizeOverflow)?;
    if segment_count == 0
        || segment_count > KAD_MAX_SEGMENTS
        || segment_size != KAD_SEGMENT_SIZE
        || segment_offset < KAD_FIXED_RECORD_SIZE
        || segment_offset % 8 != 0
        || entry_index >= segment_count
        || logical_size == 0
        || loaded_size == 0
        || entry == 0
    {
        return Err(KadError::InvalidSegment);
    }
    let segment_bytes = segment_count
        .checked_mul(KAD_SEGMENT_SIZE)
        .ok_or(KadError::SizeOverflow)?;
    let segment_end = segment_offset
        .checked_add(segment_bytes)
        .ok_or(KadError::SizeOverflow)?;
    if segment_end > b.len()
        || b[KAD_FIXED_RECORD_SIZE..segment_offset]
            .iter()
            .any(|v| *v != 0)
    {
        return Err(KadError::InvalidSegment);
    }
    let source_bytes = source_count.checked_mul(8).ok_or(KadError::SizeOverflow)?;
    if source_count > KAD_MAX_SOURCE_COPIES
        || source_count > u16::MAX as usize
        || (source_count == 0 && (source_size != 0 || source_offset != 0 || segment_end != b.len()))
        || (source_count != 0
            && (source_size != 8
                || source_offset < segment_end
                || source_offset % 8 != 0
                || source_offset
                    .checked_add(source_bytes)
                    .filter(|end| *end == b.len())
                    .is_none()
                || b[segment_end..source_offset].iter().any(|v| *v != 0)))
    {
        return Err(KadError::InvalidSourceCopies);
    }
    let mut logical_end = 0u64;
    let mut previous_logical_end = 0u64;
    let mut loaded_sum = 0u64;
    let mut entry_matches = 0usize;
    for index in 0..segment_count {
        let o = segment_offset + index * KAD_SEGMENT_SIZE;
        let logical = g64(b, o);
        let content = g64(b, o + 8);
        let memory = g64(b, o + 16);
        let runtime = g64(b, o + 24);
        let resource = g64(b, o + 32);
        let resource_offset = g64(b, o + 40);
        let address_space = g16(b, o + 48);
        let flags = g16(b, o + 50);
        if memory == 0
            || content > memory
            || resource == 0
            || flags & !0x0f != 0
            || !(1..=3).contains(&address_space)
            || g32(b, o + 52) != 0
            || runtime.checked_add(memory).is_none()
            || resource_offset.checked_add(memory).is_none()
        {
            return Err(KadError::InvalidSegment);
        }
        let logical_end_i = logical.checked_add(memory).ok_or(KadError::SizeOverflow)?;
        if index != 0 && logical < previous_logical_end {
            return Err(KadError::InvalidSegment);
        }
        previous_logical_end = logical_end_i;
        logical_end = logical_end.max(logical_end_i);
        loaded_sum = loaded_sum
            .checked_add(memory)
            .ok_or(KadError::SizeOverflow)?;
        let zero_tail = content < memory;
        if zero_tail != (flags & KAD_SEGMENT_ZERO_FILL_TAIL != 0) || (content == 0 && !zero_tail) {
            return Err(KadError::InvalidSegment);
        }
        if address_space == g16(b, 54)
            && entry >= runtime
            && entry < runtime.checked_add(content).ok_or(KadError::SizeOverflow)?
        {
            entry_matches += 1;
            if flags & KAD_SEGMENT_EXECUTABLE == 0 || entry_index != index {
                return Err(KadError::InvalidEntry);
            }
        }
        for prior in 0..index {
            let p = segment_offset + prior * KAD_SEGMENT_SIZE;
            if g16(b, p + 48) == address_space {
                let pbase = g64(b, p + 24);
                let pend = pbase
                    .checked_add(g64(b, p + 16))
                    .ok_or(KadError::SizeOverflow)?;
                let end = runtime.checked_add(memory).ok_or(KadError::SizeOverflow)?;
                if runtime < pend && pbase < end {
                    return Err(KadError::InvalidSegment);
                }
            }
        }
    }
    if loaded_sum != loaded_size || logical_end > logical_size || entry_matches != 1 {
        return Err(KadError::InvalidEntry);
    }
    match g16(b, 46) {
        1 if segment_count == 1
            && g64(b, segment_offset) == 0
            && g64(b, segment_offset + 16) == loaded_size
            && entry_index == 0 => {}
        2 if segment_count >= 2 => {}
        _ => return Err(KadError::InvalidRepresentation),
    }
    let mut previous = 0u64;
    for i in 0..source_count {
        let id = g64(b, source_offset + i * 8);
        if id == 0 || id <= previous {
            return Err(KadError::InvalidSourceCopies);
        }
        previous = id;
    }
    Ok(())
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
    const EXEC: u16 = KAD_SEGMENT_EXECUTABLE | KAD_SEGMENT_READABLE;
    fn one() -> KernelSegment {
        KernelSegment {
            logical_offset: 0,
            content_length: 0x1800,
            memory_length: 0x2000,
            runtime_base: 0xffff_8000_0020_0000,
            resource_id: 0x100,
            resource_offset: 0,
            runtime_address_space_id: 3,
            flags: EXEC | KAD_SEGMENT_ZERO_FILL_TAIL,
        }
    }
    fn sample<'a>(segments: &'a [KernelSegment]) -> KernelArtifact<'a> {
        KernelArtifact {
            instance_id: 16,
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
            entry_address: 0xffff_8000_0020_0100,
            entry_segment_index: 0,
            segments,
            source_copies: &[],
        }
    }
    #[test]
    fn emits_exact_contiguous_kad() {
        let segment = one();
        let mut out = [0u8; 256];
        let n = sample(&[segment]).encode(&mut out).unwrap();
        assert_eq!(n, 168);
        assert_eq!(&out[..4], &6u32.to_le_bytes());
        assert_eq!(&out[84..88], &[56, 0, 1, 0]);
        assert_eq!(&out[112..120], &[0; 8]);
        assert_eq!(&out[160..164], &[3, 0, 0x0b, 0]);
        assert_eq!(&out[164..168], &[0; 4]);
    }
    #[test]
    fn emits_sorted_source_copy_ids() {
        let segment = one();
        let segments = [segment];
        let copies = [4, 9];
        let mut k = sample(&segments);
        k.source_copies = &copies;
        let mut out = [0u8; 256];
        assert_eq!(k.encode(&mut out), Ok(184));
        assert_eq!(&out[96..100], &[2, 0, 8, 0]);
        assert_eq!(&out[104..112], &168u64.to_le_bytes());
        assert_eq!(
            &out[168..184],
            &[4, 0, 0, 0, 0, 0, 0, 0, 9, 0, 0, 0, 0, 0, 0, 0]
        );
    }
    #[test]
    fn rejects_bad_segment_and_entry_contracts() {
        let mut segment = one();
        segment.resource_id = 0;
        assert_eq!(
            sample(&[segment]).encode(&mut [0; 256]),
            Err(KadError::InvalidSegment)
        );
        let mut segment = one();
        segment.flags &= !KAD_SEGMENT_EXECUTABLE;
        assert_eq!(
            sample(&[segment]).encode(&mut [0; 256]),
            Err(KadError::InvalidEntry)
        );
    }
    #[test]
    fn validates_encoded_wire_record_and_rejects_reserved_bytes() {
        let segment = one();
        let segments = [segment];
        let artifact = sample(&segments);
        let mut bytes = [0u8; 256];
        let size = artifact.encode(&mut bytes).unwrap();
        let view = super::super::record::RecordView {
            type_id: KAD_TYPE_ID,
            schema_major: 1,
            schema_minor: 0,
            flags: RECORD_FLAG_CRITICAL,
            instance_id: 16,
            record: &bytes[..size],
        };
        assert_eq!(validate_record(view, 1), Ok(()));
        bytes[48] = 1;
        let bad_view = super::super::record::RecordView {
            type_id: KAD_TYPE_ID,
            schema_major: 1,
            schema_minor: 0,
            flags: RECORD_FLAG_CRITICAL,
            instance_id: 16,
            record: &bytes[..size],
        };
        assert_eq!(validate_record(bad_view, 1), Err(KadError::InvalidFormat));
    }
    #[test]
    fn rejects_malformed_segment_extent_and_source_list() {
        let segment = one();
        let segments = [segment];
        let copies = [4u64];
        let mut artifact = sample(&segments);
        artifact.source_copies = &copies;
        let mut bytes = [0u8; 256];
        let size = artifact.encode(&mut bytes).unwrap();
        bytes[104..112].copy_from_slice(&u64::MAX.to_le_bytes());
        let view = super::super::record::RecordView {
            type_id: KAD_TYPE_ID,
            schema_major: 1,
            schema_minor: 0,
            flags: RECORD_FLAG_CRITICAL,
            instance_id: 16,
            record: &bytes[..size],
        };
        assert_eq!(validate_record(view, 1), Err(KadError::InvalidSourceCopies));
    }
    #[test]
    fn rejects_duplicate_source_copies_and_overlap() {
        let segment = one();
        let segments = [segment];
        let duplicate_copies = [4, 4];
        let mut k = sample(&segments);
        k.source_copies = &duplicate_copies;
        assert_eq!(k.encode(&mut [0; 256]), Err(KadError::InvalidSourceCopies));
        let a = one();
        let mut b = one();
        b.logical_offset = 0x2000;
        b.runtime_base += 0x1000;
        let segments = [a, b];
        let mut k = sample(&segments);
        k.representation_kind = 2;
        k.logical_size = 0x4000;
        k.loaded_size = 0x4000;
        assert_eq!(k.encode(&mut [0; 512]), Err(KadError::InvalidSegment));
    }
}
