//! Optional MyOS memory observation record. Not an ownership grant.
//! The exact UEFI map and loader reservation ledger are represented by
//! sorted, disjoint fragments. The standard RDRs remain authoritative for
//! allocator ownership. Unknown UEFI memory types retain their raw value.
use crate::memory_inventory::MemoryInventory;
use crate::memory_map::{MemoryRegionKind, ReservationKind};
use super::record::RecordHeader;

pub const TYPE: u32 = 0x8000_4d4d;
pub const HEADER: usize = 40;
pub const ENTRY: usize = 40;
pub const MAX_ENTRIES: usize = crate::memory_inventory::MAX_MEMORY_INVENTORY_ENTRIES;
pub const ALLOCATOR_CANDIDATE: u16 = 1;
pub const LOADER_RESERVED: u16 = 2;

fn kind(k: MemoryRegionKind) -> u32 {
    match k {
        MemoryRegionKind::Reserved => 0,
        MemoryRegionKind::LoaderCode => 1,
        MemoryRegionKind::LoaderData => 2,
        MemoryRegionKind::BootServicesCode => 3,
        MemoryRegionKind::BootServicesData => 4,
        MemoryRegionKind::RuntimeServicesCode => 5,
        MemoryRegionKind::RuntimeServicesData => 6,
        MemoryRegionKind::Conventional => 7,
        MemoryRegionKind::Unusable => 8,
        MemoryRegionKind::AcpiReclaim => 9,
        MemoryRegionKind::AcpiNvs => 10,
        MemoryRegionKind::Mmio => 11,
        MemoryRegionKind::MmioPortSpace => 12,
        MemoryRegionKind::PalCode => 13,
        MemoryRegionKind::Persistent => 14,
        MemoryRegionKind::Unaccepted => 15,
        MemoryRegionKind::Unknown(raw) => raw,
    }
}
fn reservation(r: Option<ReservationKind>) -> u16 {
    match r {
        None => 0,
        Some(ReservationKind::LoaderImage) => 1,
        Some(ReservationKind::ActiveStack) => 2,
        Some(ReservationKind::KernelEntryStack) => 3,
        Some(ReservationKind::KernelImage) => 4,
        Some(ReservationKind::KernelFileBuffer) => 5,
        Some(ReservationKind::HandoffRecords) => 6,
        Some(ReservationKind::DescriptorTables) => 7,
        Some(ReservationKind::ExceptionHandlers) => 8,
        Some(ReservationKind::ExceptionStack) => 9,
        Some(ReservationKind::PageTables) => 10,
        Some(ReservationKind::MemoryMapBuffer) => 11,
        Some(ReservationKind::Other) => 12,
    }
}
fn u16_at(b: &[u8], o: usize) -> u16 { u16::from_le_bytes(b[o..o+2].try_into().unwrap()) }
fn u32_at(b: &[u8], o: usize) -> u32 { u32::from_le_bytes(b[o..o+4].try_into().unwrap()) }
fn u64_at(b: &[u8], o: usize) -> u64 { u64::from_le_bytes(b[o..o+8].try_into().unwrap()) }

pub fn encode(inventory: &MemoryInventory, out: &mut [u8]) -> Option<usize> {
    let count = inventory.len();
    if count == 0 || count > MAX_ENTRIES { return None; }
    let size = HEADER.checked_add(count.checked_mul(ENTRY)?)?;
    let b = out.get_mut(..size)?;
    b.fill(0);
    b[..24].copy_from_slice(&RecordHeader {
        type_id: TYPE, schema_major: 1, schema_minor: 0, flags: 0,
        record_size: size as u32, instance_id: 0x4d4d_0001,
    }.encode().ok()?);
    b[24..28].copy_from_slice(&(count as u32).to_le_bytes());
    b[28..30].copy_from_slice(&(ENTRY as u16).to_le_bytes());
    // [30,40) reserved. Coverage means reported descriptors only, not all PA.
    for i in 0..count {
        let e = inventory.entry(i)?;
        let p = &mut b[HEADER+i*ENTRY..HEADER+(i+1)*ENTRY];
        p[0..8].copy_from_slice(&e.region.physical_start.to_le_bytes());
        p[8..16].copy_from_slice(&e.region.length.to_le_bytes());
        p[16..24].copy_from_slice(&e.region.attributes.to_le_bytes());
        p[24..28].copy_from_slice(&kind(e.region.kind).to_le_bytes());
        p[28..30].copy_from_slice(&e.classification.to_le_bytes());
        p[30..32].copy_from_slice(&reservation(e.reservation_kind).to_le_bytes());
        let flags = (if e.allocator_candidate { ALLOCATOR_CANDIDATE } else { 0 }) |
                    (if e.reserved_by_loader { LOADER_RESERVED } else { 0 });
        p[32..34].copy_from_slice(&flags.to_le_bytes());
    }
    validate(b).then_some(size)
}

pub fn validate(b: &[u8]) -> bool {
    if b.len() < HEADER || u32_at(b,0) != TYPE || u32_at(b,4) != 1 ||
       u16_at(b,8) != 24 || u16_at(b,10) != 0 || u32_at(b,12) as usize != b.len() ||
       u32_at(b,16) != 0x4d4d_0001 || u32_at(b,20) != 0 ||
       u16_at(b,28) as usize != ENTRY || b[30..40].iter().any(|v| *v != 0) { return false; }
    let count = u32_at(b,24) as usize;
    if count == 0 || count > MAX_ENTRIES || b.len() != HEADER+count*ENTRY { return false; }
    let mut end = 0;
    for p in b[HEADER..].chunks_exact(ENTRY) {
        let base=u64_at(p,0); let size=u64_at(p,8); let ty=u32_at(p,24);
        let class=u16_at(p,28); let reservation=u16_at(p,30); let flags=u16_at(p,32);
        let Some(next)=base.checked_add(size) else {return false};
        let expected_class=if reservation!=0 {3} else {match ty {
            7=>1, 1|2=>3, 3..=6=>4, 9|10=>2, 14=>5, 11=>6, 8=>7,
            0|12|13|15=>8, _=>0,
        }};
        let expected_flags=if reservation!=0 {LOADER_RESERVED} else if ty==7 {ALLOCATOR_CANDIDATE} else {0};
        if size==0 || (base|size)&4095!=0 || base<end || reservation>12 ||
           class!=expected_class || flags!=expected_flags || p[34..40].iter().any(|v|*v!=0) {return false;}
        end=next;
    }
    true
}

#[cfg(test)]
mod tests {
    use super::*;
    fn sample() -> [u8; HEADER+2*ENTRY] {
        let mut b=[0u8;HEADER+2*ENTRY];
        let size=b.len() as u32;
        b[..24].copy_from_slice(&RecordHeader{type_id:TYPE,schema_major:1,schema_minor:0,
            flags:0,record_size:size,instance_id:0x4d4d_0001}.encode().unwrap());
        b[24..28].copy_from_slice(&2u32.to_le_bytes());
        b[28..30].copy_from_slice(&(ENTRY as u16).to_le_bytes());
        for i in 0..2 {
            let p=&mut b[HEADER+i*ENTRY..HEADER+(i+1)*ENTRY];
            p[..8].copy_from_slice(&((i as u64+1)*4096).to_le_bytes());
            p[8..16].copy_from_slice(&4096u64.to_le_bytes());
            p[24..28].copy_from_slice(&(if i==0 {7u32}else{10}).to_le_bytes());
            p[28..30].copy_from_slice(&(if i==0 {1u16}else{2}).to_le_bytes());
            p[32..34].copy_from_slice(&(if i==0 {1u16}else{0}).to_le_bytes());
        }
        b
    }
    #[test]
    fn rejects_overlap_wrong_class_and_allocator_grants() {
        let b=sample();
        assert!(validate(&b));
        let mut bad=b;
        bad[HEADER+ENTRY..HEADER+ENTRY+8].copy_from_slice(&4096u64.to_le_bytes());
        assert!(!validate(&bad));
        let mut bad=b;
        bad[HEADER+ENTRY+32]=1;
        assert!(!validate(&bad));
        let mut bad=b;
        bad[HEADER+ENTRY+28]=1;
        assert!(!validate(&bad));
        assert!(!validate(&b[..b.len()-1]));
    }
}
