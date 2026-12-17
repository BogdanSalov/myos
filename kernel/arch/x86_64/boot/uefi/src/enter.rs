//! The last CPU state changes and the non-returning jump to Auren.
use core::arch::{
    asm,
    x86_64::{__cpuid, __cpuid_count},
};
use veldan_uefi_x86_64::{descriptor_tables::AlignedIdt, machine_state::DescriptorTableRegister};

#[repr(C)]
pub struct Entry {
    pub gdt: DescriptorTableRegister,
    pub idt: DescriptorTableRegister,
    pub bridge_gdt: DescriptorTableRegister,
    pub incoming_idt: DescriptorTableRegister,
    pub bridge_idt: DescriptorTableRegister,
    pub cr0: u64,
    pub cr3: u64,
    pub cr4: u64,
    pub root: u64,
    pub stack: u64,
    pub rip: u64,
}

/// Keeps terminal exception gates valid while the active CS selector moves
/// from the firmware selector to UBS selector 8. Both temporary IDTs use
/// the current stack, so their gates do not require the final TR yet.
pub struct Bridge {
    gdt: [u64; 32],
    incoming_idt: AlignedIdt,
    bridge_idt: AlignedIdt,
}

impl Bridge {
    pub fn new(incoming_cs: u16, idt: AlignedIdt) -> Option<Self> {
        let index = usize::from(incoming_cs >> 3);
        if incoming_cs & 7 != 0 || index == 0 || index >= 32 {
            return None;
        }
        let mut bridge = Self {
            gdt: [0; 32],
            incoming_idt: idt,
            bridge_idt: idt,
        };
        let code = 0x00AF_9B00_0000_FFFF;
        bridge.gdt[index] = code;
        bridge.gdt[1] = code;
        for (incoming, next) in bridge
            .incoming_idt
            .0
            .iter_mut()
            .zip(&mut bridge.bridge_idt.0)
        {
            incoming[2..4].copy_from_slice(&incoming_cs.to_le_bytes());
            incoming[4] = 0;
            next[4] = 0;
        }
        Some(bridge)
    }

    pub fn registers(&self) -> [DescriptorTableRegister; 3] {
        let register = |base: *const u8, size: usize| DescriptorTableRegister {
            base: base as u64,
            limit: (size - 1) as u16,
        };
        [
            register(self.gdt.as_ptr().cast(), core::mem::size_of_val(&self.gdt)),
            register(
                self.incoming_idt.0.as_ptr().cast(),
                core::mem::size_of::<AlignedIdt>(),
            ),
            register(
                self.bridge_idt.0.as_ptr().cast(),
                core::mem::size_of::<AlignedIdt>(),
            ),
        ]
    }
}

fn read_msr(index: u32) -> u64 {
    let (low, high): (u32, u32);
    unsafe {
        asm!("rdmsr", in("ecx") index, out("eax") low, out("edx") high,
            options(nomem, nostack, preserves_flags));
    }
    (u64::from(high) << 32) | u64::from(low)
}

pub fn boot_apic_id() -> Option<u32> {
    let maximum = __cpuid(0).eax;
    if maximum < 1 {
        return None;
    }
    let basic = __cpuid(1);
    if basic.edx & (1 << 9) == 0 {
        return None;
    }
    for leaf in [0x1f, 0x0b] {
        if maximum >= leaf {
            let topology = __cpuid_count(leaf, 0);
            if topology.ecx & 0xff00 != 0 && topology.ebx & 0xffff != 0 {
                return Some(topology.edx);
            }
        }
    }
    let apic_base = read_msr(0x1b);
    if apic_base & (1 << 10) != 0 {
        u32::try_from(read_msr(0x802)).ok()
    } else {
        Some(basic.ebx >> 24)
    }
}

/// Reject states that require a separate mode transition or platform policy.
pub fn cpu_supported(cr4: u64) -> bool {
    let max = __cpuid(0).eax;
    let basic = __cpuid(1);
    if basic.edx & 0xc0 != 0xc0 || cr4 & ((1 << 12) | (1 << 23) | (1 << 32)) != 0 {
        return false;
    }
    if max >= 7 {
        let extended = __cpuid_count(7, 0);
        let cet = extended.ecx & (1 << 7) != 0 || extended.edx & (1 << 20) != 0;
        let pks = extended.ecx & (1 << 31) != 0;
        if cet && (read_msr(0x6a0) != 0 || read_msr(0x6a2) != 0) || pks && read_msr(0x6e1) != 0 {
            return false;
        }
    }
    if cr4 & (1 << 22) != 0 {
        let pkru: u32;
        unsafe {
            asm!("rdpkru", in("ecx") 0u32, out("eax") pkru, out("edx") _,
                options(nomem, nostack, preserves_flags));
        }
        if pkru != 0 {
            return false;
        }
    }
    true
}

pub fn diagnostic(bytes: &[u8]) {
    // The initial QEMU/OVMF target exposes a legacy COM1 UART.
    for &byte in bytes {
        for _ in 0..100_000 {
            let ready: u8;
            unsafe {
                asm!("in al, dx", in("dx") 0x3fdu16, out("al") ready, options(nomem, nostack, preserves_flags));
            }
            if ready & 0x20 != 0 {
                unsafe {
                    asm!("out dx, al", in("dx") 0x3f8u16, in("al") byte, options(nomem, nostack, preserves_flags));
                }
                break;
            }
        }
    }
}

pub fn fail(reason: &[u8]) -> ! {
    diagnostic(b"UBS: ");
    diagnostic(reason);
    diagnostic(b"\r\n");
    loop {
        unsafe {
            asm!("cli; hlt", options(nomem, nostack));
        }
    }
}

/// # Safety
///
/// Boot Services must already be exited. Both address spaces must map this
/// instruction sequence, the descriptor tables and handlers, and the active
/// stack. The final mappings must cover the handoff, kernel, and entry stack.
pub unsafe fn jump(entry: &Entry) -> ! {
    unsafe {
        asm!(
            "cli",
            "lidt [rsi + {incoming_idt}]",
            "lgdt [rsi + {bridge_gdt}]",
            "push 8",
            "lea rax, [rip + 2f]",
            "push rax",
            "retfq",
            "2:",
            "lidt [rsi + {bridge_idt}]",
            "lgdt [rsi + {gdt}]",
            "mov ax, 0x10",
            "ltr ax",
            "lidt [rsi + {idt}]",
            "xor eax, eax",
            "mov ss, ax",
            "mov ds, ax",
            "mov es, ax",
            "mov fs, ax",
            "mov gs, ax",
            "lldt ax",
            "mov dr7, rax",
            "mov dr0, rax",
            "mov dr1, rax",
            "mov dr2, rax",
            "mov dr3, rax",
            "mov eax, 0xffff0ff0",
            "mov dr6, rax",
            "xor eax, eax",
            "xor edx, edx",
            "mov ecx, 0xc0000100",
            "wrmsr",
            "inc ecx",
            "wrmsr",
            "inc ecx",
            "wrmsr",
            "mov ecx, 0xc0000080",
            "rdmsr",
            "and eax, 0xd00",
            "xor edx, edx",
            "wrmsr",
            "mov rax, [rsi + {cr4}]",
            "mov cr4, rax",
            "mov rax, [rsi + {cr0}]",
            "mov cr0, rax",
            "mov rax, [rsi + {cr3}]",
            "mov cr3, rax",
            "mov rdi, [rsi + {root}]",
            "mov rax, [rsi + {rip}]",
            "mov rsp, [rsi + {stack}]",
            "push 2",
            "popfq",
            "jmp rax",
            in("rsi") entry,
            gdt = const core::mem::offset_of!(Entry, gdt),
            idt = const core::mem::offset_of!(Entry, idt),
            bridge_gdt = const core::mem::offset_of!(Entry, bridge_gdt),
            incoming_idt = const core::mem::offset_of!(Entry, incoming_idt),
            bridge_idt = const core::mem::offset_of!(Entry, bridge_idt),
            cr0 = const core::mem::offset_of!(Entry, cr0),
            cr3 = const core::mem::offset_of!(Entry, cr3),
            cr4 = const core::mem::offset_of!(Entry, cr4),
            root = const core::mem::offset_of!(Entry, root),
            rip = const core::mem::offset_of!(Entry, rip),
            stack = const core::mem::offset_of!(Entry, stack),
            options(noreturn),
        );
    }
}
