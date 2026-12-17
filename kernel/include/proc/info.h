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

#endif
