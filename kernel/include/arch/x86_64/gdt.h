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


#ifndef GDT_H
#define GDT_H

#include <types.h>

// Segment selectors
#define GDT_KERNEL_CODE 0x08
#define GDT_KERNEL_DATA 0x10
#define GDT_USER_CODE   0x18    // used with RPL 3: 0x1B
#define GDT_USER_DATA   0x20    // used with RPL 3: 0x23
#define GDT_TSS         0x28    // 16 bytes per CPU: CPU n at 0x28 + 16 * n

struct gdt_ptr {
    uint16_t limit;
    uint64_t base;
} __attribute__((__packed__));

void gdt_init();
void gdt_load();      // this CPU (APs: the table made by gdt_init)
void gdt_set_tss(int cpu, uint64_t base, uint32_t limit);

#endif
