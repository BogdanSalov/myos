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
; The UEFI loader enters in long mode with RDI holding the UBS root address.
bits 64
global loader
global boot_pml4
extern kmain
extern ubs_parse
extern get_boot_info

section .text
loader:
    ; UBS enters with RDI pointing to the handoff in the loader's mappings.
    cli
    cld
    mov rsp, boot_stack_top
    mov rbx, rdi
    call get_boot_info
    mov rsi, rax
    mov rdi, rbx
    call ubs_parse
    mov ebx, eax

    ; The ELF loader zeroes BSS, including all the unused page table entries.
    mov eax, boot_pdpt
    or eax, 3
    mov [boot_pml4], rax
    mov eax, boot_hhdm_pdpt
    or eax, 3
    mov [boot_pml4 + 256 * 8], rax

    xor ecx, ecx
.pdpt:
    mov eax, ecx
    shl eax, 12
    add eax, boot_pd
    or eax, 3
    mov [boot_hhdm_pdpt + rcx * 8], rax
    cmp ecx, 4
    jae .next
    mov [boot_pdpt + rcx * 8], rax
.next:
    inc ecx
    cmp ecx, 64
    jb .pdpt

    xor ecx, ecx
.pd:
    mov rax, rcx
    shl rax, 21
    or eax, 0x83
    mov [boot_pd + rcx * 8], rax
    inc ecx
    cmp ecx, 32768
    jb .pd

    mov eax, boot_pml4
    mov cr3, rax
    lgdt [rel boot_gdt_ptr]
    push 0x08
    lea rax, [rel .segments]
    push rax
    retfq
.segments:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov rax, cr4
    or eax, (1 << 9) | (1 << 10)
    mov cr4, rax
    mov rax, cr0
    and eax, ~(1 << 2 | 1 << 3)
    or eax, 1 << 1
    mov cr0, rax
    fninit
    mov edi, ebx
    call kmain
.halt:
    cli
    hlt
    jmp .halt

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
