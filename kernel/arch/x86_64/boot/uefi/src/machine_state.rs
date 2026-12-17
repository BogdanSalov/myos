//! Observational x86_64 machine-state capture for UBS entry validation.
//!
//! This module only reads architectural state. It does not normalize firmware
//! state or claim that the captured values are the values at the future kernel
//! entry point. The final transfer stub must capture/establish its own state.

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(C, packed)]
pub struct DescriptorTableRegister {
    pub limit: u16,
    pub base: u64,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct MachineStateSnapshot {
    pub cr0: u64,
    pub cr2: u64,
    pub cr3: u64,
    pub cr4: u64,
    pub efer: u64,
    pub rflags: u64,
    pub gdtr: DescriptorTableRegister,
    pub idtr: DescriptorTableRegister,
    pub cs: u16,
    pub ss: u16,
    pub ds: u16,
    pub es: u16,
    pub fs: u16,
    pub gs: u16,
    pub tr: u16,
    pub ldtr: u16,
    pub pat: u64,
    pub fs_base: u64,
    pub gs_base: u64,
    pub kernel_gs_base: u64,
    pub dr0: u64,
    pub dr1: u64,
    pub dr2: u64,
    pub dr3: u64,
    pub dr6: u64,
    pub dr7: u64,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum EntryStateError {
    InvalidCr0,
    InvalidCr4,
    InvalidEfer,
    InvalidRflags,
}

impl MachineStateSnapshot {
    /// Captures the currently executing processor state at CPL0.
    ///
    /// # Safety
    ///
    /// Privileged register reads require ring 0. The UEFI x64
    /// application entry environment satisfies this requirement.
    pub unsafe fn capture() -> Self {
        let (cr0, cr2, cr3, cr4, rflags): (u64, u64, u64, u64, u64);
        let (cs, ss, ds, es, fs, gs, tr, ldtr): (u16, u16, u16, u16, u16, u16, u16, u16);
        let (dr0, dr1, dr2, dr3, dr6, dr7): (u64, u64, u64, u64, u64, u64);
        let gdtr: DescriptorTableRegister;
        let idtr: DescriptorTableRegister;

        unsafe {
            core::arch::asm!("mov {}, cr0", out(reg) cr0, options(nomem, nostack, preserves_flags));
            core::arch::asm!("mov {}, cr2", out(reg) cr2, options(nomem, nostack, preserves_flags));
            core::arch::asm!("mov {}, cr3", out(reg) cr3, options(nomem, nostack, preserves_flags));
            core::arch::asm!("mov {}, cr4", out(reg) cr4, options(nomem, nostack, preserves_flags));
            core::arch::asm!("pushfq", "pop {}", out(reg) rflags, options(nomem));
            core::arch::asm!("mov {0:x}, cs", out(reg) cs, options(nomem, nostack, preserves_flags));
            core::arch::asm!("mov {0:x}, ss", out(reg) ss, options(nomem, nostack, preserves_flags));
            core::arch::asm!("mov {0:x}, ds", out(reg) ds, options(nomem, nostack, preserves_flags));
            core::arch::asm!("mov {0:x}, es", out(reg) es, options(nomem, nostack, preserves_flags));
            core::arch::asm!("mov {0:x}, fs", out(reg) fs, options(nomem, nostack, preserves_flags));
            core::arch::asm!("mov {0:x}, gs", out(reg) gs, options(nomem, nostack, preserves_flags));
            core::arch::asm!("str {0:x}", out(reg) tr, options(nomem, nostack, preserves_flags));
            core::arch::asm!("sldt {0:x}", out(reg) ldtr, options(nomem, nostack, preserves_flags));
            core::arch::asm!("mov {}, dr0", out(reg) dr0, options(nomem, nostack, preserves_flags));
            core::arch::asm!("mov {}, dr1", out(reg) dr1, options(nomem, nostack, preserves_flags));
            core::arch::asm!("mov {}, dr2", out(reg) dr2, options(nomem, nostack, preserves_flags));
            core::arch::asm!("mov {}, dr3", out(reg) dr3, options(nomem, nostack, preserves_flags));
            core::arch::asm!("mov {}, dr6", out(reg) dr6, options(nomem, nostack, preserves_flags));
            core::arch::asm!("mov {}, dr7", out(reg) dr7, options(nomem, nostack, preserves_flags));

            let mut gdtr_value = DescriptorTableRegister { limit: 0, base: 0 };
            let mut idtr_value = DescriptorTableRegister { limit: 0, base: 0 };
            core::arch::asm!("sgdt [{}]", in(reg) &mut gdtr_value, options(nostack, preserves_flags));
            core::arch::asm!("sidt [{}]", in(reg) &mut idtr_value, options(nostack, preserves_flags));
            gdtr = gdtr_value;
            idtr = idtr_value;
        }

        Self {
            cr0,
            cr2,
            cr3,
            cr4,
            efer: unsafe { read_msr(0xC000_0080) },
            rflags,
            gdtr,
            idtr,
            cs,
            ss,
            ds,
            es,
            fs,
            gs,
            tr,
            ldtr,
            pat: unsafe { read_msr(0x277) },
            fs_base: unsafe { read_msr(0xC000_0100) },
            gs_base: unsafe { read_msr(0xC000_0101) },
            kernel_gs_base: unsafe { read_msr(0xC000_0102) },
            dr0,
            dr1,
            dr2,
            dr3,
            dr6,
            dr7,
        }
    }

    pub const fn paging_enabled(&self) -> bool {
        self.cr0 & (1 << 31) != 0
    }
    pub const fn write_protect_enabled(&self) -> bool {
        self.cr0 & (1 << 16) != 0
    }
    pub const fn long_mode_active(&self) -> bool {
        self.efer & (1 << 10) != 0
    }
    pub const fn nx_enabled(&self) -> bool {
        self.efer & (1 << 11) != 0
    }
    pub const fn five_level_paging(&self) -> bool {
        self.cr4 & (1 << 12) != 0
    }

    /// Checks the mandatory architectural subset for the initial four-level
    /// long-mode CPL0 profile. Optional SMEP/SMAP/PCID state is validated by
    /// the profile encoder separately; this routine never changes registers.
    pub fn validate_four_level_entry_baseline(&self) -> Result<(), EntryStateError> {
        const CR0_REQUIRED: u64 = (1 << 0) | (1 << 1) | (1 << 4) | (1 << 5) | (1 << 16) | (1 << 31);
        const CR0_FORBIDDEN: u64 = 0xffff_ffff_6004_000c;
        const CR4_REQUIRED: u64 = (1 << 5) | (1 << 6); // PAE and MCE
        const CR4_ALLOWED: u64 = CR4_REQUIRED | (1 << 17) | (1 << 20) | (1 << 21); // PCIDE, SMEP, SMAP
        const EFER_REQUIRED: u64 = (1 << 8) | (1 << 10) | (1 << 11); // LME, LMA, NXE
        const EFER_ALLOWED: u64 = EFER_REQUIRED;
        if self.cr0 & CR0_REQUIRED != CR0_REQUIRED || self.cr0 & CR0_FORBIDDEN != 0 {
            return Err(EntryStateError::InvalidCr0);
        }
        if self.cr4 & CR4_REQUIRED != CR4_REQUIRED || self.cr4 & !CR4_ALLOWED != 0 {
            return Err(EntryStateError::InvalidCr4);
        }
        if self.efer & EFER_REQUIRED != EFER_REQUIRED || self.efer & !EFER_ALLOWED != 0 {
            return Err(EntryStateError::InvalidEfer);
        }
        if self.rflags != 0x2 {
            return Err(EntryStateError::InvalidRflags);
        }
        Ok(())
    }
}

unsafe fn read_msr(index: u32) -> u64 {
    let low: u32;
    let high: u32;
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

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn descriptor_register_has_architectural_size() {
        assert_eq!(core::mem::size_of::<DescriptorTableRegister>(), 10);
        assert_eq!(core::mem::align_of::<DescriptorTableRegister>(), 1);
    }

    #[test]
    fn decoded_helpers_use_architectural_bits() {
        let state = MachineStateSnapshot {
            cr0: (1 << 31) | (1 << 16) | (1 << 5) | (1 << 4) | (1 << 1) | 1,
            cr2: 0,
            cr3: 0,
            cr4: (1 << 12) | (1 << 6) | (1 << 5),
            efer: (1 << 8) | (1 << 10) | (1 << 11),
            rflags: 2,
            gdtr: DescriptorTableRegister { limit: 0, base: 0 },
            idtr: DescriptorTableRegister { limit: 0, base: 0 },
            cs: 8,
            ss: 0,
            ds: 0,
            es: 0,
            fs: 0,
            gs: 0,
            tr: 16,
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
        assert!(state.paging_enabled());
        assert!(state.write_protect_enabled());
        assert!(state.long_mode_active());
        assert!(state.nx_enabled());
        assert!(state.five_level_paging());
        assert_eq!(
            state.validate_four_level_entry_baseline(),
            Err(EntryStateError::InvalidCr4)
        );
    }
}
