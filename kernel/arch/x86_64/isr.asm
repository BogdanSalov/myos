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
; Interrupt entry points (x86_64)
;
; Every vector has a small stub that pushes the error code (0 when the CPU doesn't
; push one) and the vector number, then jumps to isr_common, which saves all the
; general purpose registers and calls
;     uint64_t isr_dispatch(struct regs *r)
; isr_dispatch returns the stack pointer to restore: the scheduler returns the
; saved stack of another thread to switch task. The frame layout is struct regs
; in include/hal/idt.h.
;
; GS: in the kernel the GS base is the cpu_t of the CPU (kernel/arch/x86_64/percpu.c), in a
; program it is the program's. Coming from user mode (CS RPL 3) and going back to
; it, swapgs exchanges the two. NMI, double fault and machine check can also come
; in the kernel between swapgs and iretq (or before the swapgs of an entry), with
; the program's GS: for them the GS base MSR decides (a program's GS base is
; always 0: no FSGSBASE, no system call sets it) and the error code slot (always
; 0 for these vectors) remembers the swap for the way out. After a task switch isr_after_switch marks the
; previous thread as not running (its stack is not used any more).
;

bits 64

extern isr_dispatch
extern isr_after_switch
global isr_stub_table
global isr_enter_frame
global syscall_entry

section .text

%assign i 0
%rep 256
isr_stub_%[i]:
  ; Vectors where the CPU pushes an error code
  %if i = 8 || (i >= 10 && i <= 14) || i = 17 || i = 21 || i = 29 || i = 30
    push qword %[i]
  %else
    push qword 0
    push qword %[i]
  %endif
    jmp isr_common
%assign i i+1
%endrep

%define MSR_GS_BASE 0xC0000101

; ZF set if the frame at rsp (vector, error code, CPU frame) is NMI, #DF or #MC
%macro is_paranoid 0
    cmp qword [rsp], 2
    je %%done
    cmp qword [rsp], 8
    je %%done
    cmp qword [rsp], 18
%%done:
%endmacro

isr_common:
    is_paranoid
    je .paranoid
    test qword [rsp + 24], 3    ; CS of the interrupted code (after vector and error code)
    jz .from_kernel
    swapgs
    jmp .from_kernel
.paranoid:
    push rax
    push rcx
    push rdx
    mov ecx, MSR_GS_BASE
    rdmsr
    or eax, edx                 ; 0: the program's GS base
    pop rdx
    pop rcx
    pop rax
    jnz .from_kernel
    swapgs
    mov qword [rsp + 8], 1      ; swap back on the way out
.from_kernel:
    push rax
    push rbx
    push rcx
    push rdx
    push rsi
    push rdi
    push rbp
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15

    cld
    mov rdi, rsp                ; struct regs *
    call isr_dispatch
    mov rsp, rax                ; same frame, or another thread's one
    call isr_after_switch

isr_restore:
    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rbp
    pop rdi
    pop rsi
    pop rdx
    pop rcx
    pop rbx
    pop rax
    is_paranoid
    je .paranoid_out
    test qword [rsp + 24], 3    ; back to a program: its GS
    jz .to_kernel
    swapgs
    jmp .to_kernel
.paranoid_out:
    cmp qword [rsp + 8], 1      ; swapped on the way in
    jne .to_kernel
    swapgs
.to_kernel:
    add rsp, 16                 ; vector number and error code
    iretq

;
; System calls: the syscall instruction (MSR LSTAR, kernel/arch/x86_64/syscall.c syscall_init_cpu)
; jumps here in ring 0 with rcx = the program's rip, r11 = its rflags, IF/TF/DF
; cleared (MSR FMASK), and the program's rsp and GS. The entry swaps GS, keeps
; rsp in the cpu_t, takes the thread's kernel stack (cpu_t.syscall_rsp = TSS rsp0)
; and builds the same frame as an interrupt from user mode with vector 0x72
; (struct regs: rip = rcx, rflags = r11, the user cs/ss), then goes on like
; isr_common. The way back is isr_restore: swapgs + iretq, so fork, execve,
; signals and sigreturn may change any register of the frame.
; NMI and #MC can arrive before rsp is switched: they have IST stacks (kernel/arch/x86_64/tss.c).
;
%define CPU_SYSCALL_RSP 8       ; cpu_t.syscall_rsp (include/hal/percpu.h)
%define CPU_USER_RSP    16      ; cpu_t.user_rsp
%define USER_CS         0x1B    ; GDT_USER_CODE | 3
%define USER_SS         0x23    ; GDT_USER_DATA | 3
%define SYSCALL_VECTOR  0x72

syscall_entry:
    swapgs
    mov [gs:CPU_USER_RSP], rsp
    mov rsp, [gs:CPU_SYSCALL_RSP]
    push qword USER_SS
    push qword [gs:CPU_USER_RSP]
    push r11                    ; rflags
    push qword USER_CS
    push rcx                    ; rip
    push qword 0                ; error code
    push qword SYSCALL_VECTOR
    jmp isr_common.from_kernel  ; GS is swapped already

; void isr_enter_frame(uint64_t rsp)
; Starts running a thread from a frame built with the same layout (first task switch)
isr_enter_frame:
    mov rsp, rdi
    jmp isr_restore

section .rodata
align 8
isr_stub_table:
%assign i 0
%rep 256
    dq isr_stub_%[i]
%assign i i+1
%endrep

; No executable stack needed
section .note.GNU-stack noalloc noexec nowrite progbits
