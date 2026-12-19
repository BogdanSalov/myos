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

#ifndef PROC_INFO_H
#define PROC_INFO_H

#include <shared/sysinfo.h>

/*
 * System and process information, shared by the system calls (sysinfo, proclist)
 * and /proc
 */
void sysinfo_fill(sysinfo_t *s);
int proc_info_list(procinfo_t *out, int max);   // number of processes copied
int proc_info_get(int pid, procinfo_t *out);    // 1 if it exists

// One thread of a process, for /proc/<pid>/threads
enum { THREAD_INFO_RUNNING, THREAD_INFO_READY, THREAD_INFO_SLEEPING, THREAD_INFO_EXITED };
typedef struct {
    int tid;
    int state;                  // THREAD_INFO_*
    int cpu;                    // the CPU running it, else the one it ran on last
    const char *wait;           // sleeping: what for (waitq_reason: "futex", "pipe", "handles"...,
                                // "wait" when unnamed); else "-"
    int64_t timeout_ms;         // sleeping with a timeout: left, else -1
    uint64_t cpu_ms, user_ms, sys_ms;
    uint64_t nvcsw, nivcsw;     // switched out asleep / still ready
    uint64_t start_ms;
    uint64_t stack_kb;          // user stack mapped now
    uint64_t sig_pending, sig_blocked;
    uint64_t affinity;          // CPUs 0-63
    uint64_t tls;               // fs base
} thread_info_t;
// The threads of process pid (main first): their number, -1 if there's no such process
int proc_thread_info(int pid, thread_info_t *out, int max);

#endif
