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


#ifndef TSS_H
#define TSS_H

#include <types.h>

// 64 bit Task State Segment: only the stack pointers are used
typedef struct tss {
    uint32_t reserved0;
    uint64_t rsp0;          // kernel stack used when an interrupt comes from user mode
    uint64_t rsp1;
    uint64_t rsp2;
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap;
} __attribute__((__packed__)) tss_t;

void install_tss();
void install_tss_cpu(void *df_stack);
void set_rsp0(uint64_t rsp);

#endif
