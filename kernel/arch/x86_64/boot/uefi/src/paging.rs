//! Conservative x86_64 four-level page-table builder.
//!
//! The caller must provide a physically contiguous, page-aligned arena whose
//! identity mapping and lifetime are guaranteed by the active UEFI tables.
//! Only 4 KiB leaves are emitted; huge pages and LA57 are not modeled.
//! The builder never changes CR3.

use core::convert::TryFrom;

pub const PAGE_SIZE: u64 = 4096;
pub const ENTRIES_PER_TABLE: usize = 512;

/// Returns the active 48-bit paging prerequisite used by this builder:
/// long-mode paging must be enabled and CR4.LA57 must be clear.
pub fn four_level_paging_is_active() -> bool {
    let cr0: u64;
    let cr4: u64;
    // SAFETY: reading CR0/CR4 is permitted in the ring-0 UEFI environment.
    unsafe {
        core::arch::asm!("mov {}, cr0", out(reg) cr0, options(nomem, nostack, preserves_flags));
        core::arch::asm!("mov {}, cr4", out(reg) cr4, options(nomem, nostack, preserves_flags));
    }
    cr0 & (1 << 31) != 0 && cr4 & (1 << 12) == 0
}

/// Returns the usable ordinary physical-address width for the initial
/// unencrypted x86_64 profile. If the processor reports active AMD SME or
/// Intel TME, the function fails closed until a platform binding defines the
/// address metadata and memory-type rules.
pub fn physical_address_bits() -> Option<u8> {
    // SAFETY: CPUID is available in the x86_64 execution environment.
    let basic = core::arch::x86_64::__cpuid(0);
    let maximum = core::arch::x86_64::__cpuid(0x8000_0000).eax;
    if maximum < 0x8000_0008 {
        return None;
    }

    let is_amd = basic.ebx == u32::from_le_bytes(*b"Auth")
        && basic.edx == u32::from_le_bytes(*b"enti")
        && basic.ecx == u32::from_le_bytes(*b"cAMD");
    let is_intel = basic.ebx == u32::from_le_bytes(*b"Genu")
        && basic.edx == u32::from_le_bytes(*b"ineI")
        && basic.ecx == u32::from_le_bytes(*b"ntel");

    if is_amd && maximum >= 0x8000_001f {
        // SAFETY: the extended SME feature leaf is supported by this CPU.
        let sme = core::arch::x86_64::__cpuid(0x8000_001f);
        if sme.eax & 1 != 0 {
            let syscfg = read_msr(0xC001_0010);
            if syscfg & (1 << 23) != 0 {
                return None;
            }
        }
    }

    if is_intel && basic.eax >= 7 {
        // SAFETY: basic leaf 7 is supported by this CPU.
        let features = core::arch::x86_64::__cpuid_count(7, 0);
        if features.ecx & (1 << 13) != 0 {
            let tme_activate = read_msr(0x982);
            if tme_activate & (1 << 1) != 0 {
                return None;
            }
        }
    }

    // SAFETY: the extended address-width leaf was checked above.
    let widths = core::arch::x86_64::__cpuid(0x8000_0008);
    let bits = (widths.eax & 0xff) as u8;
    if (32..=52).contains(&bits) {
        Some(bits)
    } else {
        None
    }
}

fn read_msr(index: u32) -> u64 {
    let low: u32;
    let high: u32;
    // SAFETY: caller invokes this only after CPUID reports the corresponding
    // architectural facility; UEFI executes at CPL0.
    unsafe {
        core::arch::asm!(
            "rdmsr",
            in("ecx") index,
            out("eax") low,
            out("edx") high,
            options(nomem, nostack, preserves_flags),
        );
    }
    ((high as u64) << 32) | low as u64
}

/// Bounded subset of IA32_MTRRCAP supported by this loader.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct MtrrCapabilities {
    pub variable_count: u8,
    pub fixed_supported: bool,
    pub write_combining_supported: bool,
    pub smrr_supported: bool,
}

/// Decodes IA32_MTRRCAP and rejects reserved bits or variable counts above
/// the loader's fixed, allocation-free snapshot capacity.
pub const MAX_VARIABLE_MTRRS: usize = 32;

pub const fn decode_mtrr_capabilities(value: u64) -> Option<MtrrCapabilities> {
    const ALLOWED: u64 = 0xff | (1 << 8) | (1 << 10) | (1 << 11);
    let count = (value & 0xff) as u8;
    if value & !ALLOWED != 0 || count as usize > MAX_VARIABLE_MTRRS {
        return None;
    }
    Some(MtrrCapabilities {
        variable_count: count,
        fixed_supported: value & (1 << 8) != 0,
        write_combining_supported: value & (1 << 10) != 0,
        smrr_supported: value & (1 << 11) != 0,
    })
}

/// Returns the physical interval represented by one decoded fixed-MTRR
/// type byte (0..88), using the architectural 64 KiB / 16 KiB / 4 KiB groups.
pub const fn fixed_mtrr_slot_range(index: usize) -> Option<(u64, u64)> {
    if index < 8 {
        Some(((index as u64) * 0x1_0000, 0x1_0000))
    } else if index < 16 {
        Some((0x8_0000 + ((index as u64 - 8) * 0x4000), 0x4000))
    } else if index < 24 {
        Some((0xa_0000 + ((index as u64 - 16) * 0x4000), 0x4000))
    } else if index < 88 {
        Some((0xc_0000 + ((index as u64 - 24) * 0x1000), 0x1000))
    } else {
        None
    }
}

/// Decodes the eleven architectural fixed-range MTRR MSRs into their 88
/// type bytes in MSR byte order. Slot-to-range sizes depend on the register group. The caller supplies
/// registers in architectural order: 0x250, 0x258, 0x259, 0x268..0x26f.
pub fn decode_fixed_mtrrs(
    registers: [u64; 11],
    write_combining_supported: bool,
    output: &mut [u8; 88],
) -> bool {
    // Validate the complete input before mutating caller-owned output.
    let mut register_index = 0;
    while register_index < registers.len() {
        let value = registers[register_index];
        let mut byte_index = 0;
        while byte_index < 8 {
            let memory_type = ((value >> (byte_index * 8)) & 0xff) as u8;
            let valid = matches!(memory_type, 0 | 1 | 4 | 5 | 6)
                && (memory_type != 1 || write_combining_supported);
            if !valid {
                return false;
            }
            byte_index += 1;
        }
        register_index += 1;
    }
    register_index = 0;
    while register_index < registers.len() {
        let mut byte_index = 0;
        while byte_index < 8 {
            output[register_index * 8 + byte_index] =
                ((registers[register_index] >> (byte_index * 8)) & 0xff) as u8;
            byte_index += 1;
        }
        register_index += 1;
    }
    true
}

/// One validated variable MTRR interval. The end is exclusive.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct VariableMtrrRange {
    pub base: u64,
    pub length: u64,
    pub memory_type: u8,
}

/// Decodes one IA32_MTRR_PHYSBASEn / IA32_MTRR_PHYSMASKn pair.
/// Reserved bits, unsupported memory types, non-contiguous masks, and
/// misaligned ranges fail closed. This pure decoder performs no MSR access.
pub fn decode_variable_mtrr(
    base_msr: u64,
    mask_msr: u64,
    physical_bits: u8,
    write_combining_supported: bool,
) -> Option<VariableMtrrRange> {
    if !(32..=52).contains(&physical_bits) {
        return None;
    }
    let physical_limit = 1u64 << physical_bits;
    let address_mask = (physical_limit - 1) & !0xfff;
    let allowed_base = address_mask | 0xff;
    let allowed_mask = address_mask | (1 << 11);
    if base_msr & !allowed_base != 0 || mask_msr & !allowed_mask != 0 {
        return None;
    }
    let memory_type = (base_msr & 0xff) as u8;
    let valid_type =
        matches!(memory_type, 0 | 1 | 4 | 5 | 6) && (memory_type != 1 || write_combining_supported);
    if !valid_type || mask_msr & (1 << 11) == 0 {
        return None;
    }

    let mask_address = mask_msr & address_mask;
    let length = ((!mask_address) & address_mask).checked_add(PAGE_SIZE)?;
    if !length.is_power_of_two() || length < PAGE_SIZE {
        return None;
    }
    if mask_address != (address_mask & !(length - 1)) {
        return None;
    }

    let base = base_msr & address_mask;
    if base & (length - 1) != 0 {
        return None;
    }
    let end = base.checked_add(length)?;
    if end > physical_limit {
        return None;
    }
    Some(VariableMtrrRange {
        base,
        length,
        memory_type,
    })
}

/// The cache-type resolver currently has validated combination semantics
/// for Intel and AMD64 CPUs only.
pub const fn supports_known_mtrr_vendor(ebx: u32, edx: u32, ecx: u32) -> bool {
    let intel = ebx == u32::from_le_bytes(*b"Genu")
        && edx == u32::from_le_bytes(*b"ineI")
        && ecx == u32::from_le_bytes(*b"ntel");
    let amd = ebx == u32::from_le_bytes(*b"Auth")
        && edx == u32::from_le_bytes(*b"enti")
        && ecx == u32::from_le_bytes(*b"cAMD");
    intel || amd
}

/// Read-only bounded snapshot of the active MTRR configuration. Disabled
/// variable slots and inactive fixed ranges are represented as empty entries.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct MtrrSnapshot {
    pub capabilities: MtrrCapabilities,
    pub enabled: bool,
    pub default_memory_type: u8,
    pub physical_address_bits: u8,
    pub fixed_ranges_enabled: bool,
    pub variable_ranges: [Option<VariableMtrrRange>; MAX_VARIABLE_MTRRS],
    pub fixed_types: [u8; 88],
}

/// Captures all active MTRR range registers after CPUID feature gating.
/// Returns None for unsupported, malformed, or out-of-implementation-bound
/// configurations. It never changes MTRR state.
pub fn read_mtrr_snapshot() -> Option<MtrrSnapshot> {
    let basic = core::arch::x86_64::__cpuid(0);
    if basic.eax < 1 || !supports_known_mtrr_vendor(basic.ebx, basic.edx, basic.ecx) {
        return None;
    }
    let features = core::arch::x86_64::__cpuid(1);
    if features.edx & (1 << 12) == 0 {
        return None;
    }

    let capabilities = decode_mtrr_capabilities(read_msr(0xfe))?;
    let default_type = read_msr(0x2ff);
    let state = mtrr_state_from_default_type(default_type)?;
    let enabled = state == 2;
    let default_memory_type = (default_type & 0xff) as u8;
    let fixed_ranges_enabled = enabled && default_type & (1 << 10) != 0;
    if enabled && fixed_ranges_enabled && !capabilities.fixed_supported {
        return None;
    }

    let physical_bits = physical_address_bits()?;
    let mut snapshot = MtrrSnapshot {
        capabilities,
        enabled,
        default_memory_type,
        physical_address_bits: physical_bits,
        fixed_ranges_enabled,
        variable_ranges: [None; MAX_VARIABLE_MTRRS],
        fixed_types: [0; 88],
    };
    if !enabled {
        return Some(snapshot);
    }
    let mut index = 0usize;
    while index < capabilities.variable_count as usize {
        let base = read_msr(0x200 + (index as u32 * 2));
        let mask = read_msr(0x201 + (index as u32 * 2));
        if mask & (1 << 11) != 0 {
            snapshot.variable_ranges[index] = Some(decode_variable_mtrr(
                base,
                mask,
                physical_bits,
                capabilities.write_combining_supported,
            )?);
        } else {
            // Even an inactive pair must not expose reserved address bits.
            let address_mask = ((1u64 << physical_bits) - 1) & !0xfff;
            if base & !(address_mask | 0xff) != 0 || mask & !(address_mask | (1 << 11)) != 0 {
                return None;
            }
        }
        index += 1;
    }

    if fixed_ranges_enabled {
        if !capabilities.fixed_supported {
            return None;
        }
        let registers = [
            read_msr(0x250),
            read_msr(0x258),
            read_msr(0x259),
            read_msr(0x268),
            read_msr(0x269),
            read_msr(0x26a),
            read_msr(0x26b),
            read_msr(0x26c),
            read_msr(0x26d),
            read_msr(0x26e),
            read_msr(0x26f),
        ];
        if !decode_fixed_mtrrs(
            registers,
            capabilities.write_combining_supported,
            &mut snapshot.fixed_types,
        ) {
            return None;
        }
    }
    Some(snapshot)
}

/// Combines two simultaneously matching variable MTRR types according to
/// the architectural overlap rules supported by this baseline. Undefined
/// combinations return None instead of guessing.
pub const fn combine_overlapping_mtrr_types(left: u8, right: u8) -> Option<u8> {
    if left == 0 || right == 0 {
        return Some(0);
    }
    if left == right {
        return Some(left);
    }
    if (left == 4 && right == 6) || (left == 6 && right == 4) {
        return Some(4);
    }
    None
}

/// Resolves the MTRR type at one physical address. Fixed ranges take priority
/// below 1 MiB when enabled; otherwise variable overlaps are combined using
/// the defined UC and WB+WT rules, with the default type for unmatched bytes.
pub fn resolve_mtrr_memory_type(snapshot: &MtrrSnapshot, address: u64) -> Option<u8> {
    if snapshot.physical_address_bits < 32
        || snapshot.physical_address_bits > 52
        || snapshot.capabilities.variable_count as usize > MAX_VARIABLE_MTRRS
        || snapshot.fixed_ranges_enabled && !snapshot.capabilities.fixed_supported
        || address >= (1u64 << snapshot.physical_address_bits)
    {
        return None;
    }
    // Intel defines all physical accesses as UC when MTRRs are disabled.
    if !snapshot.enabled {
        return Some(0);
    }

    if snapshot.fixed_ranges_enabled && address < 0x10_0000 {
        let slot = if address < 0x8_0000 {
            (address / 0x1_0000) as usize
        } else if address < 0xa_0000 {
            8 + ((address - 0x8_0000) / 0x4000) as usize
        } else if address < 0xc_0000 {
            16 + ((address - 0xa_0000) / 0x4000) as usize
        } else {
            24 + ((address - 0xc_0000) / 0x1000) as usize
        };
        return Some(snapshot.fixed_types[slot]);
    }

    let mut resolved = None;
    let mut index = 0usize;
    while index < snapshot.capabilities.variable_count as usize {
        if let Some(range) = snapshot.variable_ranges[index] {
            let end = range.base.checked_add(range.length)?;
            if address >= range.base && address < end {
                resolved = Some(match resolved {
                    None => range.memory_type,
                    Some(previous) => combine_overlapping_mtrr_types(previous, range.memory_type)?,
                });
            }
        }
        index += 1;
    }
    Some(resolved.unwrap_or(snapshot.default_memory_type))
}

/// One maximal contiguous extent with a single effective x86 cache type.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct EffectiveCachePolicySegment {
    pub base: u64,
    pub length: u64,
    pub memory_type: u8,
}

/// Allocation-free iterator that splits a physical extent only where the
/// effective PAT/MTRR type actually changes. Adjacent intervals with the same
/// effective type are coalesced even when an underlying MTRR boundary exists.
pub struct EffectiveCachePolicySegments<'a> {
    snapshot: &'a MtrrSnapshot,
    cursor: u64,
    end: u64,
    pat_msr: u64,
    pat_index: u8,
    failed: bool,
}

impl<'a> EffectiveCachePolicySegments<'a> {
    pub fn new(
        snapshot: &'a MtrrSnapshot,
        base: u64,
        length: u64,
        pat_msr: u64,
        pat_index: u8,
    ) -> Option<Self> {
        let end = base.checked_add(length)?;
        if length == 0
            || resolve_effective_memory_type(snapshot, base, pat_msr, pat_index).is_none()
        {
            return None;
        }
        Some(Self {
            snapshot,
            cursor: base,
            end,
            pat_msr,
            pat_index,
            failed: false,
        })
    }

    fn next_boundary(&self) -> Option<u64> {
        let mut next = self.end;
        let mut index = 0usize;
        while index < self.snapshot.capabilities.variable_count as usize {
            if let Some(range) = self.snapshot.variable_ranges[index] {
                let range_end = range.base.checked_add(range.length)?;
                for boundary in [range.base, range_end] {
                    if boundary > self.cursor && boundary < next {
                        next = boundary;
                    }
                }
            }
            index += 1;
        }
        if self.snapshot.fixed_ranges_enabled {
            let mut slot = 0usize;
            while slot < 88 {
                let (base, length) = fixed_mtrr_slot_range(slot)?;
                let end = base.checked_add(length)?;
                for boundary in [base, end] {
                    if boundary > self.cursor && boundary < next {
                        next = boundary;
                    }
                }
                slot += 1;
            }
        }
        Some(next)
    }
}

impl Iterator for EffectiveCachePolicySegments<'_> {
    type Item = Result<EffectiveCachePolicySegment, PagingError>;

    fn next(&mut self) -> Option<Self::Item> {
        if self.failed || self.cursor >= self.end {
            return None;
        }
        let segment_base = self.cursor;
        let memory_type = match resolve_effective_memory_type(
            self.snapshot,
            segment_base,
            self.pat_msr,
            self.pat_index,
        ) {
            Some(value) => value,
            None => {
                self.failed = true;
                return Some(Err(PagingError::CachePolicyUnavailable));
            }
        };

        loop {
            let boundary = match self.next_boundary() {
                Some(value) => value,
                None => {
                    self.failed = true;
                    return Some(Err(PagingError::CachePolicyUnavailable));
                }
            };
            if boundary >= self.end {
                self.cursor = self.end;
                return Some(Ok(EffectiveCachePolicySegment {
                    base: segment_base,
                    length: self.end - segment_base,
                    memory_type,
                }));
            }
            let next_type = match resolve_effective_memory_type(
                self.snapshot,
                boundary,
                self.pat_msr,
                self.pat_index,
            ) {
                Some(value) => value,
                None => {
                    self.failed = true;
                    return Some(Err(PagingError::CachePolicyUnavailable));
                }
            };
            if next_type != memory_type {
                self.cursor = boundary;
                return Some(Ok(EffectiveCachePolicySegment {
                    base: segment_base,
                    length: boundary - segment_base,
                    memory_type,
                }));
            }
            self.cursor = boundary;
        }
    }
}

/// Resolves one uniform effective cache type across a physical extent without
/// iterating every page. It samples every MTRR and fixed-range boundary inside
/// the extent; any type transition or undefined combination returns None.
pub fn resolve_uniform_effective_memory_type(
    snapshot: &MtrrSnapshot,
    base: u64,
    length: u64,
    pat_msr: u64,
    pat_index: u8,
) -> Option<u8> {
    if length == 0 {
        return None;
    }
    let end = base.checked_add(length)?;
    let first = resolve_effective_memory_type(snapshot, base, pat_msr, pat_index)?;
    if resolve_effective_memory_type(snapshot, end - 1, pat_msr, pat_index)? != first {
        return None;
    }

    let mut index = 0usize;
    while index < snapshot.capabilities.variable_count as usize {
        if let Some(range) = snapshot.variable_ranges[index] {
            let range_end = range.base.checked_add(range.length)?;
            for boundary in [range.base, range_end] {
                if boundary > base
                    && boundary < end
                    && (resolve_effective_memory_type(snapshot, boundary - 1, pat_msr, pat_index)?
                        != first
                        || resolve_effective_memory_type(snapshot, boundary, pat_msr, pat_index)?
                            != first)
                {
                    return None;
                }
            }
        }
        index += 1;
    }

    if snapshot.fixed_ranges_enabled {
        let mut slot = 0usize;
        while slot < 88 {
            let (slot_base, slot_length) = fixed_mtrr_slot_range(slot)?;
            let slot_end = slot_base.checked_add(slot_length)?;
            for boundary in [slot_base, slot_end] {
                if boundary > base
                    && boundary < end
                    && (resolve_effective_memory_type(snapshot, boundary - 1, pat_msr, pat_index)?
                        != first
                        || resolve_effective_memory_type(snapshot, boundary, pat_msr, pat_index)?
                            != first)
                {
                    return None;
                }
            }
            slot += 1;
        }
    }
    Some(first)
}

/// Resolves an MTRR/PAT pair only when Intel and AMD64 define the same
/// effective type. Vendor-specific outcomes fail closed. Inputs and output
/// use architectural x86 type encodings.
pub const fn combine_pat_mtrr_types(mtrr_type: u8, pat_type: u8) -> Option<u8> {
    // Return a value only where the Intel and AMD64 architecture tables agree.
    // Vendor-specific outcomes such as AMD's CD type are not collapsed into UC.
    match (mtrr_type, pat_type) {
        (0, 0 | 7 | 4 | 6 | 5) => Some(0),
        (1, 7 | 1 | 6) => Some(1),
        (4, 4 | 6) => Some(4),
        (6, 1) => Some(1),
        (6, 4) => Some(4),
        (6, 6) => Some(6),
        (6, 5) => Some(5),
        (5, 0) => Some(0),
        (5, 1) => Some(1),
        (5, 6 | 5) => Some(5),
        _ => None,
    }
}

/// Computes the effective type for an address and a 4 KiB PTE PAT index.
/// Requires the captured PAT to be valid and to retain the baseline WB entry
/// zero; it does not alter page tables or processor state.
pub fn resolve_effective_memory_type(
    snapshot: &MtrrSnapshot,
    address: u64,
    pat_msr: u64,
    pat_index: u8,
) -> Option<u8> {
    if pat_index > 7 || !validate_pat_msr(pat_msr) {
        return None;
    }
    let mtrr_type = resolve_mtrr_memory_type(snapshot, address)?;
    let pat_type = ((pat_msr >> (pat_index as u32 * 8)) & 0xff) as u8;
    combine_pat_mtrr_types(mtrr_type, pat_type)
}

/// Returns the MTRR metadata state only after validating the complete active
/// register snapshot. CPUs without MTRR support retain the explicit state 3.
pub fn validated_mtrr_state() -> Option<u16> {
    let maximum = core::arch::x86_64::__cpuid(0).eax;
    if maximum < 1 {
        return Some(3);
    }
    let features = core::arch::x86_64::__cpuid(1);
    if features.edx & (1 << 12) == 0 {
        return Some(3);
    }
    let snapshot = read_mtrr_snapshot()?;
    Some(if snapshot.enabled { 2 } else { 1 })
}

/// Returns the x86 MTRR state used by the UBS architecture metadata:
/// 1 = supported but disabled, 2 = enabled, 3 = not exposed by the CPU.
/// The range resolver is available separately; PAT/MTRR combination and
/// platform cache-policy derivation are still required for RDR CACHE_POLICY.
pub fn mtrr_state() -> Option<u16> {
    validated_mtrr_state()
}

/// Decodes and validates IA32_MTRR_DEF_TYPE for a CPU known to expose MTRRs.
/// `None` means reserved bits or an unsupported default memory type was read.
pub const fn mtrr_state_from_default_type(default_type: u64) -> Option<u16> {
    const ALLOWED_BITS: u64 = 0xff | (1 << 10) | (1 << 11);
    let memory_type = (default_type & 0xff) as u8;
    let valid_type = matches!(memory_type, 0 | 1 | 4 | 5 | 6);
    if default_type & !ALLOWED_BITS != 0 || !valid_type {
        return None;
    }
    Some(if default_type & (1 << 11) != 0 { 2 } else { 1 })
}

/// Reads the active IA32_PAT value without modifying processor state.
pub fn read_pat_msr() -> Option<u64> {
    // IA32_PAT is only safe to read when CPUID.01H:EDX.PAT is advertised.
    let maximum = core::arch::x86_64::__cpuid(0).eax;
    if maximum < 1 {
        return None;
    }
    let features = core::arch::x86_64::__cpuid(1);
    if features.edx & (1 << 16) == 0 {
        return None;
    }
    Some(read_msr(0x277))
}

/// Validates all eight PAT entries against the architectural memory-type
/// encodings used by the UBS x86_64 profile. Reserved high bits and the
/// undefined encodings 2 and 3 are rejected.
pub const fn validate_pat_msr(value: u64) -> bool {
    let mut index = 0;
    while index < 8 {
        let entry = ((value >> (index * 8)) & 0xff) as u8;
        if entry & 0xf8 != 0 {
            return false;
        }
        let memory_type = entry & 0x07;
        if !matches!(memory_type, 0 | 1 | 4 | 5 | 6 | 7) {
            return false;
        }
        index += 1;
    }
    // The initial profile and page-table builder use PAT index 0 as WB.
    (value & 0xff) == 6
}

/// Returns true only when the currently active PAT is valid and PAT[0] is WB.
pub fn active_pat_is_usable() -> bool {
    read_pat_msr().is_some_and(validate_pat_msr)
}

pub fn nx_is_enabled() -> bool {
    // SAFETY: CPUID is available in the x86_64 execution environment.
    let maximum = core::arch::x86_64::__cpuid(0x8000_0000).eax;
    if maximum < 0x8000_0001 {
        return false;
    }
    // SAFETY: the extended feature leaf was checked above.
    let features = core::arch::x86_64::__cpuid(0x8000_0001);
    if features.edx & (1 << 20) == 0 {
        return false;
    }

    let low: u32;
    let high: u32;
    // SAFETY: UEFI applications execute at CPL0; EFER is an architectural MSR.
    unsafe {
        core::arch::asm!(
            "rdmsr",
            in("ecx") 0xC000_0080u32,
            out("eax") low,
            out("edx") high,
            options(nomem, nostack, preserves_flags),
        );
    }
    (((high as u64) << 32) | low as u64) & (1 << 11) != 0
}

const PRESENT: u64 = 1 << 0;
const WRITABLE: u64 = 1 << 1;
const NO_EXECUTE: u64 = 1 << 63;
const ADDRESS_MASK: u64 = 0x000f_ffff_ffff_f000;
const MAX_PHYSICAL_ADDRESS: u64 = (1 << 52) - 1;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct PagePermissions {
    pub writable: bool,
    pub executable: bool,
    /// Index into the active IA32_PAT MSR (0..=7); index 0 must be WB.
    pub pat_index: u8,
}

impl PagePermissions {
    pub const READ_ONLY: Self = Self {
        writable: false,
        executable: false,
        pat_index: 0,
    };
    pub const READ_WRITE: Self = Self {
        writable: true,
        executable: false,
        pat_index: 0,
    };
    pub const READ_EXECUTE: Self = Self {
        writable: false,
        executable: true,
        pat_index: 0,
    };
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum PagingError {
    EmptyArena,
    ArenaNotPageAligned,
    ArenaTooSmall,
    PhysicalBaseNotAligned,
    PhysicalAddressOutOfRange,
    ArenaAddressOverflow,
    NxRequired,
    UnalignedMapping,
    EmptyMapping,
    NonCanonicalVirtualAddress,
    VirtualAddressOverflow,
    PhysicalRangeOverflow,
    WritableExecutableMapping,
    InvalidPatIndex,
    MappingConflict,
    OutOfPageTableMemory,
    InvalidPageTableEntry,
    CachePolicyUnavailable,
}

/// Exact physical extent consumed by a completed page-table hierarchy.
/// The arena may be larger than this extent; only used_pages are page-table
/// pages reachable from the root constructed by this builder.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct PageTableLayout {
    pub root_physical_address: u64,
    pub used_pages: usize,
    pub capacity_pages: usize,
}

impl PageTableLayout {
    pub fn used_length(self) -> Option<u64> {
        (self.used_pages as u64).checked_mul(PAGE_SIZE)
    }
}

pub struct PageTableBuilder<'a> {
    arena: &'a mut [u64],
    arena_physical_base: u64,
    allocated_pages: usize,
}

impl<'a> PageTableBuilder<'a> {
    /// Creates a four-level hierarchy in caller-owned memory.
    ///
    /// The arena must be backed by a contiguous physical allocation beginning
    /// at arena_physical_base, and the complete arena must be writable and
    /// identity-mapped while this builder runs. NX must be enabled in EFER.
    /// Page zero is reserved as the PML4 root.
    pub fn new(
        arena: &'a mut [u64],
        arena_physical_base: u64,
        nx_enabled: bool,
    ) -> Result<Self, PagingError> {
        if !nx_enabled {
            return Err(PagingError::NxRequired);
        }
        if arena.is_empty() {
            return Err(PagingError::EmptyArena);
        }
        if !arena.len().is_multiple_of(ENTRIES_PER_TABLE) {
            return Err(PagingError::ArenaNotPageAligned);
        }
        if !(arena.as_ptr() as usize).is_multiple_of(PAGE_SIZE as usize) {
            return Err(PagingError::ArenaNotPageAligned);
        }
        if !arena_physical_base.is_multiple_of(PAGE_SIZE) {
            return Err(PagingError::PhysicalBaseNotAligned);
        }
        let pages = arena.len() / ENTRIES_PER_TABLE;
        if pages < 4 {
            return Err(PagingError::ArenaTooSmall);
        }
        let arena_bytes = u64::try_from(arena.len())
            .map_err(|_| PagingError::ArenaAddressOverflow)?
            .checked_mul(8)
            .ok_or(PagingError::ArenaAddressOverflow)?;
        let arena_end = arena_physical_base
            .checked_add(arena_bytes)
            .ok_or(PagingError::ArenaAddressOverflow)?;
        if arena_end - 1 > MAX_PHYSICAL_ADDRESS {
            return Err(PagingError::PhysicalAddressOutOfRange);
        }

        arena.fill(0);
        Ok(Self {
            arena,
            arena_physical_base,
            allocated_pages: 1,
        })
    }

    /// Physical address to load into CR3 only after mappings are complete.
    pub const fn root_physical_address(&self) -> u64 {
        self.arena_physical_base
    }

    pub const fn allocated_table_pages(&self) -> usize {
        self.allocated_pages
    }

    pub const fn arena_page_capacity(&self) -> usize {
        self.arena.len() / ENTRIES_PER_TABLE
    }

    /// Reports the root and exact used/capacity extents without exposing the
    /// mutable arena. Capture this after the final mapping has been inserted.
    pub const fn layout(&self) -> PageTableLayout {
        PageTableLayout {
            root_physical_address: self.arena_physical_base,
            used_pages: self.allocated_pages,
            capacity_pages: self.arena_page_capacity(),
        }
    }

    /// Maps an aligned physical range at an aligned virtual address.
    /// Existing leaf mappings are never silently replaced.
    pub fn map_range(
        &mut self,
        virtual_start: u64,
        physical_start: u64,
        length: u64,
        permissions: PagePermissions,
    ) -> Result<(), PagingError> {
        if length == 0 {
            return Err(PagingError::EmptyMapping);
        }
        if !virtual_start.is_multiple_of(PAGE_SIZE)
            || !physical_start.is_multiple_of(PAGE_SIZE)
            || !length.is_multiple_of(PAGE_SIZE)
        {
            return Err(PagingError::UnalignedMapping);
        }
        if permissions.writable && permissions.executable {
            return Err(PagingError::WritableExecutableMapping);
        }
        if permissions.pat_index > 7 {
            return Err(PagingError::InvalidPatIndex);
        }
        let virtual_end = virtual_start
            .checked_add(length)
            .ok_or(PagingError::VirtualAddressOverflow)?;
        let physical_end = physical_start
            .checked_add(length)
            .ok_or(PagingError::PhysicalRangeOverflow)?;
        let virtual_last = virtual_end - 1;
        if !is_canonical_48(virtual_start)
            || !is_canonical_48(virtual_last)
            || ((virtual_start >> 47) & 1) != ((virtual_last >> 47) & 1)
        {
            return Err(PagingError::NonCanonicalVirtualAddress);
        }
        if physical_end - 1 > MAX_PHYSICAL_ADDRESS {
            return Err(PagingError::PhysicalAddressOutOfRange);
        }

        let mut offset = 0;
        while offset < length {
            self.map_page(virtual_start + offset, physical_start + offset, permissions)?;
            offset += PAGE_SIZE;
        }
        Ok(())
    }

    fn map_page(
        &mut self,
        virtual_address: u64,
        physical_address: u64,
        permissions: PagePermissions,
    ) -> Result<(), PagingError> {
        let pml4_index = ((virtual_address >> 39) & 0x1ff) as usize;
        let pdpt_index = ((virtual_address >> 30) & 0x1ff) as usize;
        let pd_index = ((virtual_address >> 21) & 0x1ff) as usize;
        let pt_index = ((virtual_address >> 12) & 0x1ff) as usize;

        let pdpt = self.ensure_child_table(0, pml4_index)?;
        let pd = self.ensure_child_table(pdpt, pdpt_index)?;
        let pt = self.ensure_child_table(pd, pd_index)?;

        let leaf = self.entry_index(pt, pt_index);
        if self.arena[leaf] & PRESENT != 0 {
            return Err(PagingError::MappingConflict);
        }

        let mut flags = PRESENT;
        if permissions.writable {
            flags |= WRITABLE;
        }
        if !permissions.executable {
            flags |= NO_EXECUTE;
        }
        // IA32_PAT index bits for a 4 KiB PTE: PAT:PCD:PWT = bits 7:4:3.
        if permissions.pat_index & 1 != 0 {
            flags |= 1 << 3;
        }
        if permissions.pat_index & 2 != 0 {
            flags |= 1 << 4;
        }
        if permissions.pat_index & 4 != 0 {
            flags |= 1 << 7;
        }
        self.arena[leaf] = (physical_address & ADDRESS_MASK) | flags;
        Ok(())
    }

    fn ensure_child_table(
        &mut self,
        parent_page: usize,
        index: usize,
    ) -> Result<usize, PagingError> {
        let parent_entry_index = self.entry_index(parent_page, index);
        let existing = self.arena[parent_entry_index];
        if existing & PRESENT != 0 {
            if existing & (1 << 7) != 0 {
                return Err(PagingError::InvalidPageTableEntry);
            }
            let child_address = existing & ADDRESS_MASK;
            let offset = child_address
                .checked_sub(self.arena_physical_base)
                .ok_or(PagingError::InvalidPageTableEntry)?;
            if offset % PAGE_SIZE != 0 {
                return Err(PagingError::InvalidPageTableEntry);
            }
            let child = usize::try_from(offset / PAGE_SIZE)
                .map_err(|_| PagingError::InvalidPageTableEntry)?;
            if child >= self.allocated_pages {
                return Err(PagingError::InvalidPageTableEntry);
            }
            self.arena[parent_entry_index] |= WRITABLE;
            return Ok(child);
        }

        if self.allocated_pages >= self.arena_page_capacity() {
            return Err(PagingError::OutOfPageTableMemory);
        }
        let child = self.allocated_pages;
        self.allocated_pages += 1;
        let child_offset = (child as u64)
            .checked_mul(PAGE_SIZE)
            .ok_or(PagingError::ArenaAddressOverflow)?;
        let child_address = self
            .arena_physical_base
            .checked_add(child_offset)
            .ok_or(PagingError::ArenaAddressOverflow)?;
        self.arena[parent_entry_index] = child_address | PRESENT | WRITABLE;
        Ok(child)
    }

    #[inline]
    fn entry_index(&self, table_page: usize, entry: usize) -> usize {
        table_page * ENTRIES_PER_TABLE + entry
    }
}

fn is_canonical_48(address: u64) -> bool {
    let upper = address >> 48;
    let sign = (address >> 47) & 1;
    if sign == 0 {
        upper == 0
    } else {
        upper == 0xffff
    }
}

#[cfg(test)]
mod mtrr_state_tests {
    use super::*;

    #[test]
    fn decodes_mtrr_enabled_state_from_def_type() {
        assert_eq!(mtrr_state_from_default_type(0), Some(1));
        assert_eq!(mtrr_state_from_default_type(1 << 11), Some(2));
        assert_eq!(mtrr_state_from_default_type((1 << 11) | 6), Some(2));
        assert_eq!(mtrr_state_from_default_type(2), None);
        assert_eq!(mtrr_state_from_default_type((1 << 12) | 6), None);
    }
}

#[cfg(test)]
mod cache_policy_segment_iterator_tests {
    use super::*;

    #[test]
    fn splits_only_when_effective_type_changes_and_coalesces_equal_ranges() {
        let mut ranges = [None; MAX_VARIABLE_MTRRS];
        ranges[0] = Some(VariableMtrrRange {
            base: 0x1000,
            length: 0x4000,
            memory_type: 6,
        });
        ranges[1] = Some(VariableMtrrRange {
            base: 0x2000,
            length: 0x4000,
            memory_type: 4,
        });
        ranges[2] = Some(VariableMtrrRange {
            base: 0x3000,
            length: 0x1000,
            memory_type: 0,
        });
        let snapshot = MtrrSnapshot {
            capabilities: MtrrCapabilities {
                variable_count: 3,
                fixed_supported: false,
                write_combining_supported: false,
                smrr_supported: false,
            },
            enabled: true,
            default_memory_type: 6,
            physical_address_bits: 36,
            fixed_ranges_enabled: false,
            variable_ranges: ranges,
            fixed_types: [0; 88],
        };
        let pat = 0x0007_0406_0007_0406;
        let mut segments =
            EffectiveCachePolicySegments::new(&snapshot, 0x1000, 0x6000, pat, 0).unwrap();
        let expected = [
            EffectiveCachePolicySegment {
                base: 0x1000,
                length: 0x1000,
                memory_type: 6,
            },
            EffectiveCachePolicySegment {
                base: 0x2000,
                length: 0x1000,
                memory_type: 4,
            },
            EffectiveCachePolicySegment {
                base: 0x3000,
                length: 0x1000,
                memory_type: 0,
            },
            EffectiveCachePolicySegment {
                base: 0x4000,
                length: 0x2000,
                memory_type: 4,
            },
            EffectiveCachePolicySegment {
                base: 0x6000,
                length: 0x1000,
                memory_type: 6,
            },
        ];
        for expected_segment in expected {
            assert_eq!(segments.next(), Some(Ok(expected_segment)));
        }
        assert_eq!(segments.next(), None);
    }
}

#[cfg(test)]
mod uniform_cache_type_tests {
    use super::*;

    #[test]
    fn detects_cache_type_changes_inside_resource_extent() {
        let mut ranges = [None; MAX_VARIABLE_MTRRS];
        ranges[0] = Some(VariableMtrrRange {
            base: 0x1000,
            length: 0x4000,
            memory_type: 6,
        });
        ranges[1] = Some(VariableMtrrRange {
            base: 0x2000,
            length: 0x4000,
            memory_type: 4,
        });
        let snapshot = MtrrSnapshot {
            capabilities: MtrrCapabilities {
                variable_count: 2,
                fixed_supported: false,
                write_combining_supported: false,
                smrr_supported: false,
            },
            enabled: true,
            default_memory_type: 6,
            physical_address_bits: 36,
            fixed_ranges_enabled: false,
            variable_ranges: ranges,
            fixed_types: [0; 88],
        };
        let pat = 0x0007_0406_0007_0406;
        assert_eq!(
            resolve_uniform_effective_memory_type(&snapshot, 0x1000, 0x1000, pat, 0),
            Some(6)
        );
        assert_eq!(
            resolve_uniform_effective_memory_type(&snapshot, 0x1000, 0x5000, pat, 0),
            None
        );
        assert_eq!(
            resolve_uniform_effective_memory_type(&snapshot, 0x2000, 0x3000, pat, 0),
            Some(4)
        );
        assert_eq!(
            resolve_uniform_effective_memory_type(&snapshot, 0x1000, 0, pat, 0),
            None
        );
    }

    #[test]
    fn detects_fixed_range_boundaries_without_page_iteration() {
        let snapshot = MtrrSnapshot {
            capabilities: MtrrCapabilities {
                variable_count: 0,
                fixed_supported: true,
                write_combining_supported: false,
                smrr_supported: false,
            },
            enabled: true,
            default_memory_type: 6,
            physical_address_bits: 36,
            fixed_ranges_enabled: true,
            variable_ranges: [None; MAX_VARIABLE_MTRRS],
            fixed_types: [6; 88],
        };
        let pat = 0x0007_0406_0007_0406;
        assert_eq!(
            resolve_uniform_effective_memory_type(&snapshot, 0x1000, 0x20000, pat, 0),
            Some(6)
        );
    }
}

#[cfg(test)]
mod pat_mtrr_combination_tests {
    use super::*;

    #[test]
    fn applies_architectural_pat_mtrr_matrix() {
        assert_eq!(combine_pat_mtrr_types(0, 1), None);
        assert_eq!(combine_pat_mtrr_types(0, 6), Some(0));
        assert_eq!(combine_pat_mtrr_types(1, 6), Some(1));
        assert_eq!(combine_pat_mtrr_types(4, 5), None);
        assert_eq!(combine_pat_mtrr_types(6, 4), Some(4));
        assert_eq!(combine_pat_mtrr_types(5, 7), None);
        assert_eq!(combine_pat_mtrr_types(6, 2), None);
        // The baseline PAT[0]=WB path is common to both vendors.
        assert_eq!(combine_pat_mtrr_types(0, 6), Some(0));
        assert_eq!(combine_pat_mtrr_types(1, 6), Some(1));
        assert_eq!(combine_pat_mtrr_types(4, 6), Some(4));
        assert_eq!(combine_pat_mtrr_types(5, 6), Some(5));
        assert_eq!(combine_pat_mtrr_types(6, 6), Some(6));
    }

    #[test]
    fn resolves_effective_type_using_selected_pat_entry() {
        let mut ranges = [None; MAX_VARIABLE_MTRRS];
        ranges[0] = Some(VariableMtrrRange {
            base: 0x1000,
            length: 0x1000,
            memory_type: 1,
        });
        let snapshot = MtrrSnapshot {
            capabilities: MtrrCapabilities {
                variable_count: 1,
                fixed_supported: false,
                write_combining_supported: true,
                smrr_supported: false,
            },
            enabled: true,
            default_memory_type: 6,
            physical_address_bits: 36,
            fixed_ranges_enabled: false,
            variable_ranges: ranges,
            fixed_types: [0; 88],
        };
        let pat = 0x0007_0406_0007_0406;
        assert_eq!(
            resolve_effective_memory_type(&snapshot, 0x1000, pat, 0),
            Some(1)
        );
        assert_eq!(
            resolve_effective_memory_type(&snapshot, 0x2000, pat, 0),
            Some(6)
        );
        assert_eq!(
            resolve_effective_memory_type(&snapshot, 0x1000, pat, 8),
            None
        );
    }
}

#[cfg(test)]
mod mtrr_resolution_tests {
    use super::*;

    fn snapshot() -> MtrrSnapshot {
        let mut variable_ranges = [None; MAX_VARIABLE_MTRRS];
        variable_ranges[0] = Some(VariableMtrrRange {
            base: 0x1000,
            length: 0x4000,
            memory_type: 6,
        });
        variable_ranges[1] = Some(VariableMtrrRange {
            base: 0x2000,
            length: 0x4000,
            memory_type: 4,
        });
        variable_ranges[2] = Some(VariableMtrrRange {
            base: 0x3000,
            length: 0x1000,
            memory_type: 0,
        });
        MtrrSnapshot {
            capabilities: MtrrCapabilities {
                variable_count: 3,
                fixed_supported: true,
                write_combining_supported: true,
                smrr_supported: false,
            },
            enabled: true,
            default_memory_type: 6,
            physical_address_bits: 36,
            fixed_ranges_enabled: false,
            variable_ranges,
            fixed_types: [6; 88],
        }
    }

    #[test]
    fn resolves_default_and_architecturally_defined_overlaps() {
        let s = snapshot();
        assert_eq!(resolve_mtrr_memory_type(&s, 0x9000), Some(6));
        assert_eq!(resolve_mtrr_memory_type(&s, 0x1000), Some(6));
        assert_eq!(resolve_mtrr_memory_type(&s, 0x2000), Some(4));
        assert_eq!(resolve_mtrr_memory_type(&s, 0x3000), Some(0));
        assert_eq!(combine_overlapping_mtrr_types(6, 4), Some(4));
        assert_eq!(combine_overlapping_mtrr_types(0, 1), Some(0));
        assert_eq!(combine_overlapping_mtrr_types(1, 6), None);
    }

    #[test]
    fn fixed_ranges_override_variable_ranges_below_one_megabyte() {
        let mut s = snapshot();
        s.fixed_ranges_enabled = true;
        s.fixed_types[0] = 1;
        assert_eq!(resolve_mtrr_memory_type(&s, 0x1000), Some(1));
    }

    #[test]
    fn disabled_mtrrs_resolve_to_uncacheable_memory() {
        let mut s = snapshot();
        s.enabled = false;
        assert_eq!(resolve_mtrr_memory_type(&s, 0x1000), Some(0));
        assert_eq!(
            resolve_effective_memory_type(&s, 0x1000, 0x0007_0406_0007_0406, 0),
            Some(0)
        );
    }

    #[test]
    fn rejects_addresses_outside_the_supported_physical_width() {
        let mut s = snapshot();
        s.physical_address_bits = 36;
        assert_eq!(resolve_mtrr_memory_type(&s, 1u64 << 36), None);
        s.enabled = false;
        assert_eq!(resolve_mtrr_memory_type(&s, 0x1000), Some(0));
    }
}

#[cfg(test)]
mod mtrr_vendor_tests {
    use super::*;

    #[test]
    fn accepts_only_vendors_with_reviewed_memory_type_semantics() {
        assert!(supports_known_mtrr_vendor(
            u32::from_le_bytes(*b"Genu"),
            u32::from_le_bytes(*b"ineI"),
            u32::from_le_bytes(*b"ntel"),
        ));
        assert!(supports_known_mtrr_vendor(
            u32::from_le_bytes(*b"Auth"),
            u32::from_le_bytes(*b"enti"),
            u32::from_le_bytes(*b"cAMD"),
        ));
        assert!(!supports_known_mtrr_vendor(0, 0, 0));
    }
}

#[cfg(test)]
mod mtrr_capability_tests {
    use super::*;

    #[test]
    fn decodes_capabilities_and_rejects_unsupported_capacity() {
        assert_eq!(
            decode_mtrr_capabilities(8 | (1 << 8) | (1 << 10)),
            Some(MtrrCapabilities {
                variable_count: 8,
                fixed_supported: true,
                write_combining_supported: true,
                smrr_supported: false,
            })
        );
        assert_eq!(decode_mtrr_capabilities(33), None);
        assert_eq!(decode_mtrr_capabilities(8 | (1 << 9)), None);
        assert_eq!(
            decode_mtrr_capabilities(0).map(|caps| caps.variable_count),
            Some(0)
        );
    }

    #[test]
    fn fixed_range_slots_use_architectural_group_sizes() {
        assert_eq!(fixed_mtrr_slot_range(0), Some((0x00000, 0x10000)));
        assert_eq!(fixed_mtrr_slot_range(8), Some((0x80000, 0x4000)));
        assert_eq!(fixed_mtrr_slot_range(16), Some((0xa0000, 0x4000)));
        assert_eq!(fixed_mtrr_slot_range(24), Some((0xc0000, 0x1000)));
        assert_eq!(fixed_mtrr_slot_range(87), Some((0xff000, 0x1000)));
        assert_eq!(fixed_mtrr_slot_range(88), None);
    }

    #[test]
    fn decodes_fixed_range_type_bytes() {
        let registers = [0x0605_0401_0006_0000; 11];
        let mut output = [0xff; 88];
        assert!(decode_fixed_mtrrs(registers, true, &mut output));
        assert_eq!(&output[..8], &[0, 0, 6, 0, 1, 4, 5, 6]);
        assert!(!decode_fixed_mtrrs(registers, false, &mut output));
    }
}

#[cfg(test)]
mod variable_mtrr_tests {
    use super::*;

    const VALID_MASK_16_MIB: u64 = 0x0000_000f_ff00_0800;

    #[test]
    fn decodes_aligned_variable_ranges() {
        assert_eq!(
            decode_variable_mtrr(0x0200_0006, VALID_MASK_16_MIB, 36, false),
            Some(VariableMtrrRange {
                base: 0x0200_0000,
                length: 0x0100_0000,
                memory_type: 6
            })
        );
    }

    #[test]
    fn rejects_invalid_variable_mtrr_pairs() {
        assert_eq!(
            decode_variable_mtrr(0x0200_0006, 0x0000_0000_ff00_0000, 36, false),
            None
        );
        assert_eq!(
            decode_variable_mtrr(0x0210_0006, VALID_MASK_16_MIB, 36, false),
            None
        );
        assert_eq!(
            decode_variable_mtrr(0x0200_0002, VALID_MASK_16_MIB, 36, false),
            None
        );
        assert_eq!(
            decode_variable_mtrr(0x0200_0001, VALID_MASK_16_MIB, 36, false),
            None
        );
        assert_eq!(
            decode_variable_mtrr(0x0200_0001, VALID_MASK_16_MIB, 36, true)
                .map(|range| range.memory_type),
            Some(1)
        );
        assert_eq!(
            decode_variable_mtrr(0x0200_0006, VALID_MASK_16_MIB | (1 << 52), 36, false),
            None
        );
        assert_eq!(
            decode_variable_mtrr(0x0200_0006, VALID_MASK_16_MIB, 53, false),
            None
        );
    }

    #[test]
    fn rejects_non_contiguous_masks_and_missing_valid_bit() {
        assert_eq!(
            decode_variable_mtrr(0x0200_0006, 0x0000_000f_ef00_0800, 36, false),
            None
        );
        assert_eq!(
            decode_variable_mtrr(0x0200_0006, 0x0000_000f_ff00_0000, 36, false),
            None
        );
    }
}

#[cfg(test)]
mod pat_tests {
    use super::*;

    #[test]
    fn accepts_architecturally_valid_pat_with_wb_entry_zero() {
        assert!(validate_pat_msr(0x0007_0406_0007_0406));
        assert!(validate_pat_msr(0x0007_0406_0007_0406 ^ (0x01 << 8)));
    }

    #[test]
    fn rejects_invalid_pat_encodings_and_non_wb_entry_zero() {
        assert!(!validate_pat_msr(0x0007_0406_0007_0402));
        assert!(!validate_pat_msr(0x0007_0406_0007_0403));
        assert!(!validate_pat_msr(0x0007_0406_0007_0401));
        assert!(!validate_pat_msr(0x0007_0406_0007_04f6));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[repr(align(4096))]
    struct AlignedArena([u64; 4096]);

    #[test]
    fn reports_exact_used_page_table_extent_separately_from_arena_capacity() {
        let mut memory = AlignedArena([0; 4096]);
        let mut builder = PageTableBuilder::new(&mut memory.0, 0x10_0000, true).unwrap();
        builder
            .map_range(
                0x20_0000,
                0x20_0000,
                PAGE_SIZE,
                PagePermissions::READ_EXECUTE,
            )
            .unwrap();
        assert_eq!(
            builder.layout(),
            PageTableLayout {
                root_physical_address: 0x10_0000,
                used_pages: 4,
                capacity_pages: 8,
            }
        );
        assert_eq!(builder.layout().used_length(), Some(4 * PAGE_SIZE));
    }

    #[test]
    fn maps_identity_pages_with_read_execute_permissions() {
        let mut memory = AlignedArena([0; 4096]);
        let mut builder = PageTableBuilder::new(&mut memory.0, 0x10_0000, true).unwrap();
        builder
            .map_range(
                0x20_0000,
                0x20_0000,
                PAGE_SIZE,
                PagePermissions::READ_EXECUTE,
            )
            .unwrap();
        assert_eq!(builder.root_physical_address(), 0x10_0000);
        assert_eq!(builder.allocated_table_pages(), 4);
        let root = &builder.arena[..512];
        let pdpt_page = ((root[0] & ADDRESS_MASK) - 0x10_0000) as usize / 4096;
        let pdpt = &builder.arena[pdpt_page * 512..(pdpt_page + 1) * 512];
        let pd_page = ((pdpt[0] & ADDRESS_MASK) - 0x10_0000) as usize / 4096;
        let pd = &builder.arena[pd_page * 512..(pd_page + 1) * 512];
        let pt_page = ((pd[1] & ADDRESS_MASK) - 0x10_0000) as usize / 4096;
        let pt = &builder.arena[pt_page * 512..(pt_page + 1) * 512];
        assert_eq!(pt[0], 0x20_0000 | PRESENT);
    }

    #[test]
    fn maps_writable_data_as_nx() {
        let mut memory = AlignedArena([0; 4096]);
        let mut builder = PageTableBuilder::new(&mut memory.0, 0x10_0000, true).unwrap();
        let va = 0xffff_8000_0000_0000;
        builder
            .map_range(va, 0x30_0000, PAGE_SIZE, PagePermissions::READ_WRITE)
            .unwrap();
        let pml4 = ((va >> 39) & 0x1ff) as usize;
        let pdpt_page = ((builder.arena[pml4] & ADDRESS_MASK) - 0x10_0000) as usize / 4096;
        let pdpt_index = ((va >> 30) & 0x1ff) as usize;
        let pd_page = ((builder.arena[pdpt_page * 512 + pdpt_index] & ADDRESS_MASK) - 0x10_0000)
            as usize
            / 4096;
        let pd_index = ((va >> 21) & 0x1ff) as usize;
        let pt_page =
            ((builder.arena[pd_page * 512 + pd_index] & ADDRESS_MASK) - 0x10_0000) as usize / 4096;
        let pt_index = ((va >> 12) & 0x1ff) as usize;
        let leaf = builder.arena[pt_page * 512 + pt_index];
        assert_eq!(leaf & ADDRESS_MASK, 0x30_0000);
        assert_ne!(leaf & WRITABLE, 0);
        assert_ne!(leaf & NO_EXECUTE, 0);
    }

    #[test]
    fn encodes_pat_index_in_pte() {
        let mut memory = AlignedArena([0; 4096]);
        let mut builder = PageTableBuilder::new(&mut memory.0, 0x10_0000, true).unwrap();
        builder
            .map_range(
                0x20_0000,
                0x40_0000,
                PAGE_SIZE,
                PagePermissions {
                    writable: false,
                    executable: false,
                    pat_index: 5,
                },
            )
            .unwrap();
        let pdpt_page = ((builder.arena[0] & ADDRESS_MASK) - 0x10_0000) as usize / 4096;
        let pd_page = ((builder.arena[pdpt_page * 512] & ADDRESS_MASK) - 0x10_0000) as usize / 4096;
        let pt_page =
            ((builder.arena[pd_page * 512 + 1] & ADDRESS_MASK) - 0x10_0000) as usize / 4096;
        let pte = builder.arena[pt_page * 512];
        assert_ne!(pte & (1 << 3), 0); // PAT index bit 0 -> PWT
        assert_eq!(pte & (1 << 4), 0); // PAT index bit 1 -> PCD
        assert_ne!(pte & (1 << 7), 0); // PAT index bit 2 -> PAT
    }

    #[test]
    fn rejects_pat_index_out_of_range() {
        let mut memory = AlignedArena([0; 4096]);
        let mut builder = PageTableBuilder::new(&mut memory.0, 0x10_0000, true).unwrap();
        assert_eq!(
            builder.map_range(
                0x20_0000,
                0x20_0000,
                PAGE_SIZE,
                PagePermissions {
                    writable: false,
                    executable: false,
                    pat_index: 8
                }
            ),
            Err(PagingError::InvalidPatIndex)
        );
    }

    #[test]
    fn rejects_writable_executable_mapping() {
        let mut memory = AlignedArena([0; 4096]);
        let mut builder = PageTableBuilder::new(&mut memory.0, 0x10_0000, true).unwrap();
        assert_eq!(
            builder.map_range(
                0x20_0000,
                0x20_0000,
                PAGE_SIZE,
                PagePermissions {
                    writable: true,
                    executable: true,
                    pat_index: 0
                }
            ),
            Err(PagingError::WritableExecutableMapping)
        );
    }

    #[test]
    fn rejects_noncanonical_and_unaligned_ranges() {
        let mut memory = AlignedArena([0; 4096]);
        let mut builder = PageTableBuilder::new(&mut memory.0, 0x10_0000, true).unwrap();
        assert_eq!(
            builder.map_range(
                0x0001_0000_0000_0000,
                0x20_0000,
                PAGE_SIZE,
                PagePermissions::READ_ONLY
            ),
            Err(PagingError::NonCanonicalVirtualAddress)
        );
        assert_eq!(
            builder.map_range(0x20_0001, 0x20_0000, PAGE_SIZE, PagePermissions::READ_ONLY),
            Err(PagingError::UnalignedMapping)
        );
    }

    #[test]
    fn rejects_duplicate_leaf_mapping() {
        let mut memory = AlignedArena([0; 4096]);
        let mut builder = PageTableBuilder::new(&mut memory.0, 0x10_0000, true).unwrap();
        builder
            .map_range(0x20_0000, 0x20_0000, PAGE_SIZE, PagePermissions::READ_ONLY)
            .unwrap();
        assert_eq!(
            builder.map_range(0x20_0000, 0x30_0000, PAGE_SIZE, PagePermissions::READ_ONLY),
            Err(PagingError::MappingConflict)
        );
    }

    #[test]
    fn rejects_ranges_crossing_the_canonical_hole() {
        let mut memory = AlignedArena([0; 4096]);
        let mut builder = PageTableBuilder::new(&mut memory.0, 0x10_0000, true).unwrap();
        assert_eq!(
            builder.map_range(
                0x0000_7fff_ffff_f000,
                0x20_0000,
                0x2000,
                PagePermissions::READ_ONLY
            ),
            Err(PagingError::NonCanonicalVirtualAddress)
        );
    }
}
