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

#ifndef CPU_H
#define CPU_H

#include <types.h>

char *get_cpu_vendor();

/* Fail closed if the CPU does not advertise RDRAND or it repeatedly fails. */
int cpu_random_bytes(void *buffer, size_t length);

// Model specific registers
#define MSR_FS_BASE     0xC0000100      // the base of %fs: the thread pointer of programs (TLS)

static inline void msr_write(uint32_t msr, uint64_t v) {
    asm volatile("wrmsr" : : "c" (msr), "a" ((uint32_t) v), "d" ((uint32_t) (v >> 32)));
}

// Running in a virtual machine: CPUID leaf 1, ECX bit 31 (set by every hypervisor)
static inline int cpu_hypervisor() {
    uint32_t a, b, c, d;
    asm volatile("cpuid" : "=a" (a), "=b" (b), "=c" (c), "=d" (d) : "a" (1), "c" (0));
    return (c >> 31) & 1;
}

static inline uint64_t msr_read(uint32_t msr) {
    uint32_t lo, hi;
    asm volatile("rdmsr" : "=a" (lo), "=d" (hi) : "c" (msr));
    return ((uint64_t) hi << 32) | lo;
}

#endif

