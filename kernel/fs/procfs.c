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
 * procfs: what the kernel tells about itself as text files, mounted on /proc, for
 * programs that were not written for MyOS (its own ask with object_query)
 *
 *  /proc/<name>        the machine (root_files)
 *  /proc/<pid>/<name>  a process (pid_files); /proc/self: the one that reads it
 *  /proc/net/<name>    the network stack (kernel/net/netinit.c)
 *
 * The generators print the records of kernel/include/proc/info.h, the same
 * object_query gives, and need the same rights. Only what the drivers of disks and
 * USB controllers say about their hardware exists as text alone.
 *
 * The text of a file is made when it is opened (a snapshot): reading it in small
 * parts gives consistent values. The files are read only and their size is 0
 * until they are opened (like on Linux); fsize of an open file is the real size.
 *
 * Adding a file: write a generator and add it to root_files or pid_files.
 */

#include <arch/x86_64/fpu.h>
#include <drivers/ahci.h>
#include <drivers/nvme.h>
#include <drivers/usb.h>
#include <fs/procfs.h>
#include <fs/textbuf.h>
#include <fs/vfs.h>
#include <mm/kheap.h>
#include <net/net.h>
#include <proc/info.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/subject.h>
#include <proc/task.h>
#include <shared/errno.h>
#include <shared/string.h>

typedef textbuf_t text_t;
#define put tb_printf
#define put_kb tb_kb
#define UL(x)   ((unsigned long) (x))

/* ------------------------------------------------------------------------- */
/* The machine                                                               */
/* ------------------------------------------------------------------------- */

// Every record of a topic; b->rec is the caller's (kfree)
static int all(uint32_t topic, kobject_t *o, info_buf_t *b) {
    return info_collect(topic, o, 0xFFFFFFFFu, b);
}

// for(each(mx_disk_record_t, d, b)): the records of b, which all() filled
#define each(type, x, b)    type *x = (type *) (b).rec; x < (type *) (b).rec + info_stored(&(b)); x++

static int gen_version(text_t *t, kobject_t *o) {
    (void) o;
    put(t, "%s\n", kernel_version);
    return 0;
}

// "seconds since boot" "seconds the CPU waited", like Linux
static int gen_uptime(text_t *t, kobject_t *o) {
    info_buf_t b;
    int r = all(MX_INFO_SYSTEM, o, &b);
    if(r < 0)
        return r;
    mx_system_info_t *s = (mx_system_info_t *) b.rec;
    put(t, "%lu.%02lu %lu.%02lu\n", UL(s->uptime_ms / 1000), UL(s->uptime_ms % 1000 / 10),
        UL(s->idle_ms / 1000), UL(s->idle_ms % 1000 / 10));
    kfree(b.rec);
    return 0;
}

static int gen_meminfo(text_t *t, kobject_t *o) {
    info_buf_t b;
    int r = all(MX_INFO_MEMORY, o, &b);
    if(r < 0)
        return r;
    mx_memory_info_t *m = (mx_memory_info_t *) b.rec;
    put_kb(t, "MemInstalled", m->installed_kb);
    put_kb(t, "MemTotal", m->total_kb);
    put_kb(t, "MemFree", m->free_kb);
    put_kb(t, "MemUsed", m->total_kb - m->free_kb);
    put_kb(t, "KernelArea", m->kernel_area_kb);
    put_kb(t, "KernelImage", m->kernel_image_kb);
    put_kb(t, "KernelHeap", m->kernel_heap_kb);
    put_kb(t, "KernelHeapUsed", m->kernel_heap_used_kb);
    put_kb(t, "Framebuffer", m->framebuffer_kb);
    put_kb(t, "PageCache", m->page_cache_kb);
    put(t, "PageSize:       %10u B\n", (uint32_t) PAGE_SIZE);
    kfree(b.rec);
    return 0;
}

static int gen_video(text_t *t, kobject_t *o) {
    info_buf_t b;
    int r = all(MX_INFO_DISPLAY, o, &b);
    if(r < 0)
        return r;
    mx_display_info_t *d = (mx_display_info_t *) b.rec;
    put(t, "Mode:           %s\n", d->bpp ? "graphics" : "text");
    put(t, "Width:          %u\n", d->width);
    put(t, "Height:         %u\n", d->height);
    put(t, "Bpp:            %u\n", d->bpp);
    if(d->bpp) {
        put(t, "Pitch:          %u\n", d->pitch);
        put(t, "Address:        0x%lx\n", UL(d->address));
        put(t, "Scale:          %u\n", d->scale);
        put(t, "Framebuffer:    %lu kB\n", UL(d->size / 1024));
    }
    kfree(b.rec);
    return 0;
}

// base length type name (hexadecimal)
static int gen_memmap(text_t *t, kobject_t *o) {
    static const char *names[] = {"other", "usable", "reserved", "acpi", "acpi-nvs", "bad"};
    info_buf_t b;
    int r = all(MX_INFO_MEMORY_MAP, o, &b);
    if(r < 0)
        return r;
    for(each(mx_memory_region_record_t, m, b))
        put(t, "%016lx %016lx %u %s\n", UL(m->base), UL(m->length), m->type, names[m->type < 6 ? m->type : 0]);
    kfree(b.rec);
    return 0;
}

// source path type rw|ro
static int gen_mounts(text_t *t, kobject_t *o) {
    info_buf_t b;
    int r = all(MX_INFO_MOUNTS, o, &b);
    if(r < 0)
        return r;
    for(each(mx_mount_record_t, m, b))
        put(t, "%s %s %s %s\n", m->source, m->path, m->type, (m->flags & MX_MOUNT_READ_ONLY) ? "ro" : "rw");
    kfree(b.rec);
    return 0;
}

// The kernel log (dmesg): "<level>[seconds] message" lines
static int gen_kmsg(text_t *t, kobject_t *o) {
    info_buf_t b;
    int r = all(MX_INFO_LOG, o, &b);
    if(r < 0)
        return r;
    tb_append(t, (char *) b.rec, info_stored(&b));
    kfree(b.rec);
    return 0;
}

static void cpuid(uint32_t leaf, uint32_t *r) {
    asm volatile("cpuid" : "=a" (r[0]), "=b" (r[1]), "=c" (r[2]), "=d" (r[3]) : "a" (leaf), "c" (0));
}

static const struct {
    int reg;        // 2 ecx, 3 edx of leaf 1; 4 ecx, 5 edx of leaf 0x80000001; 1 ebx of leaf 7
    int bit;
    char *name;
} cpu_flags[] = {
    {3, 0, "fpu"}, {3, 4, "tsc"}, {3, 5, "msr"}, {3, 6, "pae"}, {3, 8, "cx8"}, {3, 9, "apic"},
    {3, 13, "pge"}, {3, 15, "cmov"}, {3, 16, "pat"}, {3, 19, "clflush"}, {3, 23, "mmx"},
    {3, 24, "fxsr"}, {3, 25, "sse"}, {3, 26, "sse2"}, {3, 28, "ht"},
    {2, 0, "sse3"}, {2, 1, "pclmulqdq"}, {2, 9, "ssse3"}, {2, 12, "fma"}, {2, 13, "cx16"},
    {2, 19, "sse4_1"}, {2, 20, "sse4_2"}, {2, 21, "x2apic"}, {2, 22, "movbe"}, {2, 23, "popcnt"},
    {2, 25, "aes"}, {2, 26, "xsave"}, {2, 28, "avx"}, {2, 29, "f16c"}, {2, 30, "rdrand"},
    {2, 31, "hypervisor"},
    {5, 11, "syscall"}, {5, 20, "nx"}, {5, 26, "pdpe1gb"}, {5, 27, "rdtscp"}, {5, 29, "lm"},
    {4, 0, "lahf_lm"}, {4, 5, "abm"},
    {1, 3, "bmi1"}, {1, 5, "avx2"}, {1, 8, "bmi2"}, {1, 9, "erms"}, {1, 18, "rdseed"},
    {1, 19, "adx"}, {1, 29, "sha_ni"},
};

// What CPUID says (read on the CPU of the reader: all the CPUs are the same model)
static void cpu_identity(text_t *t) {
    uint32_t r[4], l1[4], l7[4] = {0, 0, 0, 0}, e1[4] = {0, 0, 0, 0};
    char vendor[13];
    cpuid(0, r);
    memcpy(vendor, &r[1], 4);
    memcpy(vendor + 4, &r[3], 4);
    memcpy(vendor + 8, &r[2], 4);
    vendor[12] = 0;
    uint32_t max_leaf = r[0];
    cpuid(1, l1);
    if(max_leaf >= 7)
        cpuid(7, l7);
    if(!fpu_avx) {      // the kernel doesn't keep the ymm registers: no use for programs
        l1[2] &= ~((1u << 12) | (1u << 28) | (1u << 29));   // FMA, AVX, F16C
        l7[1] &= ~(1u << 5);                                // AVX2
    }

    uint32_t ext[4];
    cpuid(0x80000000, ext);
    uint32_t max_ext = ext[0];
    char brand[49];
    brand[0] = 0;
    if(max_ext >= 0x80000004) {
        for(int i = 0; i < 3; i++) {
            cpuid(0x80000002 + i, r);
            memcpy(brand + i * 16, r, 16);
        }
        brand[48] = 0;
    }
    if(max_ext >= 0x80000001)
        cpuid(0x80000001, e1);
    char *b = brand;
    while(*b == ' ')
        b++;

    uint32_t family = (l1[0] >> 8) & 0xF;
    uint32_t model = (l1[0] >> 4) & 0xF;
    if(family == 0xF)
        family += (l1[0] >> 20) & 0xFF;
    if(family == 0x6 || family >= 0xF)
        model |= ((l1[0] >> 16) & 0xF) << 4;

    put(t, "vendor_id:      %s\n", vendor);
    put(t, "model name:     %s\n", *b ? b : "unknown");
    put(t, "cpu family:     %u\n", family);
    put(t, "model:          %u\n", model);
    put(t, "stepping:       %u\n", l1[0] & 0xF);
    put(t, "logical cpus:   %u\n", (l1[3] & (1 << 28)) ? (l1[1] >> 16) & 0xFF : 1);
    if(max_ext >= 0x80000008) {
        cpuid(0x80000008, ext);
        put(t, "address sizes:  %u bits physical, %u bits virtual\n", ext[0] & 0xFF, (ext[0] >> 8) & 0xFF);
    }
    put(t, "flags:         ");
    uint32_t regs[6] = {0, l7[1], l1[2], l1[3], e1[2], e1[3]};
    for(uint32_t i = 0; i < sizeof(cpu_flags) / sizeof(cpu_flags[0]); i++)
        if(regs[cpu_flags[i].reg] & (1u << cpu_flags[i].bit))
            put(t, " %s", cpu_flags[i].name);
    put(t, "\n");
}

/**
 * One entry per running CPU (like Linux): number, APIC ids and topology, then
 * the model. Entries are separated by an empty line
 */
static int gen_cpuinfo(text_t *t, kobject_t *o) {
    info_buf_t b;
    int r = all(MX_INFO_CPUS, o, &b);
    if(r < 0)
        return r;
    int first = 1;
    for(each(mx_cpu_record_t, c, b)) {
        if(!(c->flags & MX_CPU_ONLINE))
            continue;
        if(!first)
            put(t, "\n");
        first = 0;
        put(t, "processor:      %u\n", c->id);
        put(t, "apicid:         %u\n", c->apic_id);
        put(t, "x2apicid:       %u\n", c->x2apic_id);
        put(t, "physical id:    %u\n", c->package_id);
        put(t, "core id:        %u\n", c->core_id);
        put(t, "thread id:      %u\n", c->smt_id);
        put(t, "core threads:   %u\n", c->smt_threads);
        cpu_identity(t);
    }
    kfree(b.rec);
    return 0;
}

static void put_size(char *out, int len, uint64_t bytes) {
    uint64_t mb = bytes >> 20;
    if(bytes == 0)
        strcpy(out, "?");
    else if(mb >= 10240)
        snprintf(out, len, "%lu GB", UL(mb / 1024));
    else if(mb > 0)
        snprintf(out, len, "%lu MB", UL(mb));
    else
        snprintf(out, len, "%lu KB", UL(bytes / 1024));
}

// Disks: name, driver, size, filesystem, model; then the controllers
static int gen_disks(text_t *t, kobject_t *o) {
    info_buf_t b;
    int r = all(MX_INFO_DISKS, o, &b);
    if(r < 0)
        return r;
    put(t, "Name    Driver  Size        Sector  Filesystem  Model\n");
    for(each(mx_disk_record_t, d, b)) {
        char size[16];
        put_size(size, sizeof(size), d->size);
        put(t, "%-7s %-7s %-11s %-7u %-11s %s\n", d->name, d->driver, size, d->sector_size,
            d->filesystem[0] ? d->filesystem : "-", d->model);
    }
    kfree(b.rec);
    r = all(MX_INFO_DISK_CACHE, o, &b);
    if(r < 0)
        return r;
    mx_disk_cache_info_t *c = (mx_disk_cache_info_t *) b.rec;
    uint64_t total = c->hits + c->misses;
    put(t, "(* in a partition)\n");
    put(t, "\nSector cache: %u of %u sectors used, %lu hits, %lu misses (%lu%%), %lu reads and %lu writes to the drivers\n",
        c->used, c->sectors, UL(c->hits), UL(c->misses), UL(total ? c->hits * 100 / total : 0), UL(c->reads),
        UL(c->writes));
    kfree(b.rec);
    ahci_text(t);
    nvme_text(t);
    usb_storage_text(t);
    return 0;
}

// USB controllers, ports and devices
static int gen_usb(text_t *t, kobject_t *o) {
    (void) o;
    usb_text(t);
    return 0;
}

static void put_clock(text_t *t, const mx_timer_info_t *i) {
    put(t, "Clock source:    %s, %lu Hz, resolution %u ns\n", i->clock_source, UL(i->clock_hz), i->resolution_ns);
    put(t, "Monotonic:       %lu ns\n", UL(i->monotonic_ns));
    put(t, "Realtime:        %lu.%09lu s since 1970\n", UL(i->realtime_ns / 1000000000), UL(i->realtime_ns % 1000000000));
    put(t, "TSC:             %lu Hz (%s), %s, deadline mode %s, %s\n", UL(i->tsc_hz), i->tsc_from,
        (i->flags & MX_TIMER_TSC_INVARIANT) ? "invariant" : "not invariant",
        (i->flags & MX_TIMER_TSC_DEADLINE) ? "supported" : "not supported",
        (i->flags & MX_TIMER_TSC_IN_STEP) ? "CPUs in step" : "CPUs NOT in step");
    if(i->flags & MX_TIMER_TSC_ADJUST)
        put(t, "TSC adjust:      %ld\n", (long) i->tsc_adjust);
    if(i->hpet_hz == 0)
        put(t, "HPET:            none\n");
    else
        put(t, "HPET:            %lu Hz, %d bit counter, %u comparators, vendor 0x%04x\n", UL(i->hpet_hz),
            (i->flags & MX_TIMER_HPET_64BIT) ? 64 : 32, i->hpet_comparators, i->hpet_vendor);
    if(i->nmi_comparator >= 0)
        put(t, "HPET watchdog:   comparator %d, GSI %u (NMI), %s\n", i->nmi_comparator, i->nmi_gsi,
            (i->flags & MX_TIMER_NMI_PERIODIC) ? "periodic" : "one-shot");
    if(i->pm_timer_port)
        put(t, "PM timer:        port 0x%x, %u bit\n", i->pm_timer_port, i->pm_timer_bits);
    put(t, "Event timer:     %s\n", i->event_timer);
    if(i->lapic_hz)
        put(t, "Local APIC timer: %lu Hz\n", UL(i->lapic_hz));
    put(t, "IPI self test:   %s\n", (i->flags & MX_TIMER_IPI_OK) ? "ok" :
        (i->flags & MX_TIMER_LOCAL_APIC) ? "failed" : "no local APIC");
    put(t, "Watchdog:        %s, %lu NMIs\n", (i->flags & MX_TIMER_WATCHDOG) ? "on" : "off", UL(i->nmis));
}

// Clock source, event timers, CPUs, watchdog
static int gen_timer(text_t *t, kobject_t *o) {
    info_buf_t b;
    int r = all(MX_INFO_TIMER, o, &b);
    if(r < 0)
        return r;
    put_clock(t, (mx_timer_info_t *) b.rec);
    kfree(b.rec);
    r = all(MX_INFO_CPUS, o, &b);
    if(r < 0)
        return r;
    uint32_t online = 0;
    for(each(mx_cpu_record_t, c, b))
        online += (c->flags & MX_CPU_ONLINE) != 0;
    put(t, "CPUs:            %u known, %u running\n", info_stored(&b), online);
    for(each(mx_cpu_record_t, c, b)) {
        if(!(c->flags & MX_CPU_ONLINE)) {
            put(t, "CPU %u:           APIC id %u, not started\n", c->id, c->apic_id);
            continue;
        }
        put(t, "CPU %u:           APIC id %u, %lu timer interrupts, %lu interrupts, idle %lu ms", c->id, c->apic_id,
            UL(c->timer_interrupts), UL(c->interrupts), UL(c->idle_ms));
        if(c->next_event_us)
            put(t, ", next event in %lu us", UL(c->next_event_us));
        put(t, "\n                 package %u, core %u, thread %u%s\n", c->package_id, c->core_id, c->smt_id,
            c->smt_threads > 1 ? " (hyper-threading)" : "");
        if(c->tsc_sync != MX_TSC_NOT_MEASURED)
            put(t, "                 TSC %s (adjusted by %ld, skew %ld, round trip %lu cycles)\n",
                c->tsc_sync == MX_TSC_IN_STEP ? "in step" : c->tsc_sync == MX_TSC_ADJUSTED ? "moved into step" :
                "NOT in step", (long) c->tsc_adjusted, (long) c->tsc_skew, UL(c->tsc_round_trip));
        put(t, "                 running %s, preempt count %d, spinlocks held %d\n", c->running[0] ? c->running : "-",
            c->preempt_count, c->locks_held);
    }
    kfree(b.rec);
    return 0;
}

// Entropy pool and CRNG (kernel/drivers/random/random.c)
static int gen_random(text_t *t, kobject_t *o) {
    info_buf_t b;
    int r = all(MX_INFO_RANDOM, o, &b);
    if(r < 0)
        return r;
    mx_random_info_t *i = (mx_random_info_t *) b.rec;
    put(t, "Ready:          %s", (i->flags & MX_RANDOM_READY) ? "yes" : "no");
    if(i->flags & MX_RANDOM_READY)
        put(t, " (%s, %lu ms after boot)", i->ready_by, UL(i->ready_ms));
    put(t, "\nPool bits:      %u of %u credited\n", i->pool_bits, i->pool_size_bits);
    put(t, "CPU generator:  %s%s%s\n", (i->flags & MX_RANDOM_RDSEED) ? "RDSEED " : "",
        (i->flags & MX_RANDOM_RDRAND) ? "RDRAND" : "none", (i->flags & MX_RANDOM_CPU_TRUSTED) ? "" : " (not trusted)");
    put(t, "CPU words:      %lu at boot\n", UL(i->cpu_words));
    put(t, "Jitter:         %lu samples, %lu bits\n", UL(i->jitter_samples), UL(i->jitter_bits));
    put(t, "Interrupts:     %lu fast pool dumps\n", UL(i->interrupt_dumps));
    put(t, "Input events:   %lu\n", UL(i->input_events));
    put(t, "Device bytes:   %lu\n", UL(i->device_bytes));
    put(t, "User bytes:     %lu\n", UL(i->user_bytes));
    put(t, "Reseeds:        %lu (last %lu ms ago), %lu extractions\n", UL(i->reseeds), UL(i->reseeded_ago_ms),
        UL(i->extractions));
    kfree(b.rec);
    return 0;
}

// Interrupts by vector: a column per CPU (counted by the CPU that took the
// interrupt) and the CPU a device interrupt is sent to now
static int gen_interrupts(text_t *t, kobject_t *o) {
    info_buf_t cpus, counts, b;
    cpus.rec = counts.rec = b.rec = NULL;
    int r = all(MX_INFO_CPUS, o, &cpus);
    if(r == 0)
        r = all(MX_INFO_INTERRUPT_COUNTS, o, &counts);
    if(r == 0)
        r = all(MX_INFO_INTERRUPTS, o, &b);
    if(r == 0) {
        put(t, "Vector  Total       ");
        for(each(mx_cpu_record_t, c, cpus))
            if(c->flags & MX_CPU_ONLINE)
                put(t, " CPU%-7u", c->id);
        put(t, " To   Source\n");
        for(each(mx_interrupt_record_t, v, b)) {
            put(t, "0x%02x    %-12lu", v->vector, UL(v->count));
            for(each(mx_cpu_record_t, c, cpus)) {
                uint64_t n = 0;
                for(each(mx_interrupt_count_record_t, x, counts))
                    if(x->vector == v->vector && x->cpu == c->id)
                        n = x->count;
                if(c->flags & MX_CPU_ONLINE)
                    put(t, " %-10lu", UL(n));
            }
            if(v->target_cpu >= 0)
                put(t, " %-4d", v->target_cpu);
            else
                put(t, " -   ");
            put(t, " %s\n", v->name);
        }
    }
    kfree(b.rec);
    kfree(counts.rec);
    kfree(cpus.rec);
    return r;
}

// The run queue of each CPU
static int gen_sched(text_t *t, kobject_t *o) {
    info_buf_t b;
    int r = all(MX_INFO_CPUS, o, &b);
    if(r < 0)
        return r;
    put(t, "CPU  Running          Queued  Load  Switches    Wakeups     Pulled   Pushed   IdleMs\n");
    for(each(mx_cpu_record_t, c, b))
        if(c->flags & MX_CPU_SCHEDULING)
            put(t, "%-4u %-16s %-7u %-5u %-11lu %-11lu %-8lu %-8lu %lu\n", c->id, c->running[0] ? c->running : "-",
                c->queued, c->load, UL(c->switches), UL(c->wakeups), UL(c->pulled), UL(c->pushed), UL(c->idle_ms));
    kfree(b.rec);
    r = all(MX_INFO_SYSTEM, o, &b);
    if(r < 0)
        return r;
    mx_system_info_t *s = (mx_system_info_t *) b.rec;
    put(t, "Threads: %u, processes: %u\n", s->threads, s->processes);
    kfree(b.rec);
    return 0;
}

static void put_peer(char *out, int len, uint64_t koid) {
    if(koid)
        snprintf(out, len, "%lu", UL(koid));
    else
        strcpy(out, "-");
}

// Kernel objects: counts per type, then every live one
static int gen_kobjects(text_t *t, kobject_t *o) {
    info_buf_t b;
    int r = all(MX_INFO_OBJECT_STATS, o, &b);
    if(r < 0)
        return r;
    mx_object_stats_t *s = (mx_object_stats_t *) b.rec;
    put(t, "Type     Live    Created\n");
    for(uint32_t i = 1; i < MX_OBJ_TYPE_COUNT; i++)
        put(t, "%-8s %-7u %lu\n", kobj_type_name(i), s->live[i], UL(s->created[i]));
    put(t, "total    %u\n\n", s->total);
    kfree(b.rec);
    r = all(MX_INFO_OBJECTS, o, &b);
    if(r < 0)
        return r;
    put(t, "Koid     Type     Refs  Handles Signals    Peer     Info\n");
    for(each(mx_object_record_t, x, b)) {
        char peer[24];
        put_peer(peer, sizeof(peer), x->peer_koid);
        put(t, "%-8lu %-8s %-5u %-7u 0x%08x %-8s %s\n", UL(x->koid), kobj_type_name(x->type), x->ref_count,
            x->handle_count, x->signals, peer, x->info);
    }
    kfree(b.rec);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* A process (o: its object)                                                 */
/* ------------------------------------------------------------------------- */

static int gen_status(text_t *t, kobject_t *o) {
    info_buf_t b;
    int r = all(MX_INFO_PROCESS_STATUS, o, &b);
    if(r < 0)
        return r;
    mx_process_record_t *p = (mx_process_record_t *) b.rec;
    put(t, "Name:           %s\n", p->name);
    put(t, "Pid:            %d\n", p->pid);
    put(t, "PPid:           %d\n", p->ppid);
    put(t, "Pgid:           %d\n", p->pgid);
    put(t, "State:          %s\n", p->state == MX_PROCESS_STOPPED ? "stopped" :
        (p->flags & MX_PROCESS_KILLED) ? "killed" : p->state == MX_PROCESS_NEW ? "new" : "running");
    put(t, "Type:           %s\n", (p->flags & MX_PROCESS_KERNEL) ? "kernel" :
        (p->flags & MX_PROCESS_BACKGROUND) ? "background" : "program");
    put(t, "Foreground:     %d\n", (p->flags & MX_PROCESS_FOREGROUND) != 0);
    put(t, "Cwd:            %s\n", p->cwd);
    put(t, "Files:          %u\n", p->files);
    put(t, "CpuMs:          %lu\n", UL(p->cpu_ms));
    put(t, "Cpu:            %d\n", p->cpu);        // runs on, or ran on last
    put(t, "StartMs:        %lu\n", UL(p->start_ms));
    put_kb(t, "Image", p->image_kb);
    put_kb(t, "Stack", p->stack_kb);
    put_kb(t, "Heap", p->heap_kb);
    put_kb(t, "Mapped", p->mapped_kb);
    put_kb(t, "KernelStack", p->kernel_stack_kb);
    put(t, "Sid:            %d\n", p->sid);
    if(p->tty == MX_TTY_NONE)
        put(t, "Tty:            -\n");
    else if(p->tty == MX_TTY_SERIAL)
        put(t, "Tty:            ttyS0\n");
    else
        put(t, "Tty:            pts/%d\n", p->tty);
    put(t, "Threads:        %u\n", p->threads);
    put(t, "ThreadsActive:  %u\n", p->active_threads);     // running or ready
    put(t, "Handles:        %u\n", p->handles);
    put(t, "UserMs:         %lu\n", UL(p->user_ms));
    put(t, "SysMs:          %lu\n", UL(p->sys_ms));
    put(t, "Subject:        %lu %lx %s\n", UL(p->subject_koid), UL(p->subject_badge), p->subject_name);
    // Linux names and layout: 16 hex digits, bit sig - 1
    put(t, "SigPnd:         %016lx\n", UL(p->sig_pending));
    put(t, "SigBlk:         %016lx\n", UL(p->sig_blocked));
    put(t, "SigIgn:         %016lx\n", UL(p->sig_ignored));
    put(t, "SigCgt:         %016lx\n", UL(p->sig_caught));
    kfree(b.rec);
    return 0;
}

static int gen_cwd(text_t *t, kobject_t *o) {
    info_buf_t b;
    int r = all(MX_INFO_PROCESS_STATUS, o, &b);
    if(r < 0)
        return r;
    mx_process_record_t *p = (mx_process_record_t *) b.rec;
    put(t, "%s\n", p->cwd);
    kfree(b.rec);
    return 0;
}

// One line per thread, main first
static int gen_threads(text_t *t, kobject_t *o) {
    static const char *states[] = {"running", "ready", "sleeping", "exited"};
    info_buf_t b;
    int r = all(MX_INFO_PROCESS_THREADS, o, &b);
    if(r < 0)
        return r;
    put(t, "Tid      State     Cpu  Wait     Timeout  CpuMs      UserMs     SysMs      "
           "Vcsw       Ivcsw      StartMs    StackKb  SigPnd           SigBlk           "
           "Affinity         Tls\n");
    for(each(mx_thread_record_t, x, b)) {
        char timeout[24];
        if(x->timeout_ms < 0)
            strcpy(timeout, "-");
        else
            snprintf(timeout, sizeof(timeout), "%ld", (long) x->timeout_ms);
        put(t, "%-8d %-9s %-4d %-8s %-8s %-10lu %-10lu %-10lu %-10lu %-10lu %-10lu %-8lu %016lx %016lx %016lx %lx\n",
            x->tid, states[x->state], x->cpu, x->wait, timeout, UL(x->cpu_ms), UL(x->user_ms), UL(x->sys_ms),
            UL(x->voluntary_switches), UL(x->involuntary_switches), UL(x->start_ms), UL(x->stack_kb),
            UL(x->sig_pending), UL(x->sig_blocked), UL(x->affinity), UL(x->tls));
    }
    kfree(b.rec);
    return 0;
}

// One line per open file: "fd mode filesystem inode"
static int gen_fd(text_t *t, kobject_t *o) {
    info_buf_t b;
    int r = all(MX_INFO_PROCESS_FILES, o, &b);
    if(r < 0)
        return r;
    for(each(mx_file_record_t, f, b))
        put(t, "%d %s%s %s %lu\n", f->fd, (f->mode & MX_FILE_READ) ? "r" : "-", (f->mode & MX_FILE_WRITE) ? "w" : "-",
            f->fs, UL(f->ino));
    kfree(b.rec);
    return 0;
}

// Memory mappings: start-end rights shared/private offset filesystem inode
static int gen_maps(text_t *t, kobject_t *o) {
    info_buf_t b;
    int r = all(MX_INFO_PROCESS_MAPS, o, &b);
    if(r < 0)
        return r;
    for(each(mx_map_record_t, a, b))
        put(t, "%016lx-%016lx %c%c%c%c %08lx %s %lu\n", UL(a->start), UL(a->end), (a->prot & 1) ? 'r' : '-',
            (a->prot & 2) ? 'w' : '-', (a->prot & 4) ? 'x' : '-', (a->flags & MX_MAP_SHARED) ? 's' : 'p',
            UL(a->offset), (a->flags & MX_MAP_DEVICE) ? "device" : a->fs[0] ? a->fs : "anon", UL(a->ino));
    kfree(b.rec);
    return 0;
}

static int gen_handles(text_t *t, kobject_t *o) {
    info_buf_t b;
    int r = all(MX_INFO_PROCESS_HANDLES, o, &b);
    if(r < 0)
        return r;
    put(t, "Handle   Type     Koid     Rights   Signals    Handles Peer     Info\n");
    for(each(mx_handle_record_t, h, b)) {
        // A letter per right, H_RIGHT_READ first
        char rights[] = "rwmdtWsk", peer[24];
        for(int i = 0; rights[i]; i++)
            if(!(h->rights & (1u << i)))
                rights[i] = '-';
        put_peer(peer, sizeof(peer), h->peer_koid);
        put(t, "%-8d %-8s %-8lu %s 0x%08x %-7u %-8s %s\n", h->handle, kobj_type_name(h->type), UL(h->koid), rights,
            h->signals, h->handle_count, peer, h->info);
    }
    kfree(b.rec);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Files                                                                     */
/* ------------------------------------------------------------------------- */

// o: the process, NULL for the files of the machine. 0 or -errno
typedef int (*gen_t)(text_t *t, kobject_t *o);

typedef struct {
    char *name;
    gen_t gen;
} pfile_t;

static const pfile_t root_files[] = {
    {"version", gen_version},
    {"uptime", gen_uptime},
    {"meminfo", gen_meminfo},
    {"cpuinfo", gen_cpuinfo},
    {"video", gen_video},
    {"memmap", gen_memmap},
    {"mounts", gen_mounts},
    {"disks", gen_disks},
    {"usb", gen_usb},
    {"kmsg", gen_kmsg},
    {"timer", gen_timer},
    {"interrupts", gen_interrupts},
    {"random", gen_random},
    {"sched", gen_sched},
    {"kobjects", gen_kobjects},
};
#define N_ROOT ((int) (sizeof(root_files) / sizeof(root_files[0])))

static const pfile_t pid_files[] = {
    {"status", gen_status},
    {"cwd", gen_cwd},
    {"fd", gen_fd},
    {"maps", gen_maps},
    {"handles", gen_handles},
    {"threads", gen_threads},
};
#define N_PID ((int) (sizeof(pid_files) / sizeof(pid_files[0])))

// The text of a file, longer than any of them needs to be
#define TEXT_MAX    (16u << 20)

/* ------------------------------------------------------------------------- */
/* Vnodes                                                                    */
/* ------------------------------------------------------------------------- */

#define P_ROOT      0
#define P_FILE      1   // /proc/<name>
#define P_PIDDIR    2   // /proc/<pid>
#define P_PIDFILE   3   // /proc/<pid>/<name>
#define P_NETDIR    4   // /proc/net
#define P_NETFILE   5   // /proc/net/<name>

typedef struct {
    int kind;
    int pid;
    int index;          // in root_files, pid_files or the files of the network stack
} pnode_t;

typedef struct {
    uint32_t len;
    char data[];
} snapshot_t;

static const vnode_ops_t proc_vnode_ops;
static const file_ops_t proc_file_ops;

static uint64_t ino_of(int kind, int pid, int index) {
    switch(kind) {
        case P_ROOT:    return 1;
        case P_FILE:    return 2 + index;
        case P_PIDDIR:  return (uint64_t) (pid + 1) << 8;
        case P_NETDIR:  return 1ULL << 40;
        case P_NETFILE: return (2ULL << 40) | index;
        default:        return ((uint64_t) (pid + 1) << 8) | (index + 1);
    }
}

static int get_node(mount_t *m, int kind, int pid, int index, vnode_t **out) {
    uint64_t ino = ino_of(kind, pid, index);
    vnode_t *vn = vnode_find(m, ino);
    if(vn) {
        *out = vn;
        return VFS_OK;
    }
    pnode_t *n = kmalloc(sizeof(pnode_t));
    if(n == NULL)
        return VFS_ENOMEM;
    n->kind = kind;
    n->pid = pid;
    n->index = index;
    int type = (kind == P_ROOT || kind == P_PIDDIR || kind == P_NETDIR) ? FS_DIR : FS_FILE;
    vn = vnode_new(m, ino, type, &proc_vnode_ops, &proc_file_ops, n);
    if(vn == NULL) {
        kfree(n);
        return VFS_ENOMEM;
    }
    *out = vn;
    return VFS_OK;
}

static void proc_release(vnode_t *vn) {
    kfree(vn->priv);
}

/**
 * A decimal number, -1 if name is not one
 */
static int parse_pid(const char *name) {
    int v = 0;
    if(*name == 0 || strlen(name) > 9)
        return -1;
    for(; *name; name++) {
        if(*name < '0' || *name > '9')
            return -1;
        v = v * 10 + (*name - '0');
    }
    return v;
}

static int proc_exists(int pid) {
    return process_next_pid(pid) == pid;
}

static int proc_lookup(vnode_t *dir, const char *name, vnode_t **out) {
    pnode_t *d = (pnode_t *) dir->priv;
    if(d->kind == P_ROOT) {
        for(int i = 0; i < N_ROOT; i++)
            if(strcmp(name, root_files[i].name) == 0)
                return get_node(dir->mnt, P_FILE, 0, i, out);
        if(strcmp(name, "net") == 0)
            return get_node(dir->mnt, P_NETDIR, 0, 0, out);
        int pid;
        if(strcmp(name, "self") == 0) {
            process_t *p = get_cur_proc();
            if(p == NULL || p->thread_list == NULL)
                return VFS_ENOENT;
            pid = p->thread_list->pid;
        } else {
            pid = parse_pid(name);
        }
        if(pid < 0 || !proc_exists(pid))
            return VFS_ENOENT;
        return get_node(dir->mnt, P_PIDDIR, pid, 0, out);
    }
    if(d->kind == P_NETDIR) {
        for(int i = 0; i < net_proc_count(); i++)
            if(strcmp(name, net_proc_name(i)) == 0)
                return get_node(dir->mnt, P_NETFILE, 0, i, out);
        return VFS_ENOENT;
    }
    if(d->kind == P_PIDDIR) {
        if(!proc_exists(d->pid))
            return VFS_ENOENT;
        for(int i = 0; i < N_PID; i++)
            if(strcmp(name, pid_files[i].name) == 0)
                return get_node(dir->mnt, P_PIDFILE, d->pid, i, out);
    }
    return VFS_ENOENT;
}

// Positions in /proc: the files, "net", "self", then POS_PID + pid
#define POS_PID     0x10000

static int proc_readdir(vnode_t *dir, uint64_t pos, vfs_dirent_t *out) {
    pnode_t *d = (pnode_t *) dir->priv;
    memset(out, 0, sizeof(*out));
    out->next = pos + 1;
    if(d->kind == P_NETDIR) {
        if(pos >= (uint64_t) net_proc_count())
            return 0;
        strncpy(out->name, net_proc_name((int) pos), sizeof(out->name) - 1);
        return 1;
    }
    if(d->kind == P_PIDDIR) {
        if(!proc_exists(d->pid))
            return VFS_ENOENT;
        if(pos >= N_PID)
            return 0;
        strcpy(out->name, pid_files[pos].name);
        return 1;
    }
    if(pos < N_ROOT) {
        strcpy(out->name, root_files[pos].name);
        return 1;
    }
    out->is_dir = 1;
    if(pos < N_ROOT + 2) {
        strcpy(out->name, pos == N_ROOT ? "net" : "self");
        return 1;
    }
    if(pos > 0x7FFFFFFF)
        return 0;
    int pid = process_next_pid(pos > POS_PID ? (int) pos - POS_PID : 0);
    if(pid < 0)
        return 0;
    snprintf(out->name, sizeof(out->name), "%d", pid);
    out->next = (uint64_t) POS_PID + pid + 1;
    return 1;
}

/*
 * What a program must be allowed to, the same as for object_query: to look at the
 * machine for its files, to control a process for the process's. Its status
 * is also in the list of processes, which belongs to the machine
 */
static int may_open(pnode_t *n) {
    int inspect = subject_privileged(H_SUBJECT_PRIV_INSPECT);
    if(n->kind != P_PIDFILE || (inspect && pid_files[n->index].gen == gen_status))
        return inspect;
    process_t *p = proc_get(n->pid);
    int ok = p == NULL || subject_controls(p);
    proc_put(p);
    return ok;
}

static int proc_open(vfile_t *f) {
    pnode_t *n = (pnode_t *) f->vn->priv;
    if((f->mode & VFS_WRITE) || !may_open(n))
        return VFS_EACCES;
    kobject_t *o = NULL;
    if(n->kind == P_PIDFILE) {
        int r = task_process_object(n->pid, &o);
        if(r < 0)
            return r;
    }
    // Again with more room if the text filled the buffer
    snapshot_t *s = NULL;
    int r = VFS_OK;
    for(uint32_t cap = 4096; cap <= TEXT_MAX; cap *= 2) {
        s = kmalloc(sizeof(snapshot_t) + cap);
        if(s == NULL) {
            r = VFS_ENOMEM;
            break;
        }
        text_t t = {s->data, 0, cap};
        s->data[0] = 0;
        if(n->kind == P_NETFILE)
            net_proc_text(&t, n->index);
        else
            r = (n->kind == P_FILE ? &root_files[n->index] : &pid_files[n->index])->gen(&t, o);
        s->len = t.len;
        if(r < 0 || t.len + 1 < cap)
            break;
        kfree(s);
        s = NULL;
    }
    if(o)
        kobj_put(o);
    if(r == 0 && s == NULL)
        r = VFS_ENOMEM;
    if(r < 0) {
        kfree(s);
        return r == -EBADFD ? VFS_ENOENT : r;       // the process is gone
    }
    f->priv = s;
    return VFS_OK;
}

static int64_t proc_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    snapshot_t *s = (snapshot_t *) f->priv;
    if(s == NULL || off >= s->len)
        return 0;
    if(n > s->len - off)
        n = s->len - off;
    memcpy(buf, s->data + off, n);
    return n;
}

static uint64_t proc_size(vfile_t *f) {
    snapshot_t *s = (snapshot_t *) f->priv;
    return s ? s->len : 0;
}

static void proc_close(vfile_t *f) {
    kfree(f->priv);
    f->priv = NULL;
}

static const vnode_ops_t proc_vnode_ops = {
    .lookup = proc_lookup,
    .readdir = proc_readdir,
    .release = proc_release,
};

static const file_ops_t proc_file_ops = {
    .open = proc_open,
    .read = proc_read,
    .size = proc_size,
    .close = proc_close,
};

/* ------------------------------------------------------------------------- */
/* Mount                                                                     */
/* ------------------------------------------------------------------------- */

static int procfs_mount(mount_t *m, void *data) {
    (void) data;
    m->readonly = 1;
    strcpy(m->fsname, "procfs");
    return get_node(m, P_ROOT, 0, 0, &m->root);
}

fs_type_t procfs_type = {
    .name = "procfs",
    .mount = procfs_mount,
    .unmount = NULL,
    .lock = NULL,
};

void procfs_init() {
    vfs_mount("/proc", &procfs_type, "proc", NULL);
}
