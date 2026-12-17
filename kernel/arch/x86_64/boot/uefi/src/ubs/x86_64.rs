//! Exact x86_64 EPD architecture-state wire block (128 bytes).
//!
//! The fields are byte arrays rather than native integers so the type has
//! byte alignment and does not imply host-endian interpretation. Producers
//! and consumers must encode/decode multi-byte fields explicitly as LE.

use core::mem::{offset_of, size_of};

pub const ARCHITECTURE_ID_X86_64: u16 = 1;
pub const ARCHITECTURE_BINDING_REVISION: u16 = 1;
pub const ENTRY_PROFILE_X86_64_LONG_MODE_CPL0_BARE_METAL: u32 = 0x0001_0001;
pub const ENTRY_PROFILE_X86_64_LONG_MODE_CPL0_GUEST: u32 = 0x0001_0002;
pub const ARCHITECTURE_STATE_KIND_X86_64: u16 = 1;
pub const ARCHITECTURE_STATE_SIZE: u16 = 128;
pub const EPD_ARCHITECTURE_STATE_RECORD_OFFSET: usize = 160;
pub const EPD_MINIMUM_RECORD_SIZE: usize = 288;

pub const PAGING_MODE_FOUR_LEVEL: u16 = 1;
pub const PAGING_MODE_FIVE_LEVEL: u16 = 2;
pub const STATE_UNSUPPORTED_OR_DISABLED: u16 = 1;
pub const STATE_ENABLED: u16 = 2;
pub const MTRR_STATE_NOT_APPLICABLE: u16 = 3;
pub const NMI_ROUTING_ARCHITECTURAL_LOCAL: u16 = 1;
pub const NMI_ROUTING_PLATFORM_DEFINED: u16 = 2;

/// Wire representation of EPD record bytes [160, 288).
///
/// Every member is an opaque little-endian byte sequence. Do not transmute
/// this structure to or from a native register snapshot.
#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct X86_64ArchitectureStateWire {
    pub cr0_le: [u8; 8],
    pub cr3_le: [u8; 8],
    pub cr4_le: [u8; 8],
    pub efer_le: [u8; 8],
    pub rflags_le: [u8; 8],
    pub gdtr_base_le: [u8; 8],
    pub idtr_base_le: [u8; 8],
    pub gdtr_limit_le: [u8; 2],
    pub idtr_limit_le: [u8; 2],
    pub cs_selector_le: [u8; 2],
    pub ss_selector_le: [u8; 2],
    pub ds_selector_le: [u8; 2],
    pub es_selector_le: [u8; 2],
    pub fs_selector_le: [u8; 2],
    pub gs_selector_le: [u8; 2],
    pub tr_selector_le: [u8; 2],
    pub paging_mode_le: [u8; 2],
    pub physical_address_bits: u8,
    pub linear_address_bits: u8,
    pub nx_state_le: [u8; 2],
    pub smep_state_le: [u8; 2],
    pub smap_state_le: [u8; 2],
    pub pcid_state_le: [u8; 2],
    pub mtrr_state_le: [u8; 2],
    pub nmi_routing_state_le: [u8; 2],
    pub pat_msr_le: [u8; 8],
    pub reserved: [u8; 30],
}

const _: [(); 128] = [(); size_of::<X86_64ArchitectureStateWire>()];
const _: [(); 1] = [(); core::mem::align_of::<X86_64ArchitectureStateWire>()];
macro_rules! assert_wire_offset {
    ($field:ident, $offset:expr) => {
        const _: [(); $offset] = [(); offset_of!(X86_64ArchitectureStateWire, $field)];
    };
}
assert_wire_offset!(cr0_le, 0);
assert_wire_offset!(cr3_le, 8);
assert_wire_offset!(cr4_le, 16);
assert_wire_offset!(efer_le, 24);
assert_wire_offset!(rflags_le, 32);
assert_wire_offset!(gdtr_base_le, 40);
assert_wire_offset!(idtr_base_le, 48);
assert_wire_offset!(gdtr_limit_le, 56);
assert_wire_offset!(idtr_limit_le, 58);
assert_wire_offset!(cs_selector_le, 60);
assert_wire_offset!(ss_selector_le, 62);
assert_wire_offset!(ds_selector_le, 64);
assert_wire_offset!(es_selector_le, 66);
assert_wire_offset!(fs_selector_le, 68);
assert_wire_offset!(gs_selector_le, 70);
assert_wire_offset!(tr_selector_le, 72);
assert_wire_offset!(paging_mode_le, 74);
assert_wire_offset!(physical_address_bits, 76);
assert_wire_offset!(linear_address_bits, 77);
assert_wire_offset!(nx_state_le, 78);
assert_wire_offset!(smep_state_le, 80);
assert_wire_offset!(smap_state_le, 82);
assert_wire_offset!(pcid_state_le, 84);
assert_wire_offset!(mtrr_state_le, 86);
assert_wire_offset!(nmi_routing_state_le, 88);
assert_wire_offset!(pat_msr_le, 90);
assert_wire_offset!(reserved, 98);

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum WireEncodeError {
    InvalidEntryState,
    InvalidPhysicalAddressWidth,
    InvalidMtrrState,
    InvalidNmiRoutingState,
}

/// Profile metadata that cannot safely be inferred from a register snapshot.
/// The producer must supply values backed by its platform contract.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct ArchitectureStateMetadata {
    pub physical_address_bits: u8,
    pub mtrr_state: u16,
    pub nmi_routing_state: u16,
}

/// Encodes the exact architecture-specific EPD block for the initial
/// four-level profile. This is intentionally strict: MTRR and NMI semantics
/// are supplied by the caller rather than guessed from unrelated CPU bits.
/// The snapshot must be captured at the actual transfer boundary to be used
/// in a real EPD record.
pub fn encode_architecture_state(
    state: &crate::machine_state::MachineStateSnapshot,
    metadata: ArchitectureStateMetadata,
) -> Result<X86_64ArchitectureStateWire, WireEncodeError> {
    if state.validate_four_level_entry_baseline().is_err()
        || state.five_level_paging()
        || !state.paging_enabled()
        || !state.long_mode_active()
    {
        return Err(WireEncodeError::InvalidEntryState);
    }
    if !(32..=52).contains(&metadata.physical_address_bits) {
        return Err(WireEncodeError::InvalidPhysicalAddressWidth);
    }
    if !matches!(
        metadata.mtrr_state,
        STATE_UNSUPPORTED_OR_DISABLED | STATE_ENABLED | MTRR_STATE_NOT_APPLICABLE
    ) {
        return Err(WireEncodeError::InvalidMtrrState);
    }
    if !matches!(
        metadata.nmi_routing_state,
        NMI_ROUTING_ARCHITECTURAL_LOCAL | NMI_ROUTING_PLATFORM_DEFINED
    ) {
        return Err(WireEncodeError::InvalidNmiRoutingState);
    }
    let put16 = |v: u16| v.to_le_bytes();
    let put64 = |v: u64| v.to_le_bytes();
    Ok(X86_64ArchitectureStateWire {
        cr0_le: put64(state.cr0),
        cr3_le: put64(state.cr3),
        cr4_le: put64(state.cr4),
        efer_le: put64(state.efer),
        rflags_le: put64(state.rflags),
        gdtr_base_le: put64(state.gdtr.base),
        idtr_base_le: put64(state.idtr.base),
        gdtr_limit_le: put16(state.gdtr.limit),
        idtr_limit_le: put16(state.idtr.limit),
        cs_selector_le: put16(state.cs),
        ss_selector_le: put16(state.ss),
        ds_selector_le: put16(state.ds),
        es_selector_le: put16(state.es),
        fs_selector_le: put16(state.fs),
        gs_selector_le: put16(state.gs),
        tr_selector_le: put16(state.tr),
        paging_mode_le: put16(PAGING_MODE_FOUR_LEVEL),
        physical_address_bits: metadata.physical_address_bits,
        linear_address_bits: 48,
        nx_state_le: put16(if state.nx_enabled() {
            STATE_ENABLED
        } else {
            STATE_UNSUPPORTED_OR_DISABLED
        }),
        smep_state_le: put16(if state.cr4 & (1 << 20) != 0 {
            STATE_ENABLED
        } else {
            STATE_UNSUPPORTED_OR_DISABLED
        }),
        smap_state_le: put16(if state.cr4 & (1 << 21) != 0 {
            STATE_ENABLED
        } else {
            STATE_UNSUPPORTED_OR_DISABLED
        }),
        pcid_state_le: put16(if state.cr4 & (1 << 17) != 0 {
            STATE_ENABLED
        } else {
            STATE_UNSUPPORTED_OR_DISABLED
        }),
        mtrr_state_le: put16(metadata.mtrr_state),
        nmi_routing_state_le: put16(metadata.nmi_routing_state),
        pat_msr_le: put64(state.pat),
        reserved: [0; 30],
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::machine_state::{DescriptorTableRegister, MachineStateSnapshot};

    #[test]
    fn x86_64_architecture_state_wire_is_exactly_128_bytes() {
        assert_eq!(size_of::<X86_64ArchitectureStateWire>(), 128);
        assert_eq!(offset_of!(X86_64ArchitectureStateWire, pat_msr_le), 90);
        assert_eq!(offset_of!(X86_64ArchitectureStateWire, reserved), 98);
    }

    #[test]
    fn encoder_emits_exact_little_endian_fields_and_zero_reserved_bytes() {
        let state = MachineStateSnapshot {
            cr0: (1 << 0) | (1 << 1) | (1 << 4) | (1 << 5) | (1 << 16) | (1 << 31),
            cr2: 0,
            cr3: 0x1234_5000,
            cr4: (1 << 5) | (1 << 6),
            efer: (1 << 8) | (1 << 10) | (1 << 11),
            rflags: 2,
            gdtr: DescriptorTableRegister {
                limit: 0x37,
                base: 0xFFFF_8000_0000_1000,
            },
            idtr: DescriptorTableRegister {
                limit: 0xFFF,
                base: 0xFFFF_8000_0000_2000,
            },
            cs: 8,
            ss: 16,
            ds: 0,
            es: 0,
            fs: 0,
            gs: 0,
            tr: 24,
            ldtr: 0,
            pat: 0x0007_0406_0007_0406,
            fs_base: 0,
            gs_base: 0,
            kernel_gs_base: 0,
            dr0: 0,
            dr1: 0,
            dr2: 0,
            dr3: 0,
            dr6: 0,
            dr7: 0,
        };
        let wire = encode_architecture_state(
            &state,
            ArchitectureStateMetadata {
                physical_address_bits: 48,
                mtrr_state: STATE_ENABLED,
                nmi_routing_state: NMI_ROUTING_ARCHITECTURAL_LOCAL,
            },
        )
        .unwrap();
        assert_eq!(wire.cr3_le, 0x1234_5000u64.to_le_bytes());
        assert_eq!(wire.paging_mode_le, PAGING_MODE_FOUR_LEVEL.to_le_bytes());
        assert_eq!(wire.linear_address_bits, 48);
        assert_eq!(wire.nx_state_le, STATE_ENABLED.to_le_bytes());
        assert_eq!(wire.reserved, [0; 30]);
    }

    #[test]
    fn encoder_rejects_unverified_profile_state() {
        let state = MachineStateSnapshot {
            cr0: 0,
            cr2: 0,
            cr3: 0,
            cr4: 0,
            efer: 0,
            rflags: 0,
            gdtr: DescriptorTableRegister { limit: 0, base: 0 },
            idtr: DescriptorTableRegister { limit: 0, base: 0 },
            cs: 0,
            ss: 0,
            ds: 0,
            es: 0,
            fs: 0,
            gs: 0,
            tr: 0,
            ldtr: 0,
            pat: 0,
            fs_base: 0,
            gs_base: 0,
            kernel_gs_base: 0,
            dr0: 0,
            dr1: 0,
            dr2: 0,
            dr3: 0,
            dr6: 0,
            dr7: 0,
        };
        assert_eq!(
            encode_architecture_state(
                &state,
                ArchitectureStateMetadata {
                    physical_address_bits: 48,
                    mtrr_state: STATE_ENABLED,
                    nmi_routing_state: NMI_ROUTING_ARCHITECTURAL_LOCAL,
                }
            ),
            Err(WireEncodeError::InvalidEntryState)
        );
    }

    #[test]
    fn profile_identifiers_match_the_abi_supplement() {
        assert_eq!(ENTRY_PROFILE_X86_64_LONG_MODE_CPL0_BARE_METAL, 0x0001_0001);
        assert_eq!(ENTRY_PROFILE_X86_64_LONG_MODE_CPL0_GUEST, 0x0001_0002);
    }
}
