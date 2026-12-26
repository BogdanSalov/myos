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

/*
 * object_query: what the kernel tells about its objects (shared/object_info.h), and
 * the system object, which stands for the machine as a whole. The topics are in
 * one table; the functions that fill the records are where the data is.
 */

#include <arch/x86_64/hal.h>
#include <arch/x86_64/percpu.h>
#include <arch/x86_64/timer.h>
#include <boot_info.h>
#include <drivers/acpi.h>
#include <drivers/block.h>
#include <drivers/random.h>
#include <drivers/usb.h>
#include <drivers/video.h>
#include <fs/vfs.h>
#include <kmsg.h>
#include <mm/kheap.h>
#include <mm/memory.h>
#include <mm/pagecache.h>
#include <mm/uaccess.h>
#include <proc/handle.h>
#include <proc/hobjects.h>
#include <proc/hwdev.h>
#include <proc/info.h>
#include <proc/mutex.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/subject.h>
#include <proc/task.h>
#include <shared/errno.h>
#include <shared/handle.h>

const char kernel_version[] = "MyOS x86_64 (built " __DATE__ " " __TIME__ ")";

extern uint8_t kernel_start[];
extern uint8_t kernel_end[];

/* ---- What belongs to no other file ---- */

static void system_info(info_buf_t *b) {
    mx_system_info_t *i = info_next(b);
    if(i == NULL)
        return;
    strncpy(i->version, kernel_version, sizeof(i->version) - 1);
    i->uptime_ms = get_total_ticks();
    i->idle_ms = get_idle_ticks();
    i->cpus = (uint32_t) cpu_online_count();
    i->page_size = PAGE_SIZE;
    i->processes = (uint32_t) get_nproc();
    i->threads = (uint32_t) get_nthreads();
}

void memory_info(info_buf_t *b) {
    mx_memory_info_t *i = info_next(b);
    if(i == NULL)
        return;
    boot_info_t *bi = get_boot_info();
    i->installed_kb = (uint64_t) bi->mem_lower + bi->mem_upper;
    i->total_kb = (uint64_t) get_max_blocks() * 4;
    i->free_kb = (uint64_t) (get_max_blocks() - get_used_blocks()) * 4;
    i->kernel_area_kb = KERNEL_SPACE_END / 1024;
    i->kernel_image_kb = (uint64_t) (kernel_end - kernel_start) / 1024;
    kheap_stats_t heap;
    kheap_stats(&heap);
    i->kernel_heap_kb = heap.total / 1024;
    i->kernel_heap_used_kb = heap.used / 1024;
    uint32_t w, h, bpp;
    uint64_t fb;
    video_get_info(&w, &h, &bpp, &fb);
    i->framebuffer_kb = fb / 1024;
    i->page_cache_kb = pagecache_pages() * (PAGE_SIZE / 1024);
}

static void memory_map(info_buf_t *b) {
    boot_info_t *bi = get_boot_info();
    for(uint32_t n = 0; n < bi->mmap_count; n++) {
        boot_mmap_entry_t *e = &bi->mmap[n];
        mx_memory_region_record_t *r = info_next(b);
        if(r == NULL)
            continue;
        r->base = ((uint64_t) e->addr_high << 32) | e->addr_low;
        r->length = ((uint64_t) e->len_high << 32) | e->len_low;
        r->type = e->type;
    }
}

static void display_info(info_buf_t *b) {
    mx_display_info_t *i = info_next(b);
    if(i == NULL)
        return;
    video_get_info(&i->width, &i->height, &i->bpp, &i->size);
    if(i->bpp) {
        i->pitch = get_boot_info()->fb_pitch;
        i->address = get_boot_info()->fb_addr;
        i->scale = (uint32_t) video_scale();
    }
}

static void log_text(info_buf_t *b) {
    b->count = (uint32_t) kmsg_size();
    uint32_t got = (uint32_t) kmsg_read((char *) b->rec, 0, b->cap);
    if(got > b->count)
        b->count = got;         // a message came in between
}

static int object_info(kobject_t *o, info_buf_t *b) {
    mx_object_info_t *i = info_next(b);
    if(i) {
        i->type = o->type;
        i->koid = o->koid;
        i->signals = kobj_signals(o);
        i->handle_count = (uint32_t) __atomic_load_n(&o->handles, __ATOMIC_ACQUIRE);
    }
    return 0;
}

/* ---- The topics ---- */

typedef struct {
    uint32_t topic;                                     // MX_INFO_*
    uint32_t type;                                      // of the object, 0: any
    int list;                                           // else exactly one record
    // One of these
    info_fill_t system;
    int (*object)(kobject_t *o, info_buf_t *b);
    int (*process)(process_t *p, info_buf_t *b);        // of a process that lives
} topic_t;

static const topic_t topics[] = {
    {MX_INFO_OBJECT, 0, .object = object_info},
    {MX_INFO_PROCESS, H_TYPE_PROCESS, .object = task_process_info},
    {MX_INFO_PROCESS_STATUS, H_TYPE_PROCESS, .process = process_status},
    {MX_INFO_PROCESS_THREADS, H_TYPE_PROCESS, .list = 1, .process = process_threads},
    {MX_INFO_PROCESS_HANDLES, H_TYPE_PROCESS, .list = 1, .process = process_handles},
    {MX_INFO_PROCESS_MAPS, H_TYPE_PROCESS, .list = 1, .process = process_maps},
    {MX_INFO_PROCESS_FILES, H_TYPE_PROCESS, .list = 1, .process = process_files},
    {MX_INFO_THREAD, H_TYPE_THREAD, .object = task_thread_info},
    {MX_INFO_SUBJECT, H_TYPE_SUBJECT, .object = subject_info},
    {MX_INFO_SURFACE, H_TYPE_SURFACE, .object = surface_info},
    {MX_INFO_DEVICE, H_TYPE_DEVICE, .object = device_info},
    {MX_INFO_SYSTEM, H_TYPE_SYSTEM, .system = system_info},
    {MX_INFO_MEMORY, H_TYPE_SYSTEM, .system = memory_info},
    {MX_INFO_MEMORY_MAP, H_TYPE_SYSTEM, .list = 1, .system = memory_map},
    {MX_INFO_DISPLAY, H_TYPE_SYSTEM, .system = display_info},
    {MX_INFO_CPUS, H_TYPE_SYSTEM, .list = 1, .system = sched_cpus_list},
    {MX_INFO_TIMER, H_TYPE_SYSTEM, .system = timer_info},
    {MX_INFO_INTERRUPTS, H_TYPE_SYSTEM, .list = 1, .system = interrupts_list},
    {MX_INFO_INTERRUPT_COUNTS, H_TYPE_SYSTEM, .list = 1, .system = interrupt_counts_list},
    {MX_INFO_RANDOM, H_TYPE_SYSTEM, .system = random_info},
    {MX_INFO_PROCESSES, H_TYPE_SYSTEM, .list = 1, .system = processes_list},
    {MX_INFO_OBJECTS, H_TYPE_SYSTEM, .list = 1, .system = kobj_list},
    {MX_INFO_OBJECT_STATS, H_TYPE_SYSTEM, .system = kobj_stats},
    {MX_INFO_MOUNTS, H_TYPE_SYSTEM, .list = 1, .system = vfs_mounts_list},
    {MX_INFO_DISKS, H_TYPE_SYSTEM, .list = 1, .system = disks_list},
    {MX_INFO_DISK_CACHE, H_TYPE_SYSTEM, .system = disk_cache_info},
    {MX_INFO_DEVICES, H_TYPE_SYSTEM, .list = 1, .system = devices_list},
    {MX_INFO_USB_DEVICES, H_TYPE_SYSTEM, .list = 1, .system = usb_devices_list},
    {MX_INFO_FIRMWARE_TABLES, H_TYPE_SYSTEM, .list = 1, .system = acpi_tables_list},
    {MX_INFO_LOG, H_TYPE_SYSTEM, .list = 1, .system = log_text},
};

static const topic_t *find_topic(uint32_t topic) {
    for(uint32_t i = 0; i < sizeof(topics) / sizeof(topics[0]); i++)
        if(topics[i].topic == topic)
            return &topics[i];
    return NULL;
}

/* ---- Collecting ---- */

static int fill(const topic_t *t, kobject_t *o, info_buf_t *b) {
    if(t->system) {
        t->system(b);
        return 0;
    }
    if(t->object)
        return t->object(o, b);
    process_t *p = task_process(o);
    if(p == NULL)
        return -EBADFD;
    int r = t->process(p, b);
    proc_put(p);
    return r;
}

// The first guess for a list: most need one pass
#define FIRST_CAP   64

static int collect(const topic_t *t, kobject_t *o, uint32_t max, info_buf_t *b) {
    b->size = MX_INFO_RECORD_SIZE(t->topic);
    b->cap = t->list ? FIRST_CAP : 1;
    while(1) {
        if(b->cap > max)
            b->cap = max;
        b->count = 0;
        b->rec = b->cap ? kmalloc((uint64_t) b->cap * b->size) : NULL;
        if(b->cap && b->rec == NULL)
            return -ENOMEM;
        int r = fill(t, o, b);
        if(r == 0 && (b->count <= b->cap || b->cap == max))
            return 0;
        kfree(b->rec);
        b->rec = NULL;
        if(r < 0)
            return r;
        b->cap = b->count + b->count / 8 + 8;   // it may grow meanwhile
    }
}

int info_collect(uint32_t topic, kobject_t *o, uint32_t max, info_buf_t *b) {
    const topic_t *t = find_topic(topic);
    return t ? collect(t, o, max, b) : -EINVAL;
}

int info_gather(info_fill_t fill_list, uint32_t size, uint32_t max, info_buf_t *b) {
    topic_t t = {.topic = size << 16, .list = 1, .system = fill_list};
    return collect(&t, NULL, max, b);
}

/* ---- The system object ---- */

static const kobject_ops_t system_ops = {
    .name = "system",
};

static kobject_t *system_object(void) {
    static kobject_t object;                    // never goes: the first reference stays
    static int made;
    static mutex_t lock = MUTEX_INIT;
    mutex_lock(&lock);
    if(!made) {
        kobj_init(&object, H_TYPE_SYSTEM, &system_ops, 0);
        made = 1;
    }
    mutex_unlock(&lock);
    return &object;
}

/* ---- System calls ---- */

uint64_t sys_system_open(void) {
    if(!subject_privileged(H_SUBJECT_PRIV_INSPECT))
        return (uint64_t) -EPERM;
    return (uint64_t) (int64_t) handle_create(get_cur_proc(), system_object(), H_RIGHTS_SYSTEM);
}

uint64_t sys_process_open(uint64_t system, uint64_t pid) {
    process_t *me = get_cur_proc();
    kobject_t *o;
    int r = handle_get(me, (int) system, H_TYPE_SYSTEM, H_RIGHT_READ, &o, NULL);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    kobj_put(o);
    process_t *p = proc_get((int) pid);
    if(p == NULL)
        return (uint64_t) -ENOENT;
    r = subject_controls(p) ? task_process_object((int) pid, &o) : -EACCES;
    proc_put(p);
    if(r == 0) {
        r = handle_create(me, o, H_RIGHTS_PROCESS);
        kobj_put(o);
    }
    return (uint64_t) (int64_t) r;
}

// The object a program asks about, referenced
static int query_object(const topic_t *t, int h, kobject_t **o, uint32_t *rights) {
    process_t *me = get_cur_proc();
    *rights = 0;
    if(h == H_INVALID && t->type == H_TYPE_PROCESS)
        return task_process_object(me->thread_list->pid, o);
    if(h == H_INVALID && t->type == H_TYPE_SUBJECT) {
        *o = subject_object(me);
        return 0;
    }
    return handle_get(me, h, t->type, t->type ? H_RIGHT_READ : 0, o, rights);
}

uint64_t sys_object_query(uint64_t h, uint64_t topic, uint64_t buf, uint64_t size, uint64_t counts) {
    const topic_t *t = find_topic((uint32_t) topic);
    if(t == NULL)
        return (uint64_t) -EINVAL;
    uint64_t room = size / MX_INFO_RECORD_SIZE(t->topic);
    uint32_t max = room < 0xFFFFFFFFULL ? (uint32_t) room : 0xFFFFFFFFU;
    if(!t->list && max == 0)
        return (uint64_t) -EMSGSIZE;
    kobject_t *o;
    uint32_t rights;
    int r = query_object(t, (int) h, &o, &rights);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    info_buf_t b;
    r = collect(t, o, t->list ? max : 1, &b);
    kobj_put(o);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    if(t->topic == MX_INFO_OBJECT)
        ((mx_object_info_t *) b.rec)->rights = rights;      // the handle's, not the object's
    uint32_t n[2] = {info_stored(&b), b.count};
    if((n[0] && copy_to_user((void *) buf, b.rec, (uint64_t) n[0] * b.size) < 0) ||
       (counts && copy_to_user((void *) counts, n, sizeof(n)) < 0))
        r = -EFAULT;
    kfree(b.rec);
    return (uint64_t) (int64_t) r;
}
