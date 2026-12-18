;
; Start code of the other CPUs (application processors, APs), see kernel/arch/x86_64/smp.c
;
; The boot CPU copies this code to AP_TRAMPOLINE (0x8000, kernel/include/arch/x86_64/percpu.h) and
; sends INIT, SIPI, SIPI. An AP wakes up in 16 bit real mode at CS:IP = 0x0800:0000,
; switches to 32 bit protected mode, turns on paging with the kernel page tables
; (the same CR3 and EFER as the boot CPU) and long mode, and calls
;     ap_entry(cpu_t *cpu)     (kernel/arch/x86_64/smp.c)
; on its own kernel stack. The code runs at another address than it was linked at:
; every address below goes through T(), its address in the copy
;

global ap_trampoline_start
global ap_trampoline_end
global ap_trampoline_data

TRAMPOLINE      equ 0x8000
%define T(x)    (TRAMPOLINE + (x) - ap_trampoline_start)

; Copied, never run in place: read-only data of the kernel
section .rodata
align 16

bits 16
ap_trampoline_start:
    cli
    cld
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    o32 lgdt [T(tr_gdt_ptr)]
    mov eax, cr0
    or eax, 1                           ; protection on
    mov cr0, eax
    jmp dword 0x08:T(.pm32)

bits 32
.pm32:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    ; CR4.PAE, then the kernel page tables (below 4GB: the kernel bss)
    mov eax, cr4
    or eax, 1 << 5
    mov cr4, eax
    mov eax, [T(tr_cr3)]
    mov cr3, eax
    ; EFER of the boot CPU (LME and whatever else it uses)
    mov ecx, 0xC0000080
    mov eax, [T(tr_efer)]
    mov edx, [T(tr_efer) + 4]
    wrmsr
    ; Paging on: long mode becomes active
    mov eax, cr0
    or eax, (1 << 31) | 1
    mov cr0, eax
    jmp 0x18:T(.lm64)

bits 64
.lm64:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    xor eax, eax
    mov fs, ax
    mov gs, ax
    ; Read the local APIC's own ID before selecting a stack. Use the same
    ; APIC mode as the BSP so sparse and full-width x2APIC IDs match MADT.
    cmp dword [T(tr_x2apic)], 0
    je .xapic_id
    mov ecx, 0x1B                       ; IA32_APIC_BASE
    rdmsr
    test eax, 1 << 11
    jnz .enable_x2apic
    or eax, 1 << 11
    wrmsr
.enable_x2apic:
    test eax, 1 << 10
    jnz .read_x2apic_id
    or eax, 1 << 10
    wrmsr
.read_x2apic_id:
    mov ecx, 0x802                      ; x2APIC ID MSR
    rdmsr
    jmp .find_cpu
.xapic_id:
    mov eax, 1
    cpuid
    mov eax, ebx
    shr eax, 24
.find_cpu:
    mov rsi, [T(tr_cpus)]
    mov ecx, [T(tr_count)]
.next_cpu:
    test ecx, ecx
    jz .halt
    cmp eax, [rsi]
    je .found
    add rsi, 24                         ; sizeof(struct ap_start)
    dec ecx
    jmp .next_cpu
.found:
    mov rsp, [rsi + 8]
    test rsp, rsp
    jz .halt
    mov rdi, [rsi + 16]
    mov rax, [T(tr_entry)]
    xor ebp, ebp                        ; end of the frame chain (backtraces)
    push rbp                            ; return address 0, stack aligned like after a call
    jmp rax
.halt:
    hlt
    jmp .halt

align 8
tr_gdt:
    dq 0                                ; null
    dq 0x00CF9A000000FFFF               ; 0x08 32 bit code
    dq 0x00CF92000000FFFF               ; 0x10 data
    dq 0x00AF9A000000FFFF               ; 0x18 64 bit code
tr_gdt_end:

tr_gdt_ptr:
    dw tr_gdt_end - tr_gdt - 1
    dd T(tr_gdt)

; Shared immutable boot parameters (struct ap_boot in kernel/arch/x86_64/smp.c)
align 8
ap_trampoline_data:
tr_cr3:     dq 0
tr_efer:    dq 0
tr_entry:   dq 0
tr_cpus:    dq 0
tr_count:   dd 0
tr_x2apic:  dd 0
ap_trampoline_end:

section .note.GNU-stack noalloc noexec nowrite progbits
