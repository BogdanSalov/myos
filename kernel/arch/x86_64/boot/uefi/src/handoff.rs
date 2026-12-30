//! Emits the initial x86_64 UEFI Core Handoff Profile.
use veldan_uefi_x86_64::{
    descriptor_tables::{DescriptorTableExtents, StackRange},
    elf_loader::{ElfLoadPlan, MAX_LOAD_SEGMENTS},
    memory_inventory::{MemoryInventory, build_mrid_coverage},
    memory_map::{MAX_MEMORY_REGIONS, MemoryMapSnapshot, TransitionMemoryPlan},
    paging::MtrrSnapshot,
    ubs::{
        bcr::BootContext,
        bpir::BootProcessorIdentity,
        epd::EntryProfileDescriptor,
        kad::{self, KernelArtifact, KernelSegment},
        mrid::{CoverageEntry, MemoryResourceInventory},
        rdr::{self, ResourceDescription},
        root::{HandoffRoot, ROOT_HEADER_SIZE},
        x86_64::ENTRY_PROFILE_X86_64_LONG_MODE_CPL0_BARE_METAL,
    },
};

pub const PAGES: usize = veldan_uefi_x86_64::ubs::initial::MAX_HANDOFF_BYTES / 4096;
const STACK: u64 = 10;
const ROOT: u64 = 11;
const TABLES: u64 = 12;
const GDT: u64 = 13;
const TSS: u64 = 14;
const IDT: u64 = 15;
const HANDLER: u64 = 16;
const IST: u64 = 17;
const KERNEL: u64 = 32;
const RAM: u32 = 64;
const PHYSICAL: u16 = 1;
const VIRTUAL: u16 = 3;
const READ_MAP: u32 = 9;
const WRITE: u32 = 2;
const EXECUTE: u32 = 4;

pub struct Handoff<'a> {
    pub root: u64,
    pub stack: StackRange,
    pub ist: [StackRange; 4],
    pub descriptors: DescriptorTableExtents,
    pub handler: StackRange,
    pub tables: StackRange,
    pub kernel: &'a ElfLoadPlan,
    pub architecture: &'a [u8; 128],
    pub mtrr: &'a MtrrSnapshot,
    pub pat: u64,
    pub apic_id: u32,
    pub arguments: &'a [u8],
    pub rsdp: Option<[u8; 36]>,
    pub graphics_present: bool,
    pub framebuffer: Option<veldan_uefi_x86_64::graphics_discovery::GraphicsObservation>,
}

struct Records<'a> {
    output: &'a mut [u8],
    end: usize,
    count: u32,
}

impl Records<'_> {
    fn append(&mut self, encode: impl FnOnce(&mut [u8]) -> Option<usize>) -> Option<()> {
        let start = self.end.next_multiple_of(8);
        self.output.get_mut(self.end..start)?.fill(0);
        self.end = start.checked_add(encode(self.output.get_mut(start..)?)?)?;
        self.count += 1;
        Some(())
    }

    fn resource(
        &mut self,
        id: u64,
        space: u16,
        extent: StackRange,
        rights: u32,
        relationships: &[[u8; 24]],
        handoff: &Handoff<'_>,
    ) -> Option<()> {
        let mut attributes = [0; 16];
        rdr::encode_x86_cache_policy_for_extent(
            handoff.mtrr,
            extent.base,
            extent.length,
            handoff.pat,
            0,
            &mut attributes,
        )
        .ok()?;
        self.append(|out| {
            ResourceDescription {
                instance_id: id as u32,
                critical: true,
                resource_id: id,
                resource_kind: 1,
                locator_kind: 1,
                address_space_id: space,
                unit_id: 1,
                locator_base: extent.base,
                locator_length: extent.length,
                classification: 3, // BOOT_ALLOCATION
                ownership_state: 2,
                access_flags: rights,
                sharing_policy: 0,
                lifetime_class: 2,
                release_event: 0,
                owner_kind: 5,
                owner_id: 0,
                consumer_scope_id: 0,
                resource_flags: 1,
                alignment: 16,
                granularity: 1,
                attributes: &attributes,
                relationships: relationships.as_flattened(),
            }
            .encode(out)
            .ok()
        })
    }
}

fn depends_on(target: u64) -> [u8; 24] {
    let mut bytes = [0; 24];
    bytes[..8].copy_from_slice(&target.to_le_bytes());
    bytes[8] = 4;
    bytes[10] = 1;
    bytes
}

impl Handoff<'_> {
    pub fn encode(
        &self,
        out: &mut [u8],
        map: &MemoryMapSnapshot,
        reservations: &TransitionMemoryPlan,
    ) -> Result<usize, &'static [u8]> {
        const EMPTY: CoverageEntry = CoverageEntry {
            address_space_id: 0,
            coverage_kind: 0,
            completeness: 0,
            provenance_kind: 0,
            scope_base: 0,
            scope_length: 0,
            provenance_source_id: 0,
        };
        let mut coverage = [EMPTY; MAX_MEMORY_REGIONS + 1];
        let count = build_mrid_coverage(map, &mut coverage).map_err(|_| &b"coverage"[..])?;
        coverage[count] = CoverageEntry {
            address_space_id: VIRTUAL,
            coverage_kind: 1,
            completeness: 2,
            provenance_kind: 2,
            ..EMPTY
        };
        let coverage = &coverage[..=count];

        let root_length = out.len() as u64;
        let mut records = Records {
            output: out,
            end: ROOT_HEADER_SIZE,
            count: 0,
        };
        records
            .append(|out| {
                BootContext {
                    instance_id: 1,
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
                    observation_provenance: 7,
                    inventory_scope_mode: 1,
                    mrid_instance_id: 4,
                    coverage_indices: &[],
                }
                .encode(out)
                .ok()
            })
            .ok_or(&b"BCR"[..])?;
        records
            .append(|out| {
                EntryProfileDescriptor {
                    instance_id: 2,
                    architecture_id: 1,
                    architecture_binding_revision: 1,
                    entry_profile_id: ENTRY_PROFILE_X86_64_LONG_MODE_CPL0_BARE_METAL,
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
                    root_address_space_id: VIRTUAL,
                    root_pointer: self.root,
                    entry_address_space_id: VIRTUAL,
                    entry_address: self.kernel.entry,
                    stack_address_space_id: VIRTUAL,
                    stack_usage_policy: 1,
                    stack_pointer: self.stack.base + self.stack.length,
                    stack_base: self.stack.base,
                    stack_length: self.stack.length,
                    stack_resource_id: STACK,
                    translation_root_address_space_id: PHYSICAL,
                    translation_granule_id: 1,
                    translation_root_address: self.tables.base,
                    translation_root_resource_id: TABLES,
                    translation_resources: &[TABLES],
                    architecture_state: self.architecture,
                }
                .encode(out)
                .ok()
            })
            .ok_or(&b"EPD"[..])?;
        records
            .append(|out| {
                BootProcessorIdentity {
                    instance_id: 3,
                    architecture_id: 1,
                    identifier_kind: 1,
                    namespace_registry_id: 1,
                    namespace_id: 1,
                    namespace_version: 1,
                    identifier_width_bits: 32,
                    scope_kind: 1,
                    identifier_value: self.apic_id.into(),
                    scope_id: 0,
                }
                .encode(out, 2)
                .ok()
            })
            .ok_or(&b"BPIR"[..])?;
        records
            .append(|out| {
                MemoryResourceInventory {
                    instance_id: 4,
                    classification_registry_id: 1,
                    classification_registry_version: 1,
                    unreported_range_policy: 1,
                    unreported_policy_contract_id: 0,
                    coverage,
                }
                .encode(out)
                .ok()
            })
            .ok_or(&b"MRID"[..])?;

        let mut tss_dependencies = [depends_on(STACK); 5];
        for (index, stack) in self.ist.iter().copied().enumerate() {
            let id = IST + index as u64;
            records
                .resource(id, VIRTUAL, stack, READ_MAP | WRITE, &[], self)
                .ok_or(&b"IST RDR"[..])?;
            tss_dependencies[index + 1] = depends_on(id);
        }
        let d = self.descriptors;
        let root = StackRange {
            base: self.root,
            length: root_length,
        };
        records
            .resource(ROOT, VIRTUAL, root, READ_MAP, &[], self)
            .ok_or(&b"root RDR"[..])?;
        records
            .resource(STACK, VIRTUAL, self.stack, READ_MAP | WRITE, &[], self)
            .ok_or(&b"stack RDR"[..])?;
        records
            .resource(TABLES, PHYSICAL, self.tables, READ_MAP | WRITE, &[], self)
            .ok_or(&b"paging RDR"[..])?;
        records
            .resource(
                HANDLER,
                VIRTUAL,
                self.handler,
                READ_MAP | EXECUTE,
                &[],
                self,
            )
            .ok_or(&b"handler RDR"[..])?;
        for (id, base, length, dependencies) in [
            (GDT, d.gdt_base, d.gdt_length, &[depends_on(TSS)][..]),
            (TSS, d.tss_base, d.tss_length, &tss_dependencies[..]),
            (IDT, d.idt_base, d.idt_length, &[depends_on(HANDLER)][..]),
        ] {
            records
                .resource(
                    id,
                    VIRTUAL,
                    StackRange { base, length },
                    READ_MAP,
                    dependencies,
                    self,
                )
                .ok_or(&b"descriptor RDR"[..])?;
        }

        if self.graphics_present {
            use veldan_uefi_x86_64::ubs::platform::{Edge, Framebuffer, Inventory, Node};
            // Identifies only the GOP instance observed while boot services
            // were active. It does not claim post-EBS framebuffer access.
            records
                .append(|out| {
                    Inventory {
                        instance_id: 25,
                        critical: self.framebuffer.is_some(),
                        scope_registry: 1,
                        scope_id: 1, // Current firmware graphics protocol observation
                        completeness: 2,
                        provenance: 1,
                    }
                    .encode(out)
                    .ok()
                })
                .ok_or(&b"graphics inventory"[..])?;
            let fb_edges = [Edge {
                target: 27,
                kind: 5,
                critical: true,
            }];
            records
                .append(|out| {
                    Node {
                        instance_id: 26,
                        critical: self.framebuffer.is_some(),
                        inventory: 25,
                        kind: 2,
                        class_registry: 1,
                        class_id: 1, // Early graphics-output facility
                        presence: 1,
                        discovery: 2,
                        configuration: 2,
                        operational: if self.framebuffer.is_some() { 1 } else { 0 },
                        availability: if self.framebuffer.is_some() { 1 } else { 0 },
                        authority: if self.framebuffer.is_some() { 1 } else { 0 },
                        evidence: if self.framebuffer.is_some() { 2 } else { 1 },
                        provenance: 1,
                        edges: if self.framebuffer.is_some() {
                            &fb_edges
                        } else {
                            &[]
                        },
                    }
                    .encode(out)
                    .ok()
                })
                .ok_or(&b"graphics node"[..])?;
            if let Some(fb) = self.framebuffer {
                records
                    .resource(
                        27,
                        VIRTUAL,
                        StackRange {
                            base: fb.base,
                            length: fb.size,
                        },
                        READ_MAP | WRITE,
                        &[],
                        self,
                    )
                    .ok_or(&b"framebuffer resource"[..])?;
                records
                    .append(|out| {
                        Framebuffer {
                            instance_id: 28,
                            critical: false,
                            facility: 26,
                            resource: 27,
                            offset: 0,
                            width: fb.width,
                            height: fb.height,
                            stride: fb.stride_bytes,
                            red: fb.masks[0],
                            green: fb.masks[1],
                            blue: fb.masks[2],
                            reserved: fb.masks[3],
                        }
                        .encode(out)
                        .ok()
                    })
                    .ok_or(&b"framebuffer descriptor"[..])?;
            }
        }

        if let Some(rsdp) = self.rsdp {
            records
                .append(|out| {
                    use veldan_uefi_x86_64::ubs::{initial::RSDP_TYPE, record::RecordHeader};
                    let record = out.get_mut(..60)?;
                    record[..24].copy_from_slice(
                        &RecordHeader {
                            type_id: RSDP_TYPE,
                            schema_major: 1,
                            schema_minor: 0,
                            flags: 0,
                            record_size: 60,
                            instance_id: 31,
                        }
                        .encode()
                        .ok()?,
                    );
                    record[24..].copy_from_slice(&rsdp);
                    Some(60)
                })
                .ok_or(&b"ACPI RSDP"[..])?;
        }
        if !self.arguments.is_empty() {
            records.append(|out| {
                use veldan_uefi_x86_64::ubs::record::RecordHeader;
                let size = 24 + self.arguments.len();
                let record = out.get_mut(..size)?;
                record[..24].copy_from_slice(&RecordHeader {
                    type_id: 0x8000_4d59,
                    schema_major: 1,
                    schema_minor: 0,
                    flags: 0,
                    record_size: size as u32,
                    instance_id: 0x4d59_0001,
                }.encode().ok()?);
                record[24..].copy_from_slice(self.arguments);
                Some(size)
            }).ok_or(&b"MyOS arguments"[..])?;
        }
        self.kernel_records(&mut records).ok_or(&b"KAD"[..])?;
        let inventory = MemoryInventory::build(map, reservations).map_err(|_| &b"inventory"[..])?;
        inventory.validate_against(map, reservations).map_err(|_| &b"inventory validation"[..])?;
        records.append(|out| veldan_uefi_x86_64::ubs::myos_memory::encode(&inventory,out))
            .ok_or(&b"MyOS memory observation"[..])?;
        let start = records.end.next_multiple_of(8);
        records
            .output
            .get_mut(records.end..start)
            .ok_or(&b"record padding"[..])?
            .fill(0);
        let batch = inventory
            .encode_conventional_ram_rdrs(
                self.mtrr,
                self.pat,
                0,
                coverage,
                RAM,
                RAM.into(),
                records.output.get_mut(start..).ok_or(&b"RAM buffer"[..])?,
            )
            .map_err(|_| &b"RAM RDR"[..])?;
        if batch.records != 0 {
            records.end = start + batch.bytes;
            records.count += batch.records as u32;
        }

        let header = HandoffRoot {
            profile_id: 1,
            profile_major: 1,
            profile_minor: 0,
            architecture_id: 1,
            architecture_revision: 1,
            entry_profile_id: ENTRY_PROFILE_X86_64_LONG_MODE_CPL0_BARE_METAL,
            entry_profile_major: 1,
            entry_profile_minor: 0,
        }
        .encode(records.end - ROOT_HEADER_SIZE, records.count)
        .map_err(|_| &b"root"[..])?;
        records.output[..ROOT_HEADER_SIZE].copy_from_slice(&header);
        Ok(records.end)
    }

    fn kernel_records(&self, records: &mut Records<'_>) -> Option<()> {
        let empty = KernelSegment {
            logical_offset: 0,
            content_length: 0,
            memory_length: 0,
            runtime_base: 0,
            resource_id: 0,
            resource_offset: 0,
            runtime_address_space_id: VIRTUAL,
            flags: 0,
        };
        let mut segments = [empty; MAX_LOAD_SEGMENTS];
        let segments = &mut segments[..self.kernel.segment_count()];
        for (index, output) in segments.iter_mut().enumerate() {
            let segment = self.kernel.segment(index)?;
            let id = KERNEL + index as u64;
            let writable = segment.flags & 2 != 0;
            let executable = segment.flags & 1 != 0;
            let rights =
                READ_MAP | if writable { WRITE } else { 0 } | if executable { EXECUTE } else { 0 };
            let length = segment.memory_size as u64;
            records.resource(
                id,
                PHYSICAL,
                StackRange {
                    base: segment.physical_address,
                    length: length.next_multiple_of(4096),
                },
                rights,
                &[],
                self,
            )?;
            *output = KernelSegment {
                content_length: segment.file_size as u64,
                memory_length: length,
                runtime_base: segment.virtual_address,
                resource_id: id,
                flags: kad::KAD_SEGMENT_READABLE
                    | if writable {
                        kad::KAD_SEGMENT_WRITABLE
                    } else {
                        0
                    }
                    | if executable {
                        kad::KAD_SEGMENT_EXECUTABLE
                    } else {
                        0
                    }
                    | if segment.file_size < segment.memory_size {
                        kad::KAD_SEGMENT_ZERO_FILL_TAIL
                    } else {
                        0
                    },
                ..empty
            };
        }
        segments.sort_unstable_by_key(|segment| segment.runtime_base);
        let image_base = segments.first()?.runtime_base;
        let mut loaded_size = 0;
        for segment in segments.iter_mut() {
            segment.logical_offset = segment.runtime_base - image_base;
            loaded_size += segment.memory_length;
        }
        let last = segments.last()?;
        let entry = self.kernel.entry;
        let entry_segment_index = segments.iter().position(|segment| {
            entry >= segment.runtime_base && entry < segment.runtime_base + segment.content_length
        })? as u32;
        records.append(|out| {
            KernelArtifact {
                instance_id: 6,
                artifact_id: 1,
                format_registry_id: 1,
                format_id: 1,
                format_version: 1,
                architecture_id: 1,
                representation_kind: if segments.len() == 1 { 1 } else { 2 },
                integrity_status: 0,
                entry_address_space_id: VIRTUAL,
                logical_size: last.logical_offset + last.memory_length,
                loaded_size,
                entry_address: entry,
                entry_segment_index,
                segments,
                source_copies: &[],
            }
            .encode(out)
            .ok()
        })
    }
}
