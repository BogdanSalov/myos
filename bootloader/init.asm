;
;  Copyright 2016 Davide Pianca
;
;  Licensed under the Apache License, Version 2.0 (the "License");
;  you may not use this file except in compliance with the License.
;  You may obtain a copy of the License at
;
;      http://www.apache.org/licenses/LICENSE-2.0
;
;  Unless required by applicable law or agreed to in writing, software
;  distributed under the License is distributed on an "AS IS" BASIS,
;  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
;  See the License for the specific language governing permissions and
;  limitations under the License.
;

;
; Kernel entry point (x86_64)
;
; GRUB (BIOS or UEFI) loads the kernel with `multiboot2` and jumps here in 32 bit
; protected mode, paging off, eax = Multiboot2 magic, ebx = boot information address.
; This stub checks the CPU, builds the boot page tables, enables long mode and calls
;     kmain(uint32_t magic, uintptr_t mbi)   (rdi, rsi)
;
; Boot page tables (they stay the kernel's page tables, see mm/vmm.c):
;   0x0000000000000000 - 0x00000000FFFFFFFF  identity map of the first 4GB (2MB pages)
;   0xFFFF800000000000 - 0xFFFF8000FFFFFFFF  same 4GB again ("direct map" of physical memory)
;

global loader
global boot_pml4
global boot_pdpt
global boot_hhdm_pdpt
global boot_pd
extern kmain

; Multiboot2 header (GRUB: `multiboot2 /boot/kernel.bin`)
MB2_MAGIC       equ 0xE85250D6
MB2_ARCH        equ 0                   ; i386: GRUB jumps in 32 bit protected mode
MB2_LENGTH      equ mb2_header_end - mb2_header_start
MB2_CHECKSUM    equ -(MB2_MAGIC + MB2_ARCH + MB2_LENGTH)

section .mbheader
align 8

mb2_header_start:
    dd MB2_MAGIC
    dd MB2_ARCH
    dd MB2_LENGTH
    dd MB2_CHECKSUM & 0xFFFFFFFF

    ; Framebuffer tag: 0x0 = no preferred size, GRUB picks the mode ("auto": the
    ; native resolution of the monitor from EDID with UEFI GOP and VBE), 32 bits per
    ; pixel if possible. grub.cfg can force a mode with gfxpayload.
    ; Optional (flags = 1): without graphics GRUB boots anyway (BIOS: text mode)
align 8
    dw 5                                ; type: framebuffer
    dw 1                                ; flags: optional
    dd 20                               ; size
    dd 0                                ; width: any
    dd 0                                ; height: any
    dd 32                               ; depth

    ; End tag
align 8
    dw 0
    dw 0
    dd 8
mb2_header_end:

KERNEL_CS   equ 0x08
KERNEL_DS   equ 0x10

section .text
bits 32

loader:
    cli
    mov esp, boot_stack_top
    ; Keep the Multiboot2 values for kmain (they become rdi and rsi)
    mov edi, eax
    mov esi, ebx

    ; Long mode available? (CPUID 0x80000001, EDX bit 29)
    mov eax, 0x80000000
    cpuid
    cmp eax, 0x80000001
    jb no_long_mode
    mov eax, 0x80000001
    cpuid
    test edx, 1 << 29
    jz no_long_mode

    ; Clear PML4, both PDPTs and all 64 page directories (67 pages).
    push edi
    mov edi, boot_pml4
    mov ecx, (4096 * 67) / 4
    xor eax, eax
    rep stosd
    pop edi

    ; Separate identity and HHDM roots: identity covers 4GB, HHDM covers 64GB.
    mov eax, boot_pdpt
    or eax, 0x3                         ; present, writable
    mov [boot_pml4], eax
    mov eax, boot_hhdm_pdpt
    or eax, 0x3
    mov [boot_pml4 + 256 * 8], eax

    ; 64 PDPT entries -> 64 page directories (1GB each).
    ; The identity map uses only the first four entries (4GB).
    xor ecx, ecx
.pdpt_loop:
    mov eax, ecx
    shl eax, 12
    add eax, boot_pd
    or eax, 0x3
    mov [boot_hhdm_pdpt + ecx * 8], eax
    cmp ecx, 4
    jae .pdpt_next
    mov [boot_pdpt + ecx * 8], eax
.pdpt_next:
    inc ecx
    cmp ecx, 64
    jne .pdpt_loop

    ; 32768 x 2MB pages = 64GB in the HHDM.
    xor ecx, ecx
.pd_loop:
    mov eax, ecx
    shl eax, 21
    or eax, 0x83                        ; present, writable, 2MB page
    mov [boot_pd + ecx * 8], eax
    ; The physical address is 64-bit: bits above 4GB go in the high dword.
    mov eax, ecx
    shr eax, 11
    mov [boot_pd + ecx * 8 + 4], eax
    inc ecx
    cmp ecx, 32768
    jne .pd_loop

    ; CR3 = PML4
    mov eax, boot_pml4
    mov cr3, eax

    ; CR4: PAE (bit 5), OSFXSR (bit 9), OSXMMEXCPT (bit 10)
    mov eax, cr4
    or eax, (1 << 4) | (1 << 5) | (1 << 9) | (1 << 10)
    mov cr4, eax

    ; EFER.LME (MSR 0xC0000080, bit 8)
    mov ecx, 0xC0000080
    rdmsr
    or eax, 1 << 8
    wrmsr

    ; CR0: paging (bit 31), monitor coprocessor (bit 1), no FPU emulation (bit 2 off)
    mov eax, cr0
    and eax, ~(1 << 2)
    or eax, (1 << 31) | (1 << 1)
    mov cr0, eax

    ; 64 bit code segment and jump into long mode
    lgdt [boot_gdt_ptr]
    jmp KERNEL_CS:long_mode_start

no_long_mode:
    ; Only visible with BIOS text mode
    mov dword [0xB8000], 0x4F4E4F4E     ; "NN" (no 64 bit CPU)
.hang:
    hlt
    jmp .hang

bits 64
long_mode_start:
    mov ax, KERNEL_DS
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov rsp, boot_stack_top

    ; The upper halves of rdi and rsi are undefined after the mode switch
    mov edi, edi
    mov esi, esi

    ; FPU/SSE in a known state
    fninit

    call kmain

.hang:
    cli
    hlt
    jmp .hang

section .rodata
align 8
boot_gdt:
    dq 0                                ; null
    dq 0x00AF9A000000FFFF               ; 0x08 kernel code, 64 bit
    dq 0x00CF92000000FFFF               ; 0x10 kernel data
boot_gdt_end:

boot_gdt_ptr:
    dw boot_gdt_end - boot_gdt - 1
    dq boot_gdt

section .bss
align 4096
boot_pml4:
    resb 4096
boot_pdpt:
    resb 4096
boot_hhdm_pdpt:
    resb 4096
boot_pd:
    resb 4096 * 64
boot_stack:
    resb 16384
boot_stack_top:

; No executable stack needed
section .note.GNU-stack noalloc noexec nowrite progbits
