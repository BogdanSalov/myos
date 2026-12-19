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

#ifndef SYSINFO_H
#define SYSINFO_H

/*
 * System information returned by the kernel to programs
 * (shared by the kernel and the C library of the programs)
 */

#include <types.h>

typedef struct {
    uint64_t uptime_ms;
    uint64_t idle_ms;           // time the CPU spent waiting (hlt)
    uint64_t mem_installed_kb;  // RAM reported by the firmware
    uint64_t mem_total_kb;      // RAM managed by the kernel (first 4GB)
    uint64_t mem_free_kb;
    uint64_t mem_kernel_kb;     // reserved for the kernel (first 8MB)
    uint64_t kernel_image_kb;
    uint64_t kernel_heap_kb;
    uint64_t kernel_heap_used_kb;
    uint64_t framebuffer_kb;    // back buffer of the screen
    uint32_t screen_width;
    uint32_t screen_height;
    uint32_t screen_bpp;        // 0: text mode
    uint32_t nproc;
    uint32_t page_size;
    uint32_t timer_hz;
} sysinfo_t;


#define PROC_INFO_STOPPED   0
#define PROC_INFO_RUNNING   1
#define PROC_INFO_NEW       2

typedef struct {
    int pid;
    int state;
    int kernel;                 // kernel thread (console, screen)
    int background;
    int killed;
    int open_files;
    char name[16];
    char cwd[128];
    uint64_t cpu_ms;            // time spent running (not waiting)
    uint64_t start_ms;          // uptime when it started
    uint64_t image_kb;
    uint64_t stack_kb;
    uint64_t heap_kb;
    uint64_t kernel_stack_kb;
    uint64_t mapped_kb;         // pages present in mmap areas (libraries, malloc'd blocks, shared memory)
    int ppid;                   // parent (the shell that started it, 1 = init)
    int foreground;             // reads the keyboard
    int pgid;                   // process group (the programs of a pipeline share it)
    int sid;                    // session (0: started by the kernel)
    int tty;                    // controlling terminal: tty slot (0-15 pts/N, 16 ttyS0), -1: none
    int threads;                // threads that haven't exited
    int active_threads;         // of them running or waiting for a CPU (not sleeping)
    int handles;                // open handles
    uint64_t user_ms, sys_ms;   // of cpu_ms: in the program, in the kernel (sampled)
    // Signals, bit sig - 1: pending (process + main thread), blocked by the
    // main thread, ignored (SIG_IGN), caught (a handler)
    uint64_t sig_pending, sig_blocked, sig_ignored, sig_caught;
} procinfo_t;

// Memory map from the firmware (types: 1 usable, 2 reserved, 3 ACPI, 4 ACPI NVS, 5 bad)
typedef struct {
    uint64_t base;
    uint64_t length;
    uint32_t type;
    uint32_t pad;
} memregion_t;

#endif
