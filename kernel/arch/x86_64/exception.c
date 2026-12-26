/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */


#include <arch/x86_64/hal.h>
#include <arch/x86_64/exception.h>
#include <panic.h>
#include <drivers/video.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <mm/kstack.h>
#include <proc/signal.h>
#include <mm/mmap.h>
#include <mm/paging.h>
#include <arch/x86_64/percpu.h>

static const char *exception_names[32] = {
    "Division by zero", "Debug", "NMI", "Breakpoint", "Overflow", "Bound range exceeded",
    "Invalid opcode", "Device not available", "Double fault", "Coprocessor segment overrun",
    "Invalid TSS", "Segment not present", "Stack fault", "General protection fault",
    "Page fault", "Reserved", "FPU error", "Alignment check", "Machine check", "SIMD FPU error",
    "Virtualization exception", "Control protection exception", "Reserved", "Reserved",
    "Reserved", "Reserved", "Reserved", "Reserved", "Hypervisor injection exception",
    "VMM communication exception", "Security exception", "Reserved"
};

extern volatile int panic_cpu;

void exception_handler(struct regs *r) {
    int user = (r->cs & 3) == 3;
    
    // A fault while this CPU is already reporting a panic: stop here (the first
    // report is on the screen; going on would only fault again, forever)
    if(panic_cpu >= 0 && panic_cpu == this_cpu_safe()->id)
        while(1)
            asm volatile("cli; hlt");
    // While the kernel boots (no scheduler, maybe no memory managers yet) there are
    // no processes, stacks or mappings to fix up: straight to the report
    if(!user && !sched_on)
        goto report;

    // Write to a copy-on-write page (after fork): the page is copied, try again
    // (also when the kernel writes into it for the program in a system call)
    if(r->int_no == 14 && (r->error & 3) == 3 && get_cr2() < USER_SPACE_END &&
       vmm_cow_fault(get_page_directory(), get_cr2()))
        return;
    // Page not present in the room of the user stack: the stack grows, try again
    // (also when the kernel touches it for the program in a system call)
    if(r->int_no == 14 && !(r->error & 1) && get_cr2() < USER_SPACE_END &&
       proc_stack_fault(get_page_directory(), get_cr2()))
        return;
    // First touch of an mmap page, or a write to a page of an object that is
    // still read only: mapped now, try again
    if(r->int_no == 14 && get_cr2() < USER_SPACE_END &&
       (!(r->error & 1) || ((r->error & 2) && get_cr2() >= MMAP_BASE)) &&
       mmap_fault(get_page_directory(), get_cr2(), (r->error & 2) != 0))
        return;
    /*
     * A fault in the actual copy_{to,from}_user instruction range is an
     * invalid user buffer, not a fatal kernel bug. After the cases above: the
     * buffer was checked, but a fork in another thread may have made its page
     * copy-on-write since. Restrict the fixup to that range so an unrelated interrupt-handler fault cannot consume it.
     */
    if(!user && r->int_no == 14) {
        uintptr_t rip = (uintptr_t) r->rip;
        uintptr_t start = this_cpu_read(uaccess_start);
        uintptr_t end = this_cpu_read(uaccess_end);
        uintptr_t fixup = this_cpu_read(uaccess_fixup);
        if(fixup && start && end > start && rip >= start && rip < end &&
           get_cr2() >= USER_SPACE_START && get_cr2() < USER_SPACE_END) {
            this_cpu_write(uaccess_fixup, 0);
            this_cpu_write(uaccess_start, 0);
            this_cpu_write(uaccess_end, 0);
            if(vmm_smap_active())
                asm volatile("clac" ::: "memory");
            r->rflags &= ~(1ULL << 18);  // do not restore AC from the fault frame
            r->rip = fixup;
            return;
        }
    }
    
    // A program error is a signal: the program may catch it
    int sig = 0;
    if(user) {
        switch(r->int_no) {
            case 0: case 16: case 19:   sig = SIGFPE; break;    // division, x87, SSE
            case 6:                     sig = SIGILL; break;
            case 3:                     sig = SIGTRAP; break;
            default:                    sig = SIGSEGV; break;
        }
        if(proc_fault_signal(r, sig))
            return;     // continues in the handler
    }
    if(user && r->int_no == 14 && proc_stack_overflow(get_cr2())) {
        printk(KERN_INFO "\n%s: stack overflow (more than 8MB of stack)\n", get_cur_proc()->name);
        end_proc(1);
    }
    
    // Kernel stack overflow: a page fault in the guard pages below a kernel stack
    // (a double fault when the CPU couldn't even save the page fault frame)
    if(!user && (r->int_no == 8 || r->int_no == 14) &&
       (kstack_is_guard(get_cr2()) || kstack_is_guard(r->rsp))) {
        process_t *p = get_cur_proc();
        panic_at(r->rip, r->rbp, "kernel stack overflow in %s (address 0x%lx)",
                 p ? p->name : "?", get_cr2());
    }
    
report:
    // A kernel fault is shown on the screen whatever the log level
    if(!user)
        console_loglevel = 7;
    printk(KERN_INFO "\n%s (exception %d, error code 0x%lx) in %s mode\n",
                  exception_names[r->int_no & 31], (int) r->int_no, r->error, user ? "user" : "kernel");
    if(r->int_no == 14)
        printk(KERN_INFO "Address: 0x%lx\n", get_cr2());
    printk(KERN_INFO "rip: 0x%lx rsp: 0x%lx rflags: 0x%lx\n", r->rip, r->rsp, r->rflags);
    printk(KERN_INFO "rax: 0x%lx rbx: 0x%lx rcx: 0x%lx rdx: 0x%lx\n", r->rax, r->rbx, r->rcx, r->rdx);
    printk(KERN_INFO "rsi: 0x%lx rdi: 0x%lx rbp: 0x%lx\n", r->rsi, r->rdi, r->rbp);
    
    if(!user) {
        // An exception in the kernel: don't try to continue
        panic_at(r->rip, r->rbp, "%s in the kernel", exception_names[r->int_no & 31]);
    }
    
    // In user mode only the program is terminated
    end_proc(1);
}
