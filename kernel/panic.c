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


#include <drivers/audio.h>
#include <drivers/io.h>
#include <drivers/video.h>
#include <panic.h>
#include <ksyms.h>
#include <kmsg.h>
#include <shared/string.h>
#include <stdarg.h>
#include <arch/x86_64/percpu.h>

extern char kernel_start[], kernel_text_end[];

const char *ksym_lookup(uint64_t addr, uint64_t *off) {
    int lo = 0, hi = ksyms_count - 1, found = -1;
    if(addr < (uint64_t) kernel_start || addr >= (uint64_t) kernel_text_end)
        return NULL;
    while(lo <= hi) {
        int mid = (lo + hi) / 2;
        if(ksyms[mid].addr <= addr) {
            found = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    if(found < 0)
        return NULL;
    *off = addr - ksyms[found].addr;
    return ksyms[found].name;
}

static void print_frame(uint64_t addr) {
    uint64_t off = 0;
    const char *name = ksym_lookup(addr, &off);
    if(name)
        printk(KERN_EMERG "  0x%lx  %s+0x%lx\n", addr, name, off);
    else
        printk(KERN_EMERG "  0x%lx\n", addr);
}

// Can the stack frame be read? (kernel area or the higher half direct map)
static int frame_ok(uint64_t rbp) {
    if(rbp & 7)
        return 0;
    return (rbp >= 0x1000 && rbp < 0x800000) || rbp >= 0xFFFF800000000000ULL;
}

void backtrace(uint64_t rip, uint64_t rbp) {
    printk(KERN_EMERG "Call chain:\n");
    print_frame(rip);
    for(int depth = 0; depth < 20 && frame_ok(rbp); depth++) {
        uint64_t ret = ((uint64_t *) rbp)[1];
        uint64_t next = ((uint64_t *) rbp)[0];
        if(ret < (uint64_t) kernel_start || ret >= (uint64_t) kernel_text_end)
            break;      // user code, or the end of the chain
        print_frame(ret - 1);   // inside the call instruction
        if(next <= rbp)
            break;      // the stack grows down: callers are above
        rbp = next;
    }
}

// The CPU that panicked (-1: none). It prints without taking locks
volatile int panic_cpu = -1;

static void __attribute__((noreturn)) panic_stop(uint64_t rip, uint64_t rbp, const char *fmt, va_list args) {
    char msg[256];
    disable_int();
    // Only one CPU reports: another one that panics too just stops
    int me = this_cpu_safe()->id;
    int expected = -1;
    if(!__atomic_compare_exchange_n(&panic_cpu, &expected, me, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST) &&
       expected != me) {
        while(1)
            asm volatile("cli; hlt");
    }
    smp_stop_others();
    vsnprintf(msg, sizeof(msg), (char *) fmt, args);
    console_loglevel = 7;
    printk(KERN_EMERG "\nKERNEL PANIC: %s\n", msg);
    backtrace(rip, rbp);
    printk(KERN_EMERG "System halted\n");
    // Over the program that had the screen
    earlycon_panic();
    beep();
    while(1)
        asm volatile("cli; hlt");
}

void panic(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    uint64_t rbp;
    asm volatile("movq %%rbp, %0" : "=r" (rbp));
    panic_stop((uint64_t) __builtin_return_address(0), ((uint64_t *) rbp)[0], fmt, args);
}

void panic_at(uint64_t rip, uint64_t rbp, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    panic_stop(rip, rbp, fmt, args);
}
