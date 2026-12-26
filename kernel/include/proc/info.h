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

#include <proc/kobject.h>
#include <shared/object_info.h>
#include <shared/string.h>

/*
 * What the kernel tells about its objects (shared/object_info.h). The code that
 * has the data gives it as records, whoever asks: the system call object_query
 * copies them to the program, /proc prints them (kernel/fs/procfs.c). kernel/proc/info.c
 * knows which function has which topic.
 *
 * Such a function calls info_next for every record there is, also when the
 * buffer is full (NULL then): the count says how large it has to be. It is called
 * again with more room then. info_next only counts: right under a spinlock too.
 */
typedef struct info_buf {
    uint8_t *rec;               // kernel memory
    uint32_t size;              // of a record
    uint32_t cap;               // records there is room for
    uint32_t count;             // records there are: the first cap of them are in rec
} info_buf_t;

typedef void (*info_fill_t)(info_buf_t *b);

// Room for one more record, zeroed, or NULL
static inline void *info_next(info_buf_t *b) {
    if(b->count >= b->cap) {
        b->count++;
        return NULL;
    }
    void *r = b->rec + (uint64_t) b->count++ * b->size;
    memset(r, 0, b->size);
    return r;
}

// Of the records in b, how many are there to read
static inline uint32_t info_stored(const info_buf_t *b) {
    return b->count < b->cap ? b->count : b->cap;
}

/*
 * The records of a topic about object o (NULL for the system's topics), at most max
 * of them: 0 and b, whose rec is the caller's (kfree). -EBADFD: a process that
 * doesn't live, -ENOMEM
 */
int info_collect(uint32_t topic, kobject_t *o, uint32_t max, info_buf_t *b);
// The same for a list that is no topic (kernel/net): records of size bytes from fill
int info_gather(info_fill_t fill, uint32_t size, uint32_t max, info_buf_t *b);

// The kernel's name and when it was built
extern const char kernel_version[];
void memory_info(info_buf_t *b);

uint64_t sys_object_query(uint64_t h, uint64_t topic, uint64_t buf, uint64_t size, uint64_t counts);
uint64_t sys_system_open(void);
uint64_t sys_process_open(uint64_t system, uint64_t pid);

#endif
