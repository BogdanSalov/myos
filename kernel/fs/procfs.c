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
 * procfs: system information as text files, mounted on /proc
 *
 *  /proc/version  /proc/uptime  /proc/meminfo  /proc/cpuinfo  /proc/video
 *  /proc/memmap   /proc/mounts
 *  /proc/<pid>/status  /proc/<pid>/cwd  /proc/<pid>/fd (open files)
 *  /proc/<pid>/handles  /proc/kobjects (kernel objects behind handles)
 *  /proc/self     the directory of the process that reads it
 *  /proc/pci      devices (list), <bus:dev.fn> (details of a device)
 *  /proc/acpi     info, tables (list), <signature> (details of a table)
 *
 * The text of a file is made when it is opened (a snapshot): reading it in small
 * parts gives consistent values. The files are read only and their size is 0
 * until they are opened (like on Linux); fsize of an open file is the real size.
 *
 * Adding a file: write a generator and add it to root_files or pid_files.
 */

#include <mm/pagecache.h>
#include <drivers/random.h>
#include <arch/x86_64/fpu.h>
#include <arch/x86_64/timer.h>
#include <kmsg.h>
#include <drivers/block.h>
#include <arch/x86_64/hal.h>
#include <shared/string.h>
#include <shared/sysinfo.h>
#include <fs/vfs.h>
#include <fs/procfs.h>
#include <fs/tty.h>
#include <fs/textbuf.h>
#include <mm/kheap.h>
#include <proc/info.h>
#include <proc/sched.h>
#include <proc/proc.h>
#include <proc/mutex.h>
#include <proc/handle.h>
#include <boot_info.h>
#include <drivers/video.h>
#include <drivers/pci.h>
#include <drivers/ahci.h>
#include <drivers/nvme.h>
#include <drivers/usb.h>
#include <drivers/device.h>
#include <drivers/acpi.h>
#include <mm/mmap.h>
#include <arch/x86_64/percpu.h>
#include <net/net.h>
#include <proc/subject.h>

/* ------------------------------------------------------------------------- */
/* Text buffer                                                               */
/* ------------------------------------------------------------------------- */

#define GEN_MAX (48 * 1024)

typedef textbuf_t text_t;
#define put tb_printf
#define put_kb tb_kb

/* ------------------------------------------------------------------------- */
/* Files                                                                     */
/* ------------------------------------------------------------------------- */

static int gen_version(text_t *t, int pid) {
    (void) pid;
    put(t, "MyOS x86_64 (built %s %s)\n", __DATE__, __TIME__);
    return VFS_OK;
}

// "seconds since boot" "seconds the CPU waited", like Linux
static int gen_uptime(text_t *t, int pid) {
    (void) pid;
    sysinfo_t s;
    sysinfo_fill(&s);
    put(t, "%lu.%02lu %lu.%02lu\n", (unsigned long) (s.uptime_ms / 1000), (unsigned long) (s.uptime_ms % 1000 / 10),
        (unsigned long) (s.idle_ms / 1000), (unsigned long) (s.idle_ms % 1000 / 10));
    return VFS_OK;
}

static int gen_meminfo(text_t *t, int pid) {
    (void) pid;
    sysinfo_t s;
    sysinfo_fill(&s);
    put_kb(t, "MemInstalled", s.mem_installed_kb);
    put_kb(t, "MemTotal", s.mem_total_kb);
    put_kb(t, "MemFree", s.mem_free_kb);
    put_kb(t, "MemUsed", s.mem_total_kb - s.mem_free_kb);
    put_kb(t, "KernelArea", s.mem_kernel_kb);
    put_kb(t, "KernelImage", s.kernel_image_kb);
    put_kb(t, "KernelHeap", s.kernel_heap_kb);
    put_kb(t, "KernelHeapUsed", s.kernel_heap_used_kb);
    put_kb(t, "Framebuffer", s.framebuffer_kb);
    put_kb(t, "PageCache", pagecache_pages() * (PAGE_SIZE / 1024));
    put(t, "PageSize:       %10u B\n", s.page_size);
    return VFS_OK;
}

static int gen_video(text_t *t, int pid) {
    (void) pid;
    uint32_t w, h, bpp;
    uint64_t buf;
    video_get_info(&w, &h, &bpp, &buf);
    boot_info_t *bi = get_boot_info();
    put(t, "Mode:           %s\n", bpp ? "graphics" : "text");
    put(t, "Width:          %u\n", w);
    put(t, "Height:         %u\n", h);
    put(t, "Bpp:            %u\n", bpp);
    if(bpp) {
        put(t, "Pitch:          %u\n", bi->fb_pitch);
        put(t, "Address:        0x%lx\n", (unsigned long) bi->fb_addr);
        put(t, "Scale:          %d\n", video_scale());
        put(t, "Framebuffer:    %lu kB\n", (unsigned long) (buf / 1024));
    }
    return VFS_OK;
}

static char *region_name(uint32_t type) {
    switch(type) {
        case 1: return "usable";
        case 2: return "reserved";
        case 3: return "acpi";
        case 4: return "acpi-nvs";
        case 5: return "bad";
        default: return "other";
    }
}

// base length type name (hexadecimal)
static int gen_memmap(text_t *t, int pid) {
    (void) pid;
    boot_info_t *bi = get_boot_info();
    for(uint32_t i = 0; i < bi->mmap_count; i++) {
        boot_mmap_entry_t *e = &bi->mmap[i];
        uint64_t base = ((uint64_t) e->addr_high << 32) | e->addr_low;
        uint64_t len = ((uint64_t) e->len_high << 32) | e->len_low;
        put(t, "%016lx %016lx %u %s\n", (unsigned long) base, (unsigned long) len, e->type, region_name(e->type));
    }
    return VFS_OK;
}

// source path type rw|ro
static int gen_mounts(text_t *t, int pid) {
    (void) pid;
    static mount_t m;   // the procfs lock is held
    for(int i = 0; vfs_mount_info(i, &m); i++)
        put(t, "%s %s %s %s\n", m.source, m.path[0] ? m.path : "/", m.fsname, m.readonly ? "ro" : "rw");
    return VFS_OK;
}

// The kernel log (dmesg): "<level>[seconds] message" lines
static int gen_kmsg(text_t *t, int pid) {
    (void) pid;
    t->len += kmsg_read(t->buf + t->len, 0, t->cap - t->len - 1);
    t->buf[t->len] = 0;
    return VFS_OK;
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
static int gen_cpuinfo(text_t *t, int pid) {
    (void) pid;
    int first = 1;
    for(int i = 0; i < cpu_count(); i++) {
        cpu_t *c = get_cpu(i);
        if(!c->online)
            continue;
        if(!first)
            put(t, "\n");
        first = 0;
        put(t, "processor:      %d\n", c->id);
        put(t, "apicid:         %u\n", c->apic_id);
        put(t, "x2apicid:       %u\n", c->x2apic_id);
        put(t, "physical id:    %u\n", c->package_id);
        put(t, "core id:        %u\n", c->core_id);
        put(t, "thread id:      %u\n", c->smt_id);
        put(t, "core threads:   %d\n", c->smt_threads ? c->smt_threads : 1);
        cpu_identity(t);
    }
    return VFS_OK;
}

static char *state_name(procinfo_t *p) {
    if(p->state == PROC_INFO_STOPPED)
        return "stopped";
    if(p->killed)
        return "killed";
    return (p->state == PROC_INFO_NEW) ? "new" : "running";
}

static int gen_status(text_t *t, int pid) {
    procinfo_t p;
    if(!proc_info_get(pid, &p))
        return VFS_ENOENT;
    put(t, "Name:           %s\n", p.name);
    put(t, "Pid:            %d\n", p.pid);
    put(t, "PPid:           %d\n", p.ppid);
    put(t, "Pgid:           %d\n", p.pgid);
    put(t, "State:          %s\n", state_name(&p));
    put(t, "Type:           %s\n", p.kernel ? "kernel" : (p.background ? "background" : "program"));
    put(t, "Foreground:     %d\n", p.foreground);
    put(t, "Cwd:            %s\n", p.cwd);
    put(t, "Files:          %d\n", p.open_files);
    put(t, "CpuMs:          %lu\n", (unsigned long) p.cpu_ms);
    put(t, "Cpu:            %d\n", sched_proc_cpu(pid));     // runs on, or ran on last
    put(t, "StartMs:        %lu\n", (unsigned long) p.start_ms);
    put_kb(t, "Image", p.image_kb);
    put_kb(t, "Stack", p.stack_kb);
    put_kb(t, "Heap", p.heap_kb);
    put_kb(t, "Mapped", p.mapped_kb);
    put_kb(t, "KernelStack", p.kernel_stack_kb);
    put(t, "Sid:            %d\n", p.sid);
    if(p.tty < 0)
        put(t, "Tty:            -\n");
    else if(p.tty == TTY_SERIAL)
        put(t, "Tty:            ttyS0\n");
    else
        put(t, "Tty:            pts/%d\n", p.tty);
    put(t, "Threads:        %d\n", p.threads);
    put(t, "ThreadsActive:  %d\n", p.active_threads);     // running or ready
    put(t, "Handles:        %d\n", p.handles);
    put(t, "UserMs:         %lu\n", (unsigned long) p.user_ms);
    put(t, "SysMs:          %lu\n", (unsigned long) p.sys_ms);
    // subject_text: koid, badge, name
    process_t *q = proc_get(pid);
    if(q) {
        char s[80];
        subject_text(q, s, sizeof(s));
        put(t, "Subject:        %s\n", s);
        proc_put(q);
    }
    // Linux names and layout: 16 hex digits, bit sig - 1
    put(t, "SigPnd:         %016lx\n", (unsigned long) p.sig_pending);
    put(t, "SigBlk:         %016lx\n", (unsigned long) p.sig_blocked);
    put(t, "SigIgn:         %016lx\n", (unsigned long) p.sig_ignored);
    put(t, "SigCgt:         %016lx\n", (unsigned long) p.sig_caught);
    return VFS_OK;
}

/*
 * One line per thread (main first): tid state cpu wait timeout cpu/user/sys ms,
 * voluntary/involuntary switches, start, user stack, signals, affinity, TLS.
 * lib/libsys/src/inspect.c parses it (mx_process_list_threads): keep both in step
 */
static int gen_threads(text_t *t, int pid) {
    static thread_info_t list[256];     // the procfs lock is held
    static const char *states[] = {"running", "ready", "sleeping", "exited"};
    int n = proc_thread_info(pid, list, 256);
    if(n < 0)
        return VFS_ENOENT;
    put(t, "Tid      State     Cpu  Wait     Timeout  CpuMs      UserMs     SysMs      "
           "Vcsw       Ivcsw      StartMs    StackKb  SigPnd           SigBlk           "
           "Affinity         Tls\n");
    for(int i = 0; i < n; i++) {
        thread_info_t *x = &list[i];
        char timeout[24];
        if(x->timeout_ms < 0)
            strcpy(timeout, "-");
        else
            snprintf(timeout, sizeof(timeout), "%ld", (long) x->timeout_ms);
        put(t, "%-8d %-9s %-4d %-8s %-8s %-10lu %-10lu %-10lu %-10lu %-10lu %-10lu %-8lu %016lx %016lx %016lx %lx\n",
            x->tid, states[x->state], x->cpu, x->wait, timeout, (unsigned long) x->cpu_ms,
            (unsigned long) x->user_ms, (unsigned long) x->sys_ms, (unsigned long) x->nvcsw,
            (unsigned long) x->nivcsw, (unsigned long) x->start_ms, (unsigned long) x->stack_kb,
            (unsigned long) x->sig_pending, (unsigned long) x->sig_blocked,
            (unsigned long) x->affinity, (unsigned long) x->tls);
    }
    return VFS_OK;
}

static int gen_cwd(text_t *t, int pid) {
    procinfo_t p;
    if(!proc_info_get(pid, &p))
        return VFS_ENOENT;
    put(t, "%s\n", p.cwd[0] ? p.cwd : "/");
    return VFS_OK;
}

// One line per open file: "fd mode filesystem inode"
static int gen_fd(text_t *t, int pid) {
    static struct { int fd; int mode; char fs[16]; uint64_t ino; } list[PROC_MAX_FILES];  // the procfs lock is held
    int n = 0;
    uint64_t flags = sched_lock_irqsave();
    process_t *p = get_proc_by_id(pid);
    if(p) {
        for(int i = 0; i < PROC_MAX_FILES; i++) {
            vfile_t *f = (vfile_t *) p->files[i];
            if(f == NULL)
                continue;
            list[n].fd = i;
            list[n].mode = f->mode;
            strcpy(list[n].fs, f->vn->mnt->fsname);
            list[n].ino = f->vn->ino;
            n++;
        }
    }
    sched_unlock_irqrestore(flags);
    if(p == NULL)
        return VFS_ENOENT;
    for(int i = 0; i < n; i++)
        put(t, "%d %s%s %s %lu\n", list[i].fd, (list[i].mode & VFS_READ) ? "r" : "-",
            (list[i].mode & VFS_WRITE) ? "w" : "-", list[i].fs, (unsigned long) list[i].ino);
    return VFS_OK;
}

// Memory mappings: start-end rights shared/private offset filesystem inode
#define MAPS_SHOWN  1024        // the first ones of the process
static int gen_maps(text_t *t, int pid) {
    static vm_area_info_t list[MAPS_SHOWN];         // the procfs lock is held
    int n = 0;
    uint64_t flags = sched_lock_irqsave();
    process_t *p = get_proc_by_id(pid);
    if(p && p->as)
        n = mmap_info(p->as, list, MAPS_SHOWN);
    sched_unlock_irqrestore(flags);
    if(p == NULL)
        return VFS_ENOENT;
    for(int i = 0; i < n; i++) {
        vm_area_info_t *a = &list[i];
        put(t, "%016lx-%016lx %c%c%c%c %08lx %s %lu\n", (unsigned long) a->start, (unsigned long) a->end,
            (a->prot & 1) ? 'r' : '-', (a->prot & 2) ? 'w' : '-', (a->prot & 4) ? 'x' : '-',
            (a->flags & 1) ? 's' : 'p', (unsigned long) a->off,
            (a->flags & VMA_DEVICE) ? "device" : (a->fs[0] ? a->fs : "anon"), (unsigned long) a->ino);
    }
    return VFS_OK;
}

// Disks: name, driver, size, filesystem, model; then the controllers
static int gen_disks(text_t *t, int pid) {
    (void) pid;
    put(t, "Name    Driver  Size        Sector  Filesystem  Model\n");
    for(int i = 0; i < MAX_DEVICES; i++) {
        device_t *d = get_dev_by_id(i);
        if(d == NULL)
            continue;
        char size[16];
        uint64_t mb = d->sectors / 2048;
        if(d->sectors == 0)
            strcpy(size, "?");
        else if(mb >= 10240)
            snprintf(size, sizeof(size), "%lu GB", (unsigned long) (mb / 1024));
        else if(mb > 0)
            snprintf(size, sizeof(size), "%lu MB", (unsigned long) mb);
        else
            snprintf(size, sizeof(size), "%lu KB", (unsigned long) (d->sectors / 2));
        char fs[24];
        strcpy(fs, d->fsname[0] ? d->fsname : "-");
        put(t, "%-7s %-7s %-11s %-7u %-11s %s\n", d->mount, device_type_name(d->type), size, d->block_size, fs, d->model);
    }
    put(t, "(* in a partition)\n");
    block_stats_t bs;
    block_get_stats(&bs);
    uint64_t total = bs.hits + bs.misses;
    put(t, "\nSector cache: %u of %u sectors used, %lu hits, %lu misses (%lu%%), %lu reads and %lu writes to the drivers\n",
        bs.used, bs.entries, (unsigned long) bs.hits, (unsigned long) bs.misses,
        (unsigned long) (total ? bs.hits * 100 / total : 0), (unsigned long) bs.reads, (unsigned long) bs.writes);
    ahci_text(t);
    nvme_text(t);
    usb_storage_text(t);
    return VFS_OK;
}

// USB controllers, ports and devices
static int gen_usb(text_t *t, int pid) {
    (void) pid;
    usb_text(t);
    return VFS_OK;
}

// Clock source, event timers, CPUs, watchdog
static int gen_timer(text_t *t, int pid) {
    (void) pid;
    timer_text(t);
    return VFS_OK;
}

// Entropy pool and CRNG (kernel/drivers/random/random.c)
static int gen_random(text_t *t, int pid) {
    (void) pid;
    random_text(t);
    return VFS_OK;
}

// Interrupts by vector
static int gen_interrupts(text_t *t, int pid) {
    (void) pid;
    interrupts_text(t);
    return VFS_OK;
}

// Handles of a process (kernel/proc/handle.c handle_text)
static int gen_handles(text_t *t, int pid) {
    return handle_text(pid, t) < 0 ? VFS_ENOENT : VFS_OK;
}

// Kernel objects: counts per type, then every live one
static int gen_kobjects(text_t *t, int pid) {
    (void) pid;
    kobj_text(t);
    return VFS_OK;
}

// The run queue of each CPU
static int gen_sched(text_t *t, int pid) {
    (void) pid;
    sched_text(t);
    return VFS_OK;
}

typedef int (*gen_t)(text_t *t, int pid);

typedef struct {
    char *name;
    gen_t gen;
    uint32_t size;      // text buffer, 0: GEN_MAX
} pfile_t;

// 1024 handles of ~70 characters
#define GEN_BIG (128 * 1024)

static const pfile_t root_files[] = {
    {"version", gen_version, 0},
    {"uptime", gen_uptime, 0},
    {"meminfo", gen_meminfo, 0},
    {"cpuinfo", gen_cpuinfo, 0},
    {"video", gen_video, 0},
    {"memmap", gen_memmap, 0},
    {"mounts", gen_mounts, 0},
    {"disks", gen_disks, 0},
    {"usb", gen_usb, 0},
    {"kmsg", gen_kmsg, 0},
    {"timer", gen_timer, 0},
    {"interrupts", gen_interrupts, 0},
    {"random", gen_random, 0},
    {"sched", gen_sched, 0},
    {"kobjects", gen_kobjects, GEN_BIG},
};
#define N_ROOT ((int) (sizeof(root_files) / sizeof(root_files[0])))

static const pfile_t pid_files[] = {
    {"status", gen_status, 0},
    {"cwd", gen_cwd, 0},
    {"fd", gen_fd, 0},
    {"maps", gen_maps, GEN_BIG},
    {"handles", gen_handles, GEN_BIG},
    {"threads", gen_threads, GEN_BIG},
};
#define N_PID ((int) (sizeof(pid_files) / sizeof(pid_files[0])))

/* ------------------------------------------------------------------------- */
/* Vnodes                                                                    */
/* ------------------------------------------------------------------------- */

/*
 * Directories whose entries come from a driver: /proc/pci, /proc/net and /proc/acpi
 */
typedef struct {
    char *name;
    int (*count)();
    void (*entry_name)(int i, char *out, int len);
    void (*gen)(textbuf_t *t, int i);
} pdir_t;

static int pci_entries() {
    return 1 + pci_count();
}

static void pci_entry_name(int i, char *out, int len) {
    if(i == 0) {
        strcpy(out, "devices");
        return;
    }
    pci_dev_t *d = pci_get(i - 1);
    if(d->segment)
        snprintf(out, len, "%04x:%02x:%02x.%x", d->segment, d->bus, d->dev, d->func);
    else
        snprintf(out, len, "%02x:%02x.%x", d->bus, d->dev, d->func);
}

static void pci_gen(textbuf_t *t, int i) {
    if(i == 0)
        pci_text_list(t);
    else
        pci_text_device(t, i - 1);
}

static int acpi_entries() {
    return 2 + acpi_table_count();
}

static void acpi_entry_name(int i, char *out, int len) {
    if(i < 2)
        strcpy(out, i == 0 ? "info" : "tables");
    else
        snprintf(out, len, "%s", acpi_table(i - 2)->name);
}

static void acpi_gen(textbuf_t *t, int i) {
    if(i == 0)
        acpi_text_info(t);
    else if(i == 1)
        acpi_text_list(t);
    else
        acpi_text_table(t, i - 2);
}

// /proc/net: the files of the network stack (kernel/net/netinit.c)
static void net_entry_name(int i, char *out, int len) {
    snprintf(out, len, "%s", net_proc_name(i));
}

static const pdir_t dyn_dirs[] = {
    {"pci", pci_entries, pci_entry_name, pci_gen},
    {"net", net_proc_count, net_entry_name, net_proc_text},
    {"acpi", acpi_entries, acpi_entry_name, acpi_gen},
};
#define N_DYN ((int) (sizeof(dyn_dirs) / sizeof(dyn_dirs[0])))

#define P_ROOT      0
#define P_FILE      1   // /proc/<name>
#define P_PIDDIR    2   // /proc/<pid>
#define P_PIDFILE   3   // /proc/<pid>/<name>
#define P_DDIR      4   // /proc/pci
#define P_DFILE     5   // /proc/pci/<device>

typedef struct {
    int kind;
    int pid;
    int index;          // in root_files or pid_files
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
        case P_DDIR:    return (1ULL << 40) | index;
        case P_DFILE:   return (2ULL << 40) | ((uint64_t) pid << 20) | index;     // pid: the directory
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
    int type = (kind == P_ROOT || kind == P_PIDDIR || kind == P_DDIR) ? FS_DIR : FS_FILE;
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
    procinfo_t p;
    return proc_info_get(pid, &p);
}

static int proc_lookup(vnode_t *dir, const char *name, vnode_t **out) {
    pnode_t *d = (pnode_t *) dir->priv;
    if(d->kind == P_ROOT) {
        for(int i = 0; i < N_ROOT; i++)
            if(strcmp(name, root_files[i].name) == 0)
                return get_node(dir->mnt, P_FILE, 0, i, out);
        for(int i = 0; i < N_DYN; i++)
            if(strcmp(name, dyn_dirs[i].name) == 0)
                return get_node(dir->mnt, P_DDIR, 0, i, out);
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
    if(d->kind == P_DDIR) {
        const pdir_t *dd = &dyn_dirs[d->index];
        char entry[32];
        int n = dd->count();
        for(int i = 0; i < n; i++) {
            dd->entry_name(i, entry, sizeof(entry));
            if(strcmp(name, entry) == 0)
                return get_node(dir->mnt, P_DFILE, d->index, i, out);
        }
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

static procinfo_t plist[64];   // the procfs lock is held

static int proc_readdir(vnode_t *dir, uint64_t pos, vfs_dirent_t *out) {
    pnode_t *d = (pnode_t *) dir->priv;
    memset(out, 0, sizeof(*out));
    if(pos > 0x7FFFFFFF)
        return 0;
    int index = (int) pos;
    if(d->kind == P_DDIR) {
        const pdir_t *dd = &dyn_dirs[d->index];
        if(index >= dd->count())
            return 0;
        dd->entry_name(index, out->name, sizeof(out->name));
        return 1;
    }
    if(d->kind == P_PIDDIR) {
        if(!proc_exists(d->pid))
            return VFS_ENOENT;
        if(index >= N_PID)
            return 0;
        strcpy(out->name, pid_files[index].name);
        return 1;
    }
    // Root: the files, "self", then the processes by pid
    if(index < N_ROOT) {
        strcpy(out->name, root_files[index].name);
        return 1;
    }
    index -= N_ROOT;
    if(index < N_DYN) {
        strcpy(out->name, dyn_dirs[index].name);
        out->is_dir = 1;
        return 1;
    }
    index -= N_DYN;
    if(index == 0) {
        strcpy(out->name, "self");
        out->is_dir = 1;
        return 1;
    }
    index--;
    int n = proc_info_list(plist, 64);
    if(index >= n)
        return 0;
    // index-th smallest pid
    int last = -1, pid = -1;
    for(int k = 0; k <= index; k++) {
        pid = -1;
        for(int i = 0; i < n; i++)
            if(plist[i].pid > last && (pid < 0 || plist[i].pid < pid))
                pid = plist[i].pid;
        last = pid;
    }
    if(pid < 0)
        return 0;
    snprintf(out->name, sizeof(out->name), "%d", pid);
    out->is_dir = 1;
    return 1;
}

/* Per-CPU entries outgrow the general snapshot buffer on large systems. */
static uint32_t proc_snapshot_capacity(const pfile_t *file) {
    if(!file)
        return GEN_MAX;
    if(file->size)
        return file->size;
    unsigned cpus = cpu_count();
    uint32_t bytes = 0;
    if(file->gen == gen_cpuinfo)
        bytes = cpus * 2048;
    else if(file->gen == gen_timer)
        bytes = cpus * 512;
    else if(file->gen == gen_sched)
        bytes = (cpus + 1) * 160;
    else if(file->gen == gen_interrupts)
        bytes = MAX_INTERRUPTS * (128 + cpu_online_count() * 22);
    return bytes > GEN_MAX ? bytes : GEN_MAX;
}

static int proc_open(vfile_t *f) {
    pnode_t *n = (pnode_t *) f->vn->priv;
    if(f->mode & VFS_WRITE)
        return VFS_EACCES;
    const pfile_t *pf = NULL;
    if(n->kind != P_DFILE)
        pf = (n->kind == P_FILE) ? &root_files[n->index] : &pid_files[n->index];
    // The status of any process is open to all; its files, memory and handles only
    // to the subjects that control it
    if(n->kind == P_PIDFILE && pf->gen != gen_status) {
        process_t *p = proc_get(n->pid);
        int ok = p == NULL || subject_controls(p);
        proc_put(p);
        if(!ok)
            return VFS_EACCES;
    }
    uint32_t cap = proc_snapshot_capacity(pf);
    text_t t;
    t.buf = kmalloc(cap);
    t.len = 0;
    t.cap = cap;
    if(t.buf == NULL)
        return VFS_ENOMEM;
    t.buf[0] = 0;
    int r = VFS_OK;
    if(n->kind == P_DFILE)
        dyn_dirs[n->pid].gen(&t, n->index);
    else
        r = pf->gen(&t, n->pid);
    if(r < 0) {
        kfree(t.buf);
        return r;
    }
    // Keep only what was written
    snapshot_t *s = kmalloc(sizeof(snapshot_t) + t.len + 1);
    if(s == NULL) {
        kfree(t.buf);
        return VFS_ENOMEM;
    }
    s->len = t.len;
    memcpy(s->data, t.buf, t.len + 1);
    kfree(t.buf);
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
