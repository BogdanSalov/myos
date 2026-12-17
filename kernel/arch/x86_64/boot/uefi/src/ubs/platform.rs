//! Candidate UBS device, platform facility, and linear framebuffer records.
use super::rdr::ResourceDescription;
use super::record::{RECORD_FLAG_CRITICAL, RecordHeader, RecordView};

pub const INVENTORY_TYPE: u32 = 8;
pub const NODE_TYPE: u32 = 9;
pub const FRAMEBUFFER_TYPE: u32 = 10;
const HEADER: usize = 24;
const INVENTORY_SIZE: usize = 56;
const NODE_FIXED: usize = 80;
const EDGE_SIZE: usize = 24;
const FRAMEBUFFER_SIZE: usize = 80;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum PlatformError {
    Header,
    Size,
    Value,
    Reference,
    Cycle,
    Resource,
    Overflow,
    UnsupportedRegistry,
}

fn u16_at(b: &[u8], i: usize) -> u16 {
    u16::from_le_bytes([b[i], b[i + 1]])
}
fn u32_at(b: &[u8], i: usize) -> u32 {
    u32::from_le_bytes(b[i..i + 4].try_into().unwrap())
}
fn u64_at(b: &[u8], i: usize) -> u64 {
    u64::from_le_bytes(b[i..i + 8].try_into().unwrap())
}
fn put16(b: &mut [u8], i: usize, v: u16) {
    b[i..i + 2].copy_from_slice(&v.to_le_bytes());
}
fn put32(b: &mut [u8], i: usize, v: u32) {
    b[i..i + 4].copy_from_slice(&v.to_le_bytes());
}
fn put64(b: &mut [u8], i: usize, v: u64) {
    b[i..i + 8].copy_from_slice(&v.to_le_bytes());
}
fn header(
    out: &mut [u8],
    kind: u32,
    id: u32,
    critical: bool,
    size: usize,
) -> Result<(), PlatformError> {
    if out.len() < size {
        return Err(PlatformError::Size);
    }
    let h = RecordHeader {
        type_id: kind,
        schema_major: 1,
        schema_minor: 0,
        flags: if critical { RECORD_FLAG_CRITICAL } else { 0 },
        record_size: size.try_into().map_err(|_| PlatformError::Size)?,
        instance_id: id,
    };
    out[..size].fill(0);
    out[..HEADER].copy_from_slice(&h.encode().map_err(|_| PlatformError::Header)?);
    Ok(())
}
fn check(view: RecordView<'_>, kind: u32, min: usize) -> Result<&[u8], PlatformError> {
    if view.type_id != kind
        || view.schema_major != 1
        || view.schema_minor != 0
        || view.instance_id == 0
    {
        return Err(PlatformError::Header);
    }
    if view.record.len() < min {
        return Err(PlatformError::Size);
    }
    Ok(view.record)
}

/// Scope is a namespace and non-zero identifier, never an implied global enumeration.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Inventory {
    pub instance_id: u32,
    pub critical: bool,
    pub scope_registry: u32,
    pub scope_id: u64,
    pub completeness: u16,
    pub provenance: u16,
}
impl Inventory {
    pub fn encode(self, out: &mut [u8]) -> Result<usize, PlatformError> {
        if self.scope_registry == 0
            || self.scope_id == 0
            || !(1..=5).contains(&self.completeness)
            || self.provenance > 7
        {
            return Err(PlatformError::Value);
        }
        header(
            out,
            INVENTORY_TYPE,
            self.instance_id,
            self.critical,
            INVENTORY_SIZE,
        )?;
        put32(out, 24, self.scope_registry);
        put64(out, 32, self.scope_id);
        put16(out, 40, self.completeness);
        put16(out, 42, self.provenance);
        Ok(INVENTORY_SIZE)
    }
    pub fn decode(view: RecordView<'_>) -> Result<Self, PlatformError> {
        let b = check(view, INVENTORY_TYPE, INVENTORY_SIZE)?;
        if b.len() != INVENTORY_SIZE || b[28..32].iter().chain(&b[44..56]).any(|x| *x != 0) {
            return Err(PlatformError::Size);
        }
        let x = Self {
            instance_id: view.instance_id,
            critical: view.flags & 1 != 0,
            scope_registry: u32_at(b, 24),
            scope_id: u64_at(b, 32),
            completeness: u16_at(b, 40),
            provenance: u16_at(b, 42),
        };
        if x.scope_registry == 0
            || x.scope_id == 0
            || !(1..=5).contains(&x.completeness)
            || x.provenance > 7
        {
            return Err(PlatformError::Value);
        }
        Ok(x)
    }
}

/// Edge target is a record instance ID for node edges and a resource ID for kind 5.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Edge {
    pub target: u64,
    pub kind: u16,
    pub critical: bool,
}
#[derive(Clone, Copy, Debug)]
pub struct Node<'a> {
    pub instance_id: u32,
    pub critical: bool,
    pub inventory: u32,
    pub kind: u16,
    pub class_registry: u32,
    pub class_id: u32,
    pub presence: u16,
    pub discovery: u16,
    pub configuration: u16,
    pub operational: u16,
    pub availability: u16,
    pub authority: u16,
    pub evidence: u16,
    pub provenance: u16,
    pub edges: &'a [Edge],
}
impl Node<'_> {
    pub fn encode(&self, out: &mut [u8]) -> Result<usize, PlatformError> {
        if self.inventory == 0
            || !(1..=2).contains(&self.kind)
            || self.class_registry == 0
            || self.class_id == 0
            || self.presence > 4
            || self.discovery > 7
            || self.configuration > 7
            || self.operational > 8
            || self.availability > 4
            || self.authority > 8
            || self.evidence > 2
            || self.provenance > 7
            || self.edges.len() > 4096
        {
            return Err(PlatformError::Value);
        }
        let size = NODE_FIXED
            .checked_add(
                self.edges
                    .len()
                    .checked_mul(EDGE_SIZE)
                    .ok_or(PlatformError::Overflow)?,
            )
            .ok_or(PlatformError::Overflow)?;
        header(out, NODE_TYPE, self.instance_id, self.critical, size)?;
        put32(out, 24, self.inventory);
        put16(out, 28, self.kind);
        put32(out, 32, self.class_registry);
        put32(out, 36, self.class_id);
        for (i, v) in [
            self.presence,
            self.discovery,
            self.configuration,
            self.operational,
            self.availability,
            self.authority,
            self.evidence,
            self.provenance,
        ]
        .iter()
        .enumerate()
        {
            put16(out, 40 + i * 2, *v);
        }
        put32(out, 56, self.edges.len() as u32);
        if !self.edges.is_empty() {
            put64(out, 64, NODE_FIXED as u64);
        }
        for (i, e) in self.edges.iter().enumerate() {
            if e.target == 0 || !(1..=10).contains(&e.kind) {
                return Err(PlatformError::Value);
            }
            let p = NODE_FIXED + i * EDGE_SIZE;
            put64(out, p, e.target);
            put16(out, p + 8, e.kind);
            put16(out, p + 10, u16::from(e.critical));
        }
        Ok(size)
    }
}

/// Linear framebuffer with explicit component masks and a resource-relative byte offset.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Framebuffer {
    pub instance_id: u32,
    pub critical: bool,
    pub facility: u32,
    pub resource: u64,
    pub offset: u64,
    pub width: u32,
    pub height: u32,
    pub stride: u32,
    pub red: u32,
    pub green: u32,
    pub blue: u32,
    pub reserved: u32,
}
impl Framebuffer {
    pub fn encode(self, out: &mut [u8]) -> Result<usize, PlatformError> {
        self.geometry()?;
        header(
            out,
            FRAMEBUFFER_TYPE,
            self.instance_id,
            self.critical,
            FRAMEBUFFER_SIZE,
        )?;
        put32(out, 24, self.facility);
        put64(out, 32, self.resource);
        put64(out, 40, self.offset);
        for (i, v) in [
            self.width,
            self.height,
            self.stride,
            self.red,
            self.green,
            self.blue,
            self.reserved,
        ]
        .iter()
        .enumerate()
        {
            put32(out, 48 + i * 4, *v);
        }
        Ok(FRAMEBUFFER_SIZE)
    }
    pub fn decode(view: RecordView<'_>) -> Result<Self, PlatformError> {
        let b = check(view, FRAMEBUFFER_TYPE, FRAMEBUFFER_SIZE)?;
        if b.len() != FRAMEBUFFER_SIZE || b[28..32].iter().chain(&b[76..80]).any(|x| *x != 0) {
            return Err(PlatformError::Size);
        }
        let f = Self {
            instance_id: view.instance_id,
            critical: view.flags & 1 != 0,
            facility: u32_at(b, 24),
            resource: u64_at(b, 32),
            offset: u64_at(b, 40),
            width: u32_at(b, 48),
            height: u32_at(b, 52),
            stride: u32_at(b, 56),
            red: u32_at(b, 60),
            green: u32_at(b, 64),
            blue: u32_at(b, 68),
            reserved: u32_at(b, 72),
        };
        f.geometry()?;
        Ok(f)
    }
    pub fn geometry(&self) -> Result<u64, PlatformError> {
        if self.facility == 0
            || self.resource == 0
            || self.width == 0
            || self.height == 0
            || !self.offset.is_multiple_of(4)
            || !self.stride.is_multiple_of(4)
        {
            return Err(PlatformError::Value);
        }
        let row = u64::from(self.width)
            .checked_mul(4)
            .ok_or(PlatformError::Overflow)?;
        if u64::from(self.stride) < row {
            return Err(PlatformError::Value);
        }
        let masks = [self.red, self.green, self.blue, self.reserved];
        if masks[..3].contains(&0) {
            return Err(PlatformError::Value);
        }
        for (i, &mask) in masks.iter().enumerate() {
            if masks[..i].iter().any(|prior| prior & mask != 0) {
                return Err(PlatformError::Value);
            }
            if mask != 0 {
                let normalized = mask >> mask.trailing_zeros();
                if normalized & normalized.wrapping_add(1) != 0 {
                    return Err(PlatformError::Value);
                }
            }
        }
        self.offset
            .checked_add(
                u64::from(self.stride)
                    .checked_mul(u64::from(self.height - 1))
                    .ok_or(PlatformError::Overflow)?,
            )
            .and_then(|v| v.checked_add(row))
            .ok_or(PlatformError::Overflow)
    }
    pub fn validate_resource(&self, r: &ResourceDescription<'_>) -> Result<(), PlatformError> {
        let end = self.geometry()?;
        if r.resource_id != self.resource
            || !r.critical
            || r.resource_kind != 1
            || r.locator_kind != 1
            || !matches!(r.address_space_id, 1..=3)
            || r.unit_id != 1
            || end > r.locator_length
            || r.access_flags & 0x0b != 0x0b
            || r.ownership_state != 2
            || r.owner_kind != 5
            || r.owner_id != 0
            || !matches!(r.lifetime_class, 1 | 2)
            || r.release_event != 0
        {
            return Err(PlatformError::Resource);
        }
        super::rdr::validate_x86_memory_cache_policy(r).map_err(|_| PlatformError::Resource)
    }
}

/// External identifiers preserve their registry and raw opaque bytes.
pub const IDENTIFIER_TYPE: u32 = 11;
/// Native platform data is bounded by a separately validated RDR.
pub const NATIVE_TYPE: u32 = 12;
const IDENTIFIER_FIXED: usize = 48;
const NATIVE_SIZE: usize = 72;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Identifier<'a> {
    pub instance_id: u32,
    pub critical: bool,
    pub node: u32,
    pub registry: u32,
    pub namespace: u32,
    pub value: &'a [u8],
}
impl Identifier<'_> {
    pub fn encode(self, out: &mut [u8]) -> Result<usize, PlatformError> {
        if self.node == 0
            || self.registry == 0
            || self.namespace == 0
            || self.value.is_empty()
            || self.value.len() > 4096
        {
            return Err(PlatformError::Value);
        }
        let size = IDENTIFIER_FIXED
            .checked_add(self.value.len())
            .ok_or(PlatformError::Overflow)?;
        header(out, IDENTIFIER_TYPE, self.instance_id, self.critical, size)?;
        put32(out, 24, self.node);
        put32(out, 28, self.registry);
        put32(out, 32, self.namespace);
        put32(out, 36, self.value.len() as u32);
        put64(out, 40, IDENTIFIER_FIXED as u64);
        out[IDENTIFIER_FIXED..size].copy_from_slice(self.value);
        Ok(size)
    }
    pub fn decode(view: RecordView<'_>) -> Result<Identifier<'_>, PlatformError> {
        let b = check(view, IDENTIFIER_TYPE, IDENTIFIER_FIXED)?;
        let size = u32_at(b, 36) as usize;
        if size == 0
            || size > 4096
            || IDENTIFIER_FIXED.checked_add(size) != Some(b.len())
            || u64_at(b, 40) != IDENTIFIER_FIXED as u64
        {
            return Err(PlatformError::Size);
        }
        let id = Identifier {
            instance_id: view.instance_id,
            critical: view.flags & 1 != 0,
            node: u32_at(b, 24),
            registry: u32_at(b, 28),
            namespace: u32_at(b, 32),
            value: &b[IDENTIFIER_FIXED..],
        };
        if id.node == 0 || id.registry == 0 || id.namespace == 0 {
            return Err(PlatformError::Value);
        }
        Ok(id)
    }
}

/// Format identifiers are namespaced. A native object is not a firmware callback.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct NativeDescription {
    pub instance_id: u32,
    pub critical: bool,
    pub inventory: u32,
    pub format_registry: u32,
    pub format_id: u32,
    pub revision: u32,
    pub resource: u64,
    pub offset: u64,
    pub length: u64,
    pub provenance: u16,
}
impl NativeDescription {
    pub fn encode(self, out: &mut [u8]) -> Result<usize, PlatformError> {
        self.validate_values()?;
        header(
            out,
            NATIVE_TYPE,
            self.instance_id,
            self.critical,
            NATIVE_SIZE,
        )?;
        put32(out, 24, self.inventory);
        put32(out, 28, self.format_registry);
        put32(out, 32, self.format_id);
        put32(out, 36, self.revision);
        put64(out, 40, self.resource);
        put64(out, 48, self.offset);
        put64(out, 56, self.length);
        put16(out, 64, self.provenance);
        Ok(NATIVE_SIZE)
    }
    fn validate_values(&self) -> Result<(), PlatformError> {
        if self.inventory == 0
            || self.format_registry == 0
            || self.format_id == 0
            || self.resource == 0
            || self.length == 0
            || self.provenance > 7
        {
            return Err(PlatformError::Value);
        }
        self.offset
            .checked_add(self.length)
            .ok_or(PlatformError::Overflow)?;
        Ok(())
    }
    pub fn decode(view: RecordView<'_>) -> Result<Self, PlatformError> {
        let b = check(view, NATIVE_TYPE, NATIVE_SIZE)?;
        if b.len() != NATIVE_SIZE || b[66..72].iter().any(|v| *v != 0) {
            return Err(PlatformError::Size);
        }
        let native = Self {
            instance_id: view.instance_id,
            critical: view.flags & 1 != 0,
            inventory: u32_at(b, 24),
            format_registry: u32_at(b, 28),
            format_id: u32_at(b, 32),
            revision: u32_at(b, 36),
            resource: u64_at(b, 40),
            offset: u64_at(b, 48),
            length: u64_at(b, 56),
            provenance: u16_at(b, 64),
        };
        native.validate_values()?;
        Ok(native)
    }
    pub fn validate_resource(&self, r: &ResourceDescription<'_>) -> Result<(), PlatformError> {
        self.validate_values()?;
        if r.resource_id != self.resource
            || (self.critical && !r.critical)
            || r.resource_kind != 1
            || r.locator_kind != 1
            || !matches!(r.address_space_id, 1..=3)
            || r.unit_id != 1
            || r.access_flags & 1 == 0
            || self.offset + self.length > r.locator_length
        {
            return Err(PlatformError::Resource);
        }
        Ok(())
    }
}

/// A typed, observational platform facility contract. The associated node and
/// resource carry the authority and lifetime; this record grants neither.
pub const FACILITY_CONTRACT_TYPE: u32 = 13;
const FACILITY_CONTRACT_SIZE: usize = 72;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum FacilityDetails {
    /// Frequency in Hz is optional. A zero width means unknown.
    Timer {
        frequency_hz: Option<u64>,
        width_bits: u16,
        properties: u32,
    },
    /// The ID namespace is registry-backed. No register protocol is implied.
    Interrupt {
        namespace_registry: u32,
        namespace_id: u32,
        properties: u32,
    },
    /// Address width and state describe device-visible addresses, never CPU pointers.
    Dma {
        address_bits: u16,
        translation: u16,
        coherency: u16,
        properties: u32,
    },
    /// Supported operation bits describe power/reset mechanisms, not permission to use them.
    PowerReset { operations: u32, state: u16 },
    /// Security hardware presence is not evidence of a security property.
    Security {
        mechanism_registry: u32,
        mechanism_id: u32,
    },
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct FacilityContract {
    pub instance_id: u32,
    pub critical: bool,
    pub node: u32,
    pub resource: Option<u64>,
    pub details: FacilityDetails,
}
impl FacilityContract {
    pub fn encode(self, out: &mut [u8]) -> Result<usize, PlatformError> {
        if self.node == 0 || self.resource == Some(0) {
            return Err(PlatformError::Value);
        }
        let (kind, a, b, c, flags) = match self.details {
            FacilityDetails::Timer {
                frequency_hz,
                width_bits,
                properties,
            } => {
                if frequency_hz == Some(0) || width_bits > 64 || properties & !0x0f != 0 {
                    return Err(PlatformError::Value);
                }
                (
                    1,
                    frequency_hz.unwrap_or(0),
                    width_bits.into(),
                    0,
                    properties,
                )
            }
            FacilityDetails::Interrupt {
                namespace_registry,
                namespace_id,
                properties,
            } => {
                if namespace_registry == 0 || namespace_id == 0 || properties & !0x07 != 0 {
                    return Err(PlatformError::Value);
                }
                (
                    2,
                    namespace_registry.into(),
                    namespace_id.into(),
                    0,
                    properties,
                )
            }
            FacilityDetails::Dma {
                address_bits,
                translation,
                coherency,
                properties,
            } => {
                if address_bits > 64 || translation > 3 || coherency > 3 || properties & !0x03 != 0
                {
                    return Err(PlatformError::Value);
                }
                (
                    3,
                    address_bits.into(),
                    translation.into(),
                    coherency.into(),
                    properties,
                )
            }
            FacilityDetails::PowerReset { operations, state } => {
                if operations & !0x0f != 0 || state > 5 {
                    return Err(PlatformError::Value);
                }
                (4, state.into(), 0, 0, operations)
            }
            FacilityDetails::Security {
                mechanism_registry,
                mechanism_id,
            } => {
                if mechanism_registry == 0 || mechanism_id == 0 {
                    return Err(PlatformError::Value);
                }
                (5, mechanism_registry.into(), mechanism_id.into(), 0, 0)
            }
        };
        header(
            out,
            FACILITY_CONTRACT_TYPE,
            self.instance_id,
            self.critical,
            FACILITY_CONTRACT_SIZE,
        )?;
        put32(out, 24, self.node);
        put16(out, 28, kind);
        put16(out, 30, 1);
        put64(out, 32, self.resource.unwrap_or(0));
        put32(out, 40, flags);
        put64(out, 48, a);
        put64(out, 56, b);
        put64(out, 64, c);
        Ok(FACILITY_CONTRACT_SIZE)
    }
    pub fn decode(view: RecordView<'_>) -> Result<Self, PlatformError> {
        let b = check(view, FACILITY_CONTRACT_TYPE, FACILITY_CONTRACT_SIZE)?;
        if b.len() != FACILITY_CONTRACT_SIZE || u16_at(b, 30) != 1 || u32_at(b, 44) != 0 {
            return Err(PlatformError::Size);
        }
        let a = u64_at(b, 48);
        let d = u64_at(b, 56);
        let c = u64_at(b, 64);
        let flags = u32_at(b, 40);
        let details = match u16_at(b, 28) {
            1 if d <= 64 && c == 0 && flags & !0x0f == 0 => FacilityDetails::Timer {
                frequency_hz: if a == 0 { None } else { Some(a) },
                width_bits: d as u16,
                properties: flags,
            },
            2 if a > 0
                && a <= u32::MAX.into()
                && d > 0
                && d <= u32::MAX.into()
                && c == 0
                && flags & !7 == 0 =>
            {
                FacilityDetails::Interrupt {
                    namespace_registry: a as u32,
                    namespace_id: d as u32,
                    properties: flags,
                }
            }
            3 if a <= 64 && d <= 3 && c <= 3 && flags & !3 == 0 => FacilityDetails::Dma {
                address_bits: a as u16,
                translation: d as u16,
                coherency: c as u16,
                properties: flags,
            },
            4 if a <= 5 && d == 0 && c == 0 && flags & !15 == 0 => FacilityDetails::PowerReset {
                operations: flags,
                state: a as u16,
            },
            5 if a > 0
                && a <= u32::MAX.into()
                && d > 0
                && d <= u32::MAX.into()
                && c == 0
                && flags == 0 =>
            {
                FacilityDetails::Security {
                    mechanism_registry: a as u32,
                    mechanism_id: d as u32,
                }
            }
            _ => return Err(PlatformError::Value),
        };
        let node = u32_at(b, 24);
        let resource = u64_at(b, 32);
        if node == 0 {
            return Err(PlatformError::Value);
        }
        Ok(Self {
            instance_id: view.instance_id,
            critical: view.flags & 1 != 0,
            node,
            resource: if resource == 0 { None } else { Some(resource) },
            details,
        })
    }
}

/// Validate all supported platform records after the common RDR graph has been
/// validated. Scratch arrays must each be at least the number of records.
pub fn validate(
    records: &[Option<RecordView<'_>>],
    resources: &[ResourceDescription<'_>],
    states: &mut [u8],
    nodes: &mut [usize],
    edges: &mut [usize],
) -> Result<(), PlatformError> {
    if states.len() < records.len() || nodes.len() < records.len() || edges.len() < records.len() {
        return Err(PlatformError::Size);
    }
    let find = |id: u32| {
        records
            .iter()
            .position(|r| r.is_some_and(|v| v.instance_id == id))
    };
    for view in records.iter().flatten() {
        match view.type_id {
            INVENTORY_TYPE => {
                Inventory::decode(*view)?;
            }
            NODE_TYPE => {
                let b = check(*view, NODE_TYPE, NODE_FIXED)?;
                let count = u32_at(b, 56) as usize;
                let end = NODE_FIXED
                    .checked_add(
                        count
                            .checked_mul(EDGE_SIZE)
                            .ok_or(PlatformError::Overflow)?,
                    )
                    .ok_or(PlatformError::Overflow)?;
                if count > 4096
                    || b.len() != end
                    || (count == 0 && u64_at(b, 64) != 0)
                    || (count != 0 && u64_at(b, 64) != NODE_FIXED as u64)
                    || b[30..32]
                        .iter()
                        .chain(&b[60..64])
                        .chain(&b[72..80])
                        .any(|x| *x != 0)
                {
                    return Err(PlatformError::Size);
                }
                if !(1..=2).contains(&u16_at(b, 28))
                    || u32_at(b, 32) == 0
                    || u32_at(b, 36) == 0
                    || u16_at(b, 40) > 4
                    || u16_at(b, 42) > 7
                    || u16_at(b, 44) > 7
                    || u16_at(b, 46) > 8
                    || u16_at(b, 48) > 4
                    || u16_at(b, 50) > 8
                    || u16_at(b, 52) > 2
                    || u16_at(b, 54) > 7
                {
                    return Err(PlatformError::Value);
                }
                let inv = find(u32_at(b, 24))
                    .and_then(|i| records[i])
                    .ok_or(PlatformError::Reference)?;
                if inv.type_id != INVENTORY_TYPE || (view.flags & 1 != 0 && inv.flags & 1 == 0) {
                    return Err(PlatformError::Reference);
                }
                for i in 0..count {
                    let p = NODE_FIXED + i * EDGE_SIZE;
                    let target = u64_at(b, p);
                    let kind = u16_at(b, p + 8);
                    let flags = u16_at(b, p + 10);
                    if target == 0
                        || !(1..=10).contains(&kind)
                        || flags & !1 != 0
                        || b[p + 12..p + 24].iter().any(|x| *x != 0)
                    {
                        return Err(PlatformError::Value);
                    }
                    for j in 0..i {
                        let q = NODE_FIXED + j * EDGE_SIZE;
                        if u64_at(b, q) == target && u16_at(b, q + 8) == kind {
                            return Err(PlatformError::Value);
                        }
                    }
                    if kind == 5 {
                        let resource = resources
                            .iter()
                            .find(|r| r.resource_id == target)
                            .ok_or(PlatformError::Reference)?;
                        if flags & 1 != 0 && !resource.critical {
                            return Err(PlatformError::Reference);
                        }
                    } else {
                        let id = u32::try_from(target).map_err(|_| PlatformError::Reference)?;
                        let to = find(id)
                            .and_then(|i| records[i])
                            .ok_or(PlatformError::Reference)?;
                        if to.type_id != NODE_TYPE
                            || (flags & 1 != 0 && to.flags & 1 == 0)
                            || (id == view.instance_id && kind == 4)
                        {
                            return Err(PlatformError::Reference);
                        }
                    }
                }
            }
            FACILITY_CONTRACT_TYPE => {
                let contract = FacilityContract::decode(*view)?;
                // The class-specific register and mechanism namespaces remain
                // unregistered. Critical contracts require an implemented binding.
                if contract.critical {
                    return Err(PlatformError::UnsupportedRegistry);
                }
                let node = find(contract.node)
                    .and_then(|i| records[i])
                    .ok_or(PlatformError::Reference)?;
                if node.type_id != NODE_TYPE
                    || node.record.len() < NODE_FIXED
                    || u16_at(node.record, 28) != 2
                {
                    return Err(PlatformError::Reference);
                }
                if let Some(resource_id) = contract.resource {
                    let resource = resources
                        .iter()
                        .find(|r| r.resource_id == resource_id)
                        .ok_or(PlatformError::Reference)?;
                    let count = u32_at(node.record, 56) as usize;
                    let end = NODE_FIXED
                        .checked_add(
                            count
                                .checked_mul(EDGE_SIZE)
                                .ok_or(PlatformError::Overflow)?,
                        )
                        .ok_or(PlatformError::Overflow)?;
                    if end != node.record.len()
                        || !resource.critical
                        || !(0..count).any(|i| {
                            let p = NODE_FIXED + i * EDGE_SIZE;
                            u64_at(node.record, p) == resource_id
                                && u16_at(node.record, p + 8) == 5
                                && u16_at(node.record, p + 10) & 1 != 0
                        })
                    {
                        return Err(PlatformError::Reference);
                    }
                }
            }
            IDENTIFIER_TYPE => {
                let id = Identifier::decode(*view)?;
                // No identifier namespace is registered yet. A non-critical
                // identifier remains opaque; critical semantics must be known.
                if id.critical {
                    return Err(PlatformError::UnsupportedRegistry);
                }
                let target = find(id.node)
                    .and_then(|i| records[i])
                    .ok_or(PlatformError::Reference)?;
                if target.type_id != NODE_TYPE || (id.critical && target.flags & 1 == 0) {
                    return Err(PlatformError::Reference);
                }
            }
            NATIVE_TYPE => {
                let native = NativeDescription::decode(*view)?;
                // Parsing the envelope does not establish format semantics.
                if native.critical {
                    return Err(PlatformError::UnsupportedRegistry);
                }
                let inventory = find(native.inventory)
                    .and_then(|i| records[i])
                    .ok_or(PlatformError::Reference)?;
                if inventory.type_id != INVENTORY_TYPE
                    || (native.critical && inventory.flags & 1 == 0)
                {
                    return Err(PlatformError::Reference);
                }
                let resource = resources
                    .iter()
                    .find(|r| r.resource_id == native.resource)
                    .ok_or(PlatformError::Reference)?;
                native.validate_resource(resource)?;
            }
            FRAMEBUFFER_TYPE => {
                let fb = Framebuffer::decode(*view)?;
                let facility = find(fb.facility)
                    .and_then(|i| records[i])
                    .ok_or(PlatformError::Reference)?;
                if facility.type_id != NODE_TYPE
                    || facility.record.len() < NODE_FIXED
                    || u16_at(facility.record, 28) != 2
                    || (view.flags & 1 != 0 && facility.flags & 1 == 0)
                {
                    return Err(PlatformError::Reference);
                }
                let count = u32_at(facility.record, 56) as usize;
                let size = NODE_FIXED
                    .checked_add(
                        count
                            .checked_mul(EDGE_SIZE)
                            .ok_or(PlatformError::Overflow)?,
                    )
                    .ok_or(PlatformError::Overflow)?;
                if size != facility.record.len()
                    || !(0..count).any(|i| {
                        let p = NODE_FIXED + i * EDGE_SIZE;
                        u64_at(facility.record, p) == fb.resource
                            && u16_at(facility.record, p + 8) == 5
                            && u16_at(facility.record, p + 10) & 1 != 0
                    })
                {
                    return Err(PlatformError::Reference);
                }
                let resource = resources
                    .iter()
                    .find(|r| r.resource_id == fb.resource)
                    .ok_or(PlatformError::Reference)?;
                fb.validate_resource(resource)?;
            }
            _ => {}
        }
    }
    states[..records.len()].fill(0);
    for start in 0..records.len() {
        if records[start].is_none_or(|r| r.type_id != NODE_TYPE) || states[start] != 0 {
            continue;
        }
        let mut depth = 1;
        nodes[0] = start;
        edges[0] = 0;
        states[start] = 1;
        while depth > 0 {
            let index = nodes[depth - 1];
            let b = records[index].unwrap().record;
            let count = u32_at(b, 56) as usize;
            if edges[depth - 1] == count {
                states[index] = 2;
                depth -= 1;
                continue;
            }
            let p = NODE_FIXED + edges[depth - 1] * EDGE_SIZE;
            edges[depth - 1] += 1;
            if u16_at(b, p + 8) != 4 {
                continue;
            }
            let next = find(u32::try_from(u64_at(b, p)).map_err(|_| PlatformError::Reference)?)
                .ok_or(PlatformError::Reference)?;
            if states[next] == 1 {
                return Err(PlatformError::Cycle);
            }
            if states[next] == 0 {
                states[next] = 1;
                nodes[depth] = next;
                edges[depth] = 0;
                depth += 1;
            }
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::super::record::parse_record_stream;
    use super::*;

    fn fb() -> Framebuffer {
        Framebuffer {
            instance_id: 12,
            critical: true,
            facility: 11,
            resource: 42,
            offset: 0,
            width: 640,
            height: 480,
            stride: 2560,
            red: 0x00ff0000,
            green: 0x0000ff00,
            blue: 0x000000ff,
            reserved: 0xff000000,
        }
    }

    #[test]
    fn typed_facility_round_trip_and_reserved_values() {
        let variants = [
            FacilityDetails::Timer {
                frequency_hz: Some(10_000_000),
                width_bits: 64,
                properties: 3,
            },
            FacilityDetails::Interrupt {
                namespace_registry: 1,
                namespace_id: 7,
                properties: 1,
            },
            FacilityDetails::Dma {
                address_bits: 48,
                translation: 1,
                coherency: 2,
                properties: 1,
            },
            FacilityDetails::PowerReset {
                operations: 3,
                state: 2,
            },
            FacilityDetails::Security {
                mechanism_registry: 1,
                mechanism_id: 4,
            },
        ];
        for details in variants {
            let contract = FacilityContract {
                instance_id: 3,
                critical: false,
                node: 2,
                resource: Some(42),
                details,
            };
            let mut bytes = [0; FACILITY_CONTRACT_SIZE];
            contract.encode(&mut bytes).unwrap();
            let mut views = [None; 1];
            parse_record_stream(&bytes, 1, &mut views).unwrap();
            assert_eq!(FacilityContract::decode(views[0].unwrap()), Ok(contract));
            bytes[44] = 1;
            let mut views = [None; 1];
            parse_record_stream(&bytes, 1, &mut views).unwrap();
            assert_eq!(
                FacilityContract::decode(views[0].unwrap()),
                Err(PlatformError::Size)
            );
        }
        let contract = FacilityContract {
            instance_id: 3,
            critical: false,
            node: 2,
            resource: None,
            details: FacilityDetails::Timer {
                frequency_hz: Some(0),
                width_bits: 64,
                properties: 0,
            },
        };
        assert_eq!(
            contract.encode(&mut [0; FACILITY_CONTRACT_SIZE]),
            Err(PlatformError::Value)
        );
    }

    #[test]
    fn native_and_identifier_round_trip_and_bounds() {
        let identifier = Identifier {
            instance_id: 14,
            critical: false,
            node: 11,
            registry: 1,
            namespace: 2,
            value: b"PNP0001",
        };
        let mut bytes = [0; 64];
        let length = identifier.encode(&mut bytes).unwrap();
        let mut views = [None; 1];
        parse_record_stream(&bytes[..length], 1, &mut views).unwrap();
        assert_eq!(Identifier::decode(views[0].unwrap()), Ok(identifier));
        let native = NativeDescription {
            instance_id: 15,
            critical: true,
            inventory: 1,
            format_registry: 1,
            format_id: 2,
            revision: 1,
            resource: 42,
            offset: 8,
            length: 32,
            provenance: 1,
        };
        let mut bytes = [0; NATIVE_SIZE];
        native.encode(&mut bytes).unwrap();
        let mut views = [None; 1];
        parse_record_stream(&bytes, 1, &mut views).unwrap();
        assert_eq!(NativeDescription::decode(views[0].unwrap()), Ok(native));
        let mut invalid = native;
        invalid.offset = u64::MAX;
        assert_eq!(invalid.encode(&mut bytes), Err(PlatformError::Overflow));
        let mut attr = [0; 16];
        super::super::rdr::encode_x86_cache_policy_attribute(0, &mut attr).unwrap();
        let mut resource = ResourceDescription {
            instance_id: 4,
            critical: true,
            resource_id: 42,
            resource_kind: 1,
            locator_kind: 1,
            address_space_id: 1,
            unit_id: 1,
            locator_base: 0x1000,
            locator_length: 40,
            classification: 3,
            ownership_state: 2,
            access_flags: 9,
            sharing_policy: 0,
            lifetime_class: 2,
            release_event: 0,
            owner_kind: 5,
            owner_id: 0,
            consumer_scope_id: 0,
            resource_flags: 1,
            alignment: 4096,
            granularity: 1,
            attributes: &attr,
            relationships: &[],
        };
        assert_eq!(native.validate_resource(&resource), Ok(()));
        resource.locator_length = 39;
        assert_eq!(
            native.validate_resource(&resource),
            Err(PlatformError::Resource)
        );
        resource.locator_length = 40;
        resource.critical = false;
        assert_eq!(
            native.validate_resource(&resource),
            Err(PlatformError::Resource)
        );
    }

    #[test]
    fn framebuffer_round_trip_and_bounds() {
        let mut wire = [0u8; FRAMEBUFFER_SIZE];
        let f = fb();
        f.encode(&mut wire).unwrap();
        let mut views = [None; 1];
        parse_record_stream(&wire, 1, &mut views).unwrap();
        assert_eq!(Framebuffer::decode(views[0].unwrap()), Ok(f));
        assert_eq!(f.geometry(), Ok(640 * 480 * 4));
        let mut invalid = f;
        invalid.stride = 4;
        assert_eq!(invalid.geometry(), Err(PlatformError::Value));
        let mut invalid = f;
        invalid.green = invalid.red;
        assert_eq!(invalid.geometry(), Err(PlatformError::Value));
        let mut invalid = f;
        invalid.offset = u64::MAX - 3;
        assert_eq!(invalid.geometry(), Err(PlatformError::Overflow));
    }

    #[test]
    fn framebuffer_requires_backing_extent_rights_and_cache_policy() {
        let mut attr = [0; 16];
        super::super::rdr::encode_x86_cache_policy_attribute(0, &mut attr).unwrap();
        let mut resource = ResourceDescription {
            instance_id: 4,
            critical: true,
            resource_id: 42,
            resource_kind: 1,
            locator_kind: 1,
            address_space_id: 1,
            unit_id: 1,
            locator_base: 0x80000000,
            locator_length: 640 * 480 * 4,
            classification: 6,
            ownership_state: 2,
            access_flags: 0xb,
            sharing_policy: 0,
            lifetime_class: 2,
            release_event: 0,
            owner_kind: 5,
            owner_id: 0,
            consumer_scope_id: 0,
            resource_flags: 1,
            alignment: 4096,
            granularity: 4096,
            attributes: &attr,
            relationships: &[],
        };
        assert_eq!(fb().validate_resource(&resource), Ok(()));
        resource.locator_length -= 1;
        assert_eq!(
            fb().validate_resource(&resource),
            Err(PlatformError::Resource)
        );
        resource.locator_length += 1;
        resource.access_flags &= !2;
        assert_eq!(
            fb().validate_resource(&resource),
            Err(PlatformError::Resource)
        );
        resource.access_flags |= 2;
        resource.attributes = &[];
        assert_eq!(
            fb().validate_resource(&resource),
            Err(PlatformError::Resource)
        );
    }

    #[test]
    fn rejects_dependency_cycle_and_dangling_reference() {
        let mut inv = [0; INVENTORY_SIZE];
        Inventory {
            instance_id: 1,
            critical: true,
            scope_registry: 1,
            scope_id: 1,
            completeness: 2,
            provenance: 1,
        }
        .encode(&mut inv)
        .unwrap();
        let edge_a = [Edge {
            target: 3,
            kind: 4,
            critical: true,
        }];
        let edge_b = [Edge {
            target: 2,
            kind: 4,
            critical: true,
        }];
        let node = |id, edges| Node {
            instance_id: id,
            critical: true,
            inventory: 1,
            kind: 1,
            class_registry: 1,
            class_id: 1,
            presence: 1,
            discovery: 1,
            configuration: 0,
            operational: 0,
            availability: 0,
            authority: 0,
            evidence: 0,
            provenance: 1,
            edges,
        };
        let mut a = [0; NODE_FIXED + EDGE_SIZE];
        let mut b = [0; NODE_FIXED + EDGE_SIZE];
        node(2, &edge_a).encode(&mut a).unwrap();
        node(3, &edge_b).encode(&mut b).unwrap();
        let mut bytes = [0; INVENTORY_SIZE + 2 * (NODE_FIXED + EDGE_SIZE)];
        bytes[..INVENTORY_SIZE].copy_from_slice(&inv);
        bytes[INVENTORY_SIZE..INVENTORY_SIZE + a.len()].copy_from_slice(&a);
        bytes[INVENTORY_SIZE + a.len()..].copy_from_slice(&b);
        let mut views = [None; 3];
        parse_record_stream(&bytes, 3, &mut views).unwrap();
        assert_eq!(
            validate(&views, &[], &mut [0; 3], &mut [0; 3], &mut [0; 3]),
            Err(PlatformError::Cycle)
        );
        let mut changed = bytes;
        changed[INVENTORY_SIZE + NODE_FIXED..INVENTORY_SIZE + NODE_FIXED + 8]
            .copy_from_slice(&99u64.to_le_bytes());
        let mut views = [None; 3];
        parse_record_stream(&changed, 3, &mut views).unwrap();
        assert_eq!(
            validate(&views, &[], &mut [0; 3], &mut [0; 3], &mut [0; 3]),
            Err(PlatformError::Reference)
        );
    }
}
