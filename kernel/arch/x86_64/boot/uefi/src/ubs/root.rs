//! UBS 1.0 72-byte handoff-root encoder.
//!
//! This encodes framing and identity metadata only. A valid root does not by
//! itself establish CHP conformance: callers must supply a complete, validated
//! mandatory record set and matching profile/architecture contracts.

pub const ROOT_HEADER_SIZE: usize = 72;
pub const ROOT_MAGIC: [u8; 8] = [0x55, 0x42, 0x53, 0x00, 0x0d, 0x0a, 0x1a, 0x0a];
pub const ABI_MAJOR: u16 = 1;
pub const ABI_MINOR: u16 = 0;
pub const CHP_CORE_ID: u32 = 1;
pub const CHP_CORE_MAJOR: u16 = 1;
pub const CHP_CORE_MINOR: u16 = 0;
pub const CHP_BASELINE_PROFILE_ID: u32 = 1;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum RootEncodeError {
    EmptyRecordStream,
    InvalidRecordCount,
    InvalidProfileIdentity,
    InvalidArchitectureIdentity,
    InvalidEntryProfileIdentity,
    SizeOverflow,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct HandoffRoot {
    pub profile_id: u32,
    pub profile_major: u16,
    pub profile_minor: u16,
    pub architecture_id: u16,
    pub architecture_revision: u16,
    pub entry_profile_id: u32,
    pub entry_profile_major: u16,
    pub entry_profile_minor: u16,
}

impl HandoffRoot {
    pub fn encode(
        self,
        records_size: usize,
        record_count: u32,
    ) -> Result<[u8; ROOT_HEADER_SIZE], RootEncodeError> {
        if records_size == 0 {
            return Err(RootEncodeError::EmptyRecordStream);
        }
        if record_count == 0 {
            return Err(RootEncodeError::InvalidRecordCount);
        }
        if self.profile_id == 0 || self.profile_major == 0 {
            return Err(RootEncodeError::InvalidProfileIdentity);
        }
        if self.architecture_id == 0 || self.architecture_revision == 0 {
            return Err(RootEncodeError::InvalidArchitectureIdentity);
        }
        if self.entry_profile_id == 0 || self.entry_profile_major == 0 {
            return Err(RootEncodeError::InvalidEntryProfileIdentity);
        }
        let total_size_usize = ROOT_HEADER_SIZE
            .checked_add(records_size)
            .ok_or(RootEncodeError::SizeOverflow)?;
        let total_size =
            u64::try_from(total_size_usize).map_err(|_| RootEncodeError::SizeOverflow)?;
        let records_size =
            u64::try_from(records_size).map_err(|_| RootEncodeError::SizeOverflow)?;
        let mut out = [0u8; ROOT_HEADER_SIZE];
        out[0..8].copy_from_slice(&ROOT_MAGIC);
        put16(&mut out, 8, ABI_MAJOR);
        put16(&mut out, 10, ABI_MINOR);
        put16(&mut out, 12, ROOT_HEADER_SIZE as u16);
        // root_flags [14,16) are zero for ABI 1.0.
        put64(&mut out, 16, total_size);
        put64(&mut out, 24, ROOT_HEADER_SIZE as u64);
        put64(&mut out, 32, records_size);
        put32(&mut out, 40, record_count);
        put32(&mut out, 44, self.profile_id);
        put16(&mut out, 48, self.profile_major);
        put16(&mut out, 50, self.profile_minor);
        put16(&mut out, 52, self.architecture_id);
        put16(&mut out, 54, self.architecture_revision);
        put32(&mut out, 56, self.entry_profile_id);
        put16(&mut out, 60, CHP_CORE_MAJOR);
        put16(&mut out, 62, CHP_CORE_MINOR);
        put32(&mut out, 64, CHP_CORE_ID);
        put16(&mut out, 68, self.entry_profile_major);
        put16(&mut out, 70, self.entry_profile_minor);
        Ok(out)
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum RootValidateError {
    TruncatedRoot,
    InvalidMagic,
    UnsupportedAbi,
    InvalidRootFlags,
    InvalidExtent,
    UnsupportedProfile,
    UnsupportedChp,
    UnsupportedArchitecture,
    InvalidEntryProfile,
    RecordStream(super::record::RecordParseError),
    CoreSemantic(super::core::CoreSemanticError),
    Mrid(super::mrid::MridError),
    Rdr(super::rdr::RdrError),
    Epd(super::epd::EpdError),
    Platform(super::platform::PlatformError),
    EntryProfileMismatch,
}

/// Validates root framing, bounded record framing, baseline CHP cardinality,
/// and agreement between root identity and the mandatory EPD.
pub fn validate_chp_handoff<'a>(
    handoff: &'a [u8],
    views: &mut [Option<super::record::RecordView<'a>>],
    coverage: &mut [super::mrid::CoverageEntry],
) -> Result<usize, RootValidateError> {
    use super::record::{RECORD_FLAG_CRITICAL, RecordParseError, parse_record_stream};
    if handoff.len() < ROOT_HEADER_SIZE {
        return Err(RootValidateError::TruncatedRoot);
    }
    let root = &handoff[..ROOT_HEADER_SIZE];
    if root[..8] != ROOT_MAGIC {
        return Err(RootValidateError::InvalidMagic);
    }
    if get16(root, 8) != ABI_MAJOR
        || get16(root, 10) != ABI_MINOR
        || get16(root, 12) as usize != ROOT_HEADER_SIZE
    {
        return Err(RootValidateError::UnsupportedAbi);
    }
    if get16(root, 14) != 0 {
        return Err(RootValidateError::InvalidRootFlags);
    }
    let total = usize::try_from(get64(root, 16)).map_err(|_| RootValidateError::InvalidExtent)?;
    let records_offset =
        usize::try_from(get64(root, 24)).map_err(|_| RootValidateError::InvalidExtent)?;
    let records_size =
        usize::try_from(get64(root, 32)).map_err(|_| RootValidateError::InvalidExtent)?;
    let count = get32(root, 40) as usize;
    let end = records_offset
        .checked_add(records_size)
        .ok_or(RootValidateError::InvalidExtent)?;
    if total != handoff.len()
        || records_offset != ROOT_HEADER_SIZE
        || records_size == 0
        || end != total
        || count == 0
    {
        return Err(RootValidateError::InvalidExtent);
    }
    if get32(root, 44) != CHP_BASELINE_PROFILE_ID || get16(root, 48) != 1 || get16(root, 50) != 0 {
        return Err(RootValidateError::UnsupportedProfile);
    }
    if get32(root, 64) != CHP_CORE_ID
        || get16(root, 60) != CHP_CORE_MAJOR
        || get16(root, 62) != CHP_CORE_MINOR
    {
        return Err(RootValidateError::UnsupportedChp);
    }
    let architecture = get16(root, 52);
    if !(1..=3).contains(&architecture) || get16(root, 54) != 1 {
        return Err(RootValidateError::UnsupportedArchitecture);
    }
    let entry_id = get32(root, 56);
    let entry_major = get16(root, 68);
    let entry_minor = get16(root, 70);
    if entry_id == 0 || entry_major == 0 {
        return Err(RootValidateError::InvalidEntryProfile);
    }

    parse_record_stream(&handoff[records_offset..end], count, views)
        .map_err(RootValidateError::RecordStream)?;
    let mut counts = [0u32; 8];
    let mut epd = None;
    for view in views[..count].iter().flatten() {
        if (1..=7).contains(&view.type_id) {
            if view.schema_major != 1 || view.schema_minor != 0 {
                return Err(RootValidateError::RecordStream(
                    RecordParseError::UnsupportedCoreSchema,
                ));
            }
            if view.type_id != 5 && view.type_id != 7 && view.flags & RECORD_FLAG_CRITICAL == 0 {
                return Err(RootValidateError::RecordStream(
                    RecordParseError::NonCriticalMandatoryRecord,
                ));
            }
            counts[view.type_id as usize] += 1;
            if view.type_id == 2 {
                epd = Some(*view);
            }
        } else if !(8..=13).contains(&view.type_id) && view.flags & RECORD_FLAG_CRITICAL != 0 {
            return Err(RootValidateError::RecordStream(
                RecordParseError::UnsupportedCriticalRecord,
            ));
        }
    }
    for id in [1usize, 2, 3, 4, 6] {
        if counts[id] == 0 {
            return Err(RootValidateError::RecordStream(
                RecordParseError::MissingMandatoryRecord,
            ));
        }
        if counts[id] != 1 {
            return Err(RootValidateError::RecordStream(
                RecordParseError::DuplicateMandatoryRecord,
            ));
        }
    }
    if counts[5] == 0 {
        return Err(RootValidateError::RecordStream(
            RecordParseError::MissingMandatoryRecord,
        ));
    }
    if !views[..count]
        .iter()
        .flatten()
        .any(|view| view.type_id == 5 && view.flags & RECORD_FLAG_CRITICAL != 0)
    {
        return Err(RootValidateError::RecordStream(
            RecordParseError::NonCriticalMandatoryRecord,
        ));
    }
    let epd = epd.ok_or(RootValidateError::RecordStream(
        RecordParseError::MissingMandatoryRecord,
    ))?;
    let payload = epd.payload();
    if payload.len() < 264
        || get16(payload, 0) != architecture
        || get16(payload, 2) != get16(root, 54)
        || get32(payload, 4) != entry_id
        || get16(payload, 8) != entry_major
        || get16(payload, 10) != entry_minor
    {
        return Err(RootValidateError::EntryProfileMismatch);
    }
    super::core::validate_bcr_bpir(&views[..count], architecture)
        .map_err(RootValidateError::CoreSemantic)?;
    if architecture == 1 {
        let bcr = views[..count]
            .iter()
            .flatten()
            .find(|record| record.type_id == 1)
            .copied()
            .ok_or(RootValidateError::RecordStream(
                RecordParseError::MissingMandatoryRecord,
            ))?;
        let environment = get16(bcr.record, 26);
        let expected_environment = match entry_id {
            0x0001_0001 => 2, // BARE_METAL
            0x0001_0002 => 3, // GUEST
            _ => return Err(RootValidateError::InvalidEntryProfile),
        };
        if environment != expected_environment {
            return Err(RootValidateError::EntryProfileMismatch);
        }
    }
    let mrid = views[..count]
        .iter()
        .flatten()
        .find(|record| record.type_id == 4)
        .copied()
        .ok_or(RootValidateError::RecordStream(
            RecordParseError::MissingMandatoryRecord,
        ))?;
    super::mrid::decode_record(mrid, coverage).map_err(RootValidateError::Mrid)?;
    Ok(count)
}

/// Full baseline gate: root/framing, BCR/BPIR, MRID, EPD identity, and
/// the complete RDR resource graph/coverage/cache-policy set.
pub fn validate_chp_handoff_full<'a>(
    handoff: &'a [u8],
    views: &mut [Option<super::record::RecordView<'a>>],
    coverage: &mut [super::mrid::CoverageEntry],
    resources: &mut [super::rdr::ResourceDescription<'a>],
    states: &mut [u8],
    stack_nodes: &mut [usize],
    stack_edges: &mut [usize],
) -> Result<usize, RootValidateError> {
    let count = validate_chp_handoff(handoff, views, coverage)?;
    let resource_count = super::rdr::validate_rdr_record_set(
        &views[..count],
        coverage,
        resources,
        states,
        stack_nodes,
        stack_edges,
    )
    .map_err(RootValidateError::Rdr)?;
    if resource_count == 0 {
        return Err(RootValidateError::Rdr(
            super::rdr::RdrError::InvalidIdentity,
        ));
    }
    let epd = views[..count]
        .iter()
        .flatten()
        .find(|record| record.type_id == 2)
        .copied()
        .ok_or(RootValidateError::RecordStream(
            super::record::RecordParseError::MissingMandatoryRecord,
        ))?;
    let kad = views[..count]
        .iter()
        .flatten()
        .find(|record| record.type_id == super::kad::KAD_TYPE_ID)
        .copied()
        .ok_or(RootValidateError::RecordStream(
            super::record::RecordParseError::MissingMandatoryRecord,
        ))?;
    super::epd::validate_record_against_kad(
        epd,
        kad,
        get16(handoff, 52),
        get16(handoff, 54),
        get32(handoff, 56),
        get16(handoff, 68),
        get16(handoff, 70),
    )
    .map_err(RootValidateError::Epd)?;
    super::epd::validate_record_resources(
        epd,
        kad,
        &resources[..resource_count],
        handoff.as_ptr() as u64,
        get64(handoff, 16),
    )
    .map_err(RootValidateError::Epd)?;
    super::platform::validate(
        &views[..count],
        &resources[..resource_count],
        states,
        stack_nodes,
        stack_edges,
    )
    .map_err(RootValidateError::Platform)?;
    Ok(count)
}

fn get16(bytes: &[u8], o: usize) -> u16 {
    u16::from_le_bytes([bytes[o], bytes[o + 1]])
}
fn get32(bytes: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(bytes[o..o + 4].try_into().unwrap())
}
fn get64(bytes: &[u8], o: usize) -> u64 {
    u64::from_le_bytes(bytes[o..o + 8].try_into().unwrap())
}

fn put16(out: &mut [u8], offset: usize, value: u16) {
    out[offset..offset + 2].copy_from_slice(&value.to_le_bytes());
}
fn put32(out: &mut [u8], offset: usize, value: u32) {
    out[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
}
fn put64(out: &mut [u8], offset: usize, value: u64) {
    out[offset..offset + 8].copy_from_slice(&value.to_le_bytes());
}

#[cfg(test)]
mod tests {
    use super::*;

    fn root() -> HandoffRoot {
        HandoffRoot {
            profile_id: CHP_BASELINE_PROFILE_ID,
            profile_major: 1,
            profile_minor: 0,
            architecture_id: 1,
            architecture_revision: 1,
            entry_profile_id: 0x0001_0001,
            entry_profile_major: 1,
            entry_profile_minor: 0,
        }
    }

    #[test]
    fn encodes_exact_root_header_and_checked_extent() {
        let bytes = root().encode(136, 1).unwrap();
        assert_eq!(&bytes[0..8], &ROOT_MAGIC);
        assert_eq!(&bytes[8..10], &1u16.to_le_bytes());
        assert_eq!(&bytes[12..14], &72u16.to_le_bytes());
        assert_eq!(&bytes[14..16], &[0; 2]);
        assert_eq!(&bytes[16..24], &208u64.to_le_bytes());
        assert_eq!(&bytes[24..32], &72u64.to_le_bytes());
        assert_eq!(&bytes[32..40], &136u64.to_le_bytes());
        assert_eq!(&bytes[40..44], &1u32.to_le_bytes());
        assert_eq!(&bytes[64..68], &1u32.to_le_bytes());
    }

    #[test]
    fn rejects_missing_or_zero_profile_and_architecture_identity() {
        assert_eq!(root().encode(0, 1), Err(RootEncodeError::EmptyRecordStream));
        assert_eq!(
            root().encode(24, 0),
            Err(RootEncodeError::InvalidRecordCount)
        );
        let mut bad = root();
        bad.profile_id = 0;
        assert_eq!(
            bad.encode(24, 1),
            Err(RootEncodeError::InvalidProfileIdentity)
        );
        let mut bad = root();
        bad.architecture_revision = 0;
        assert_eq!(
            bad.encode(24, 1),
            Err(RootEncodeError::InvalidArchitectureIdentity)
        );
    }
    #[test]
    fn validates_complete_root_record_framing_and_epd_identity() {
        use super::super::record::{RECORD_FLAG_CRITICAL, RecordHeader, RecordStream};
        let mut bcr = [0u8; 64];
        bcr[0..2].copy_from_slice(&1u16.to_le_bytes());
        bcr[2..4].copy_from_slice(&2u16.to_le_bytes());
        bcr[4..6].copy_from_slice(&3u16.to_le_bytes());
        bcr[6..8].copy_from_slice(&2u16.to_le_bytes());
        bcr[20..22].copy_from_slice(&2u16.to_le_bytes());
        bcr[22..24].copy_from_slice(&2u16.to_le_bytes());
        bcr[36..38].copy_from_slice(&1u16.to_le_bytes());
        bcr[38..40].copy_from_slice(&1u16.to_le_bytes());
        bcr[40..44].copy_from_slice(&14u32.to_le_bytes());

        let mut bpir = [0u8; 44];
        bpir[0..2].copy_from_slice(&1u16.to_le_bytes());
        bpir[2..4].copy_from_slice(&1u16.to_le_bytes());
        bpir[4..8].copy_from_slice(&1u32.to_le_bytes());
        bpir[8..12].copy_from_slice(&1u32.to_le_bytes());
        bpir[12..14].copy_from_slice(&1u16.to_le_bytes());
        bpir[14..16].copy_from_slice(&32u16.to_le_bytes());
        bpir[16..18].copy_from_slice(&1u16.to_le_bytes());

        let mut mrid = [0u8; 80];
        mrid[4..6].copy_from_slice(&40u16.to_le_bytes());
        mrid[6..8].copy_from_slice(&1u16.to_le_bytes());
        mrid[8..16].copy_from_slice(&64u64.to_le_bytes());
        mrid[16..20].copy_from_slice(&1u32.to_le_bytes());
        mrid[20..22].copy_from_slice(&1u16.to_le_bytes());
        mrid[22..24].copy_from_slice(&1u16.to_le_bytes());
        mrid[40..42].copy_from_slice(&1u16.to_le_bytes());
        mrid[42..44].copy_from_slice(&1u16.to_le_bytes());

        let mut epd = [0u8; 264];
        epd[0..2].copy_from_slice(&1u16.to_le_bytes());
        epd[2..4].copy_from_slice(&1u16.to_le_bytes());
        epd[4..8].copy_from_slice(&0x0001_0001u32.to_le_bytes());
        epd[8..10].copy_from_slice(&1u16.to_le_bytes());

        let mut cache_attr = [0u8; 16];
        cache_attr[0..2].copy_from_slice(&1u16.to_le_bytes());
        cache_attr[2..4].copy_from_slice(&1u16.to_le_bytes());
        cache_attr[4..8].copy_from_slice(&2u32.to_le_bytes());
        cache_attr[8..10].copy_from_slice(&5u16.to_le_bytes());
        let resource = super::super::rdr::ResourceDescription {
            instance_id: 15,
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
            attributes: &cache_attr,
            relationships: &[],
        };
        let mut rdr_wire = [0u8; 256];
        let rdr_size = resource.encode(&mut rdr_wire).unwrap();
        let mut stream = RecordStream::<1024>::new();
        stream
            .push(
                RecordHeader {
                    type_id: 1,
                    schema_major: 1,
                    schema_minor: 0,
                    flags: RECORD_FLAG_CRITICAL,
                    record_size: 88,
                    instance_id: 11,
                },
                &bcr,
            )
            .unwrap();
        stream
            .push(
                RecordHeader {
                    type_id: 3,
                    schema_major: 1,
                    schema_minor: 0,
                    flags: RECORD_FLAG_CRITICAL,
                    record_size: 68,
                    instance_id: 13,
                },
                &bpir,
            )
            .unwrap();
        stream
            .push(
                RecordHeader {
                    type_id: 4,
                    schema_major: 1,
                    schema_minor: 0,
                    flags: RECORD_FLAG_CRITICAL,
                    record_size: 104,
                    instance_id: 14,
                },
                &mrid,
            )
            .unwrap();
        stream
            .push(
                RecordHeader {
                    type_id: 5,
                    schema_major: 1,
                    schema_minor: 0,
                    flags: RECORD_FLAG_CRITICAL,
                    record_size: rdr_size as u32,
                    instance_id: 15,
                },
                &rdr_wire[24..rdr_size],
            )
            .unwrap();
        stream
            .push(
                RecordHeader {
                    type_id: 6,
                    schema_major: 1,
                    schema_minor: 0,
                    flags: RECORD_FLAG_CRITICAL,
                    record_size: 24,
                    instance_id: 16,
                },
                &[],
            )
            .unwrap();
        stream
            .push(
                RecordHeader {
                    type_id: 2,
                    schema_major: 1,
                    schema_minor: 0,
                    flags: RECORD_FLAG_CRITICAL,
                    record_size: 288,
                    instance_id: 12,
                },
                &epd,
            )
            .unwrap();
        let header = root().encode(stream.len(), stream.record_count()).unwrap();
        let mut handoff = [0u8; 1096];
        handoff[..72].copy_from_slice(&header);
        handoff[72..72 + stream.len()].copy_from_slice(stream.as_bytes());
        let mut views = [None; 8];
        let mut coverage = [super::super::mrid::CoverageEntry {
            address_space_id: 0,
            coverage_kind: 0,
            completeness: 0,
            provenance_kind: 0,
            scope_base: 0,
            scope_length: 0,
            provenance_source_id: 0,
        }; 1];
        assert_eq!(
            validate_chp_handoff(&handoff[..72 + stream.len()], &mut views, &mut coverage),
            Ok(6)
        );
        let mut resources = [resource];
        let mut states = [0u8; 1];
        let mut stack_nodes = [0usize; 1];
        let mut stack_edges = [0usize; 1];
        // The compact framing fixture intentionally uses placeholder EPD/KAD
        // payloads; the full semantic gate must reject them rather than treating
        // valid record framing as a complete kernel-entry contract.
        assert_eq!(
            validate_chp_handoff_full(
                &handoff[..72 + stream.len()],
                &mut views,
                &mut coverage,
                &mut resources,
                &mut states,
                &mut stack_nodes,
                &mut stack_edges
            ),
            Err(RootValidateError::Epd(
                super::super::epd::EpdError::InvalidIdentity
            ))
        );
        let mut bad_handoff = [0u8; 1096];

        epd[4..8].copy_from_slice(&0x1234u32.to_le_bytes());
        let mut bad = RecordStream::<1024>::new();
        bad.push(
            RecordHeader {
                type_id: 1,
                schema_major: 1,
                schema_minor: 0,
                flags: 1,
                record_size: 88,
                instance_id: 11,
            },
            &bcr,
        )
        .unwrap();
        bad.push(
            RecordHeader {
                type_id: 3,
                schema_major: 1,
                schema_minor: 0,
                flags: 1,
                record_size: 68,
                instance_id: 13,
            },
            &bpir,
        )
        .unwrap();
        bad.push(
            RecordHeader {
                type_id: 4,
                schema_major: 1,
                schema_minor: 0,
                flags: 1,
                record_size: 104,
                instance_id: 14,
            },
            &mrid,
        )
        .unwrap();
        bad.push(
            RecordHeader {
                type_id: 5,
                schema_major: 1,
                schema_minor: 0,
                flags: 1,
                record_size: rdr_size as u32,
                instance_id: 15,
            },
            &rdr_wire[24..rdr_size],
        )
        .unwrap();
        bad.push(
            RecordHeader {
                type_id: 6,
                schema_major: 1,
                schema_minor: 0,
                flags: 1,
                record_size: 24,
                instance_id: 16,
            },
            &[],
        )
        .unwrap();
        bad.push(
            RecordHeader {
                type_id: 2,
                schema_major: 1,
                schema_minor: 0,
                flags: 1,
                record_size: 288,
                instance_id: 12,
            },
            &epd,
        )
        .unwrap();
        let header = root().encode(bad.len(), bad.record_count()).unwrap();
        bad_handoff[..72].copy_from_slice(&header);
        bad_handoff[72..72 + bad.len()].copy_from_slice(bad.as_bytes());
        let mut bad_views = [None; 8];
        assert_eq!(
            validate_chp_handoff(
                &bad_handoff[..72 + bad.len()],
                &mut bad_views,
                &mut coverage
            ),
            Err(RootValidateError::EntryProfileMismatch)
        );
    }
}
