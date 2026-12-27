/*
 * procfs: /proc as Linux programs know it (ps, htop, the C library), for programs that were
 * not written for MyOS. Its own ask the kernel's objects (object_query), and there is
 * much more there: nothing belongs here that Linux doesn't have
 *
 *  /proc/<name>        the machine (root_files)
 *  /proc/<pid>/<name>  a process (pid_files); /proc/self: a link to the one that looks
 *  /proc/net/<name>    the network stack (kernel/net/netinit.c)
 *
 * The files print the records of kernel/include/proc/info.h in the formats of proc(5),
 * and need the same rights as object_query. What the kernel doesn't count is 0.
 * The text of a file is made when it is opened (a snapshot): reading it in small
 * parts gives consistent values. Files are read only, of size 0 until they are opened.
 *
 * Adding a file: write a generator and add it to root_files or pid_files.
 */

#include <arch/x86_64/fpu.h>
#include <fs/procfs.h>
#include <fs/textbuf.h>
#include <fs/vfs.h>
#include <mm/kheap.h>
#include <net/net.h>
#include <proc/fd.h>
#include <proc/info.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/subject.h>
#include <proc/task.h>
#include <shared/errno.h>
#include <shared/string.h>

typedef textbuf_t text_t;
#define put tb_printf
#define UL(x)   ((unsigned long) (x))

#define TICKS(ms)   UL((ms) / 10)       // of USER_HZ, 100 a second
#define PAGES(kb)   UL((kb) / 4)

/* ------------------------------------------------------------------------- */
/* The machine                                                               */
/* ------------------------------------------------------------------------- */

// Every record of a topic; b->rec is the caller's (kfree)
static int all(uint32_t topic, kobject_t *o, info_buf_t *b) {
    return info_collect(topic, o, 0xFFFFFFFFu, b);
}

// for(each(mx_disk_record_t, d, b)): the records of b, which all() filled
#define each(type, x, b)    type *x = (type *) (b).rec; x < (type *) (b).rec + info_stored(&(b)); x++

// The only record of a topic
static int one(uint32_t topic, kobject_t *o, void *rec) {
    info_buf_t b;
    int r = all(topic, o, &b);
    if(r < 0)
        return r;
    memcpy(rec, b.rec, b.size);
    kfree(b.rec);
    return 0;
}

static int gen_version(text_t *t, kobject_t *o) {
    (void) o;
    put(t, "%s\n", kernel_version);
    return 0;
}

static int gen_uptime(text_t *t, kobject_t *o) {
    mx_system_info_t s;
    int r = one(MX_INFO_SYSTEM, o, &s);
    if(r == 0)
        put(t, "%lu.%02lu %lu.%02lu\n", UL(s.uptime_ms / 1000), UL(s.uptime_ms % 1000 / 10), UL(s.idle_ms / 1000),
            UL(s.idle_ms % 1000 / 10));
    return r;
}

static int gen_loadavg(text_t *t, kobject_t *o) {
    mx_system_info_t s;
    info_buf_t b;
    int r = one(MX_INFO_SYSTEM, o, &s);
    if(r == 0)
        r = all(MX_INFO_CPUS, o, &b);
    if(r < 0)
        return r;
    uint32_t running = 0;
    for(each(mx_cpu_record_t, c, b))
        running += c->load;
    kfree(b.rec);
    for(int i = 0; i < 3; i++)
        put(t, "%u.%02u ", s.load[i] / 1000, s.load[i] % 1000 / 10);
    put(t, "%u/%u %d\n", running, s.threads, s.last_pid);
    return 0;
}

static int gen_meminfo(text_t *t, kobject_t *o) {
    mx_memory_info_t m;
    int r = one(MX_INFO_MEMORY, o, &m);
    if(r < 0)
        return r;
    tb_kb(t, "MemTotal", m.total_kb);
    tb_kb(t, "MemFree", m.free_kb);
    tb_kb(t, "MemAvailable", m.free_kb + m.page_cache_kb);
    tb_kb(t, "Buffers", 0);
    tb_kb(t, "Cached", m.page_cache_kb);
    tb_kb(t, "SwapCached", 0);
    tb_kb(t, "SwapTotal", 0);
    tb_kb(t, "SwapFree", 0);
    tb_kb(t, "Slab", m.kernel_heap_kb);
    tb_kb(t, "SReclaimable", 0);
    tb_kb(t, "SUnreclaim", m.kernel_heap_kb);
    return 0;
}

static int gen_mounts(text_t *t, kobject_t *o) {
    info_buf_t b;
    int r = all(MX_INFO_MOUNTS, o, &b);
    if(r < 0)
        return r;
    for(each(mx_mount_record_t, m, b))
        put(t, "%s %s %s %s 0 0\n", m->source, m->path, m->type, (m->flags & MX_MOUNT_READ_ONLY) ? "ro" : "rw");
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

    put(t, "vendor_id\t: %s\n", vendor);
    put(t, "cpu family\t: %u\n", family);
    put(t, "model\t\t: %u\n", model);
    put(t, "model name\t: %s\n", *b ? b : "unknown");
    put(t, "stepping\t: %u\n", l1[0] & 0xF);
    if(max_ext >= 0x80000008) {
        cpuid(0x80000008, ext);
        put(t, "address sizes\t: %u bits physical, %u bits virtual\n", ext[0] & 0xFF, (ext[0] >> 8) & 0xFF);
    }
    put(t, "flags\t\t:");
    uint32_t regs[6] = {0, l7[1], l1[2], l1[3], e1[2], e1[3]};
    for(uint32_t i = 0; i < sizeof(cpu_flags) / sizeof(cpu_flags[0]); i++)
        if(regs[cpu_flags[i].reg] & (1u << cpu_flags[i].bit))
            put(t, " %s", cpu_flags[i].name);
    put(t, "\n");
}

// An entry per running CPU, with an empty line after each
static int gen_cpuinfo(text_t *t, kobject_t *o) {
    info_buf_t b;
    mx_timer_info_t timer;
    int r = one(MX_INFO_TIMER, o, &timer);
    if(r == 0)
        r = all(MX_INFO_CPUS, o, &b);
    if(r < 0)
        return r;
    for(each(mx_cpu_record_t, c, b)) {
        if(!(c->flags & MX_CPU_ONLINE))
            continue;
        uint32_t siblings = 0, cores = 0;
        for(each(mx_cpu_record_t, x, b)) {
            int same = (x->flags & MX_CPU_ONLINE) && x->package_id == c->package_id;
            siblings += same;
            cores += same && x->smt_id == 0;
        }
        put(t, "processor\t: %u\n", c->id);
        cpu_identity(t);
        put(t, "cpu MHz\t\t: %lu.%03lu\n", UL(timer.tsc_hz / 1000000), UL(timer.tsc_hz / 1000 % 1000));
        put(t, "physical id\t: %u\n", c->package_id);
        put(t, "siblings\t: %u\n", siblings);
        put(t, "core id\t\t: %u\n", c->core_id);
        put(t, "cpu cores\t: %u\n", cores);
        put(t, "apicid\t\t: %u\n\n", c->x2apic_id);
    }
    kfree(b.rec);
    return 0;
}

static void put_cpu_times(text_t *t, uint64_t user, uint64_t sys, uint64_t idle) {
    // user nice system idle iowait irq softirq steal guest guest_nice
    put(t, " %lu 0 %lu %lu 0 0 0 0 0 0\n", TICKS(user), TICKS(sys), TICKS(idle));
}

static int gen_stat(text_t *t, kobject_t *o) {
    mx_system_info_t s;
    info_buf_t b;
    int r = one(MX_INFO_SYSTEM, o, &s);
    if(r == 0)
        r = all(MX_INFO_CPUS, o, &b);
    if(r < 0)
        return r;
    mx_cpu_record_t sum;
    memset(&sum, 0, sizeof(sum));
    for(each(mx_cpu_record_t, c, b)) {
        sum.user_ms += c->user_ms;
        sum.sys_ms += c->sys_ms;
        sum.idle_ms += c->idle_ms;
        sum.interrupts += c->interrupts;
        sum.switches += c->switches;
        sum.load += c->load;
    }
    put(t, "cpu ");
    put_cpu_times(t, sum.user_ms, sum.sys_ms, sum.idle_ms);
    for(each(mx_cpu_record_t, c, b)) {
        if(!(c->flags & MX_CPU_SCHEDULING))
            continue;
        put(t, "cpu%u", c->id);
        put_cpu_times(t, c->user_ms, c->sys_ms, c->idle_ms);
    }
    kfree(b.rec);
    put(t, "intr %lu\nctxt %lu\nbtime %lu\nprocesses %d\nprocs_running %u\nprocs_blocked 0\n", UL(sum.interrupts),
        UL(sum.switches), UL(s.boot_time), s.last_pid, sum.load);
    return 0;
}

// Interrupts by vector: a column per CPU, counted by the CPU that took the interrupt
static int gen_interrupts(text_t *t, kobject_t *o) {
    info_buf_t cpus, counts, b;
    cpus.rec = counts.rec = b.rec = NULL;
    int r = all(MX_INFO_CPUS, o, &cpus);
    if(r == 0)
        r = all(MX_INFO_INTERRUPT_COUNTS, o, &counts);
    if(r == 0)
        r = all(MX_INFO_INTERRUPTS, o, &b);
    if(r == 0) {
        put(t, "    ");
        for(each(mx_cpu_record_t, c, cpus))
            if(c->flags & MX_CPU_ONLINE)
                put(t, " CPU%-7u", c->id);
        put(t, "\n");
        for(each(mx_interrupt_record_t, v, b)) {
            put(t, "%3u:", v->vector);
            for(each(mx_cpu_record_t, c, cpus)) {
                uint64_t n = 0;
                for(each(mx_interrupt_count_record_t, x, counts))
                    if(x->vector == v->vector && x->cpu == c->id)
                        n = x->count;
                if(c->flags & MX_CPU_ONLINE)
                    put(t, " %10lu", UL(n));
            }
            put(t, "  %s\n", v->name);
        }
    }
    kfree(b.rec);
    kfree(counts.rec);
    kfree(cpus.rec);
    return r;
}

/* ------------------------------------------------------------------------- */
/* A process (o: its object)                                                 */
/* ------------------------------------------------------------------------- */

typedef struct {
    mx_process_record_t p;
    uint64_t size_kb, resident_kb;      // of its memory: all that is mapped, what is there
} proc_status_t;

static int get_status(kobject_t *o, proc_status_t *s) {
    info_buf_t b;
    int r = one(MX_INFO_PROCESS_STATUS, o, &s->p);
    if(r == 0)
        r = all(MX_INFO_PROCESS_MAPS, o, &b);
    if(r < 0)
        return r;
    s->size_kb = 0;
    for(each(mx_map_record_t, a, b))
        s->size_kb += (a->end - a->start) / 1024;
    kfree(b.rec);
    s->resident_kb = s->p.image_kb + s->p.stack_kb + s->p.heap_kb + s->p.mapped_kb;
    return 0;
}

static char state_letter(const mx_process_record_t *p) {
    return p->state == MX_PROCESS_STOPPED ? 'Z' : p->active_threads ? 'R' : 'S';
}

// Device numbers of Linux: major << 8 | minor
static int tty_number(int tty) {
    return tty == MX_TTY_NONE ? 0 : tty == MX_TTY_SERIAL ? (4 << 8 | 64) : (136 << 8 | tty);
}

#define KERNEL_THREAD   0x200000        // PF_KTHREAD: ps and htop tell them apart by it

static int gen_pid_stat(text_t *t, kobject_t *o) {
    proc_status_t s;
    int r = get_status(o, &s);
    if(r < 0)
        return r;
    const mx_process_record_t *p = &s.p;
    int tty = tty_number(p->tty);
    // pid name state ppid pgrp session tty tpgid flags, 4 of page faults
    put(t, "%d (%s) %c %d %d %d %d %d %u 0 0 0 0", p->pid, p->name, state_letter(p), p->ppid, p->pgid, p->sid, tty,
        (p->flags & MX_PROCESS_FOREGROUND) ? p->pgid : -1, (p->flags & MX_PROCESS_KERNEL) ? KERNEL_THREAD : 0);
    // utime stime cutime cstime priority nice threads itrealvalue starttime vsize rss rsslim
    put(t, " %lu %lu 0 0 20 0 %u 0 %lu %lu %lu %lu", TICKS(p->user_ms), TICKS(p->sys_ms), p->threads,
        TICKS(p->start_ms), UL(s.size_kb * 1024), PAGES(s.resident_kb), ~0UL);
    // code and stack addresses, signals, wchan nswap cnswap, exit_signal processor, the rest
    put(t, " 0 0 0 0 0 %lu %lu %lu %lu 0 0 0 17 %d 0 0 0 0 0 0 0 0 0 0 0 0 0\n", UL(p->sig_pending),
        UL(p->sig_blocked), UL(p->sig_ignored), UL(p->sig_caught), p->cpu);
    return 0;
}

static int gen_statm(text_t *t, kobject_t *o) {
    proc_status_t s;
    int r = get_status(o, &s);
    if(r == 0)      // size resident shared text lib data dt
        put(t, "%lu %lu 0 %lu 0 %lu 0\n", PAGES(s.size_kb), PAGES(s.resident_kb), PAGES(s.p.image_kb),
            PAGES(s.p.heap_kb + s.p.stack_kb + s.p.mapped_kb));
    return r;
}

static int gen_status(text_t *t, kobject_t *o) {
    proc_status_t s;
    int r = get_status(o, &s);
    if(r < 0)
        return r;
    const mx_process_record_t *p = &s.p;
    char c = state_letter(p);
    uint32_t uid = (uint32_t) p->subject_badge, gid = (uint32_t) (p->subject_badge >> 32);
    put(t, "Name:\t%s\n", p->name);
    put(t, "State:\t%c (%s)\n", c, c == 'Z' ? "zombie" : c == 'R' ? "running" : "sleeping");
    put(t, "Tgid:\t%d\nPid:\t%d\nPPid:\t%d\nTracerPid:\t0\n", p->pid, p->pid, p->ppid);
    put(t, "Uid:\t%u\t%u\t%u\t%u\n", uid, uid, uid, uid);
    put(t, "Gid:\t%u\t%u\t%u\t%u\n", gid, gid, gid, gid);
    put(t, "FDSize:\t%d\n", PROC_MAX_FILES);
    if(!(p->flags & MX_PROCESS_KERNEL))
        put(t, "VmSize:\t%8lu kB\nVmRSS:\t%8lu kB\nVmData:\t%8lu kB\nVmStk:\t%8lu kB\nVmExe:\t%8lu kB\n",
            UL(s.size_kb), UL(s.resident_kb), UL(p->heap_kb + p->mapped_kb), UL(p->stack_kb), UL(p->image_kb));
    put(t, "Threads:\t%u\n", p->threads);
    // 16 hex digits, bit sig - 1
    put(t, "SigPnd:\t%016lx\nShdPnd:\t%016lx\nSigBlk:\t%016lx\nSigIgn:\t%016lx\nSigCgt:\t%016lx\n", 0UL,
        UL(p->sig_pending), UL(p->sig_blocked), UL(p->sig_ignored), UL(p->sig_caught));
    return 0;
}

static int gen_cmdline(text_t *t, kobject_t *o) {
    info_buf_t b;
    int r = all(MX_INFO_PROCESS_ARGS, o, &b);
    if(r < 0)
        return r;
    tb_append(t, (char *) b.rec, info_stored(&b));
    kfree(b.rec);
    return 0;
}

static int gen_maps(text_t *t, kobject_t *o) {
    char exe[VFS_PATH_LEN];
    info_buf_t b;
    int r = all(MX_INFO_PROCESS_PATH, o, &b);
    if(r < 0)
        return r;
    snprintf(exe, sizeof(exe), "%.*s", (int) info_stored(&b), b.rec ? (char *) b.rec : "");
    kfree(b.rec);
    r = all(MX_INFO_PROCESS_MAPS, o, &b);
    if(r < 0)
        return r;
    for(each(mx_map_record_t, a, b)) {
        const char *name = a->path;
        if(strcmp(a->fs, "heap") == 0)
            name = "[heap]";
        else if(strcmp(a->fs, "stack") == 0)
            name = "[stack]";
        else if(strcmp(a->fs, "linker") == 0)
            name = "[linker]";
        else if(strcmp(a->fs, "image") == 0)
            name = exe;
        put(t, "%08lx-%08lx %c%c%c%c %08lx 00:00 %-10lu", UL(a->start), UL(a->end), (a->prot & 1) ? 'r' : '-',
            (a->prot & 2) ? 'w' : '-', (a->prot & 4) ? 'x' : '-', (a->flags & MX_MAP_SHARED) ? 's' : 'p',
            UL(a->offset), UL(a->ino));
        put(t, name[0] ? " %s\n" : "\n", name);
    }
    kfree(b.rec);
    return 0;
}

/* ---- The links ---- */

static int link_cwd(process_t *p, kobject_t *o, int index, char *buf, int size) {
    (void) o;
    (void) index;
    strlcpy(buf, p->cwd[0] ? p->cwd : "/", (size_t) size);
    return 0;
}

static int link_exe(process_t *p, kobject_t *o, int index, char *buf, int size) {
    (void) p;
    (void) index;
    info_buf_t b;
    int r = all(MX_INFO_PROCESS_PATH, o, &b);
    if(r < 0)
        return r;
    if(info_stored(&b) == 0)
        r = VFS_ENOENT;             // a kernel process
    else
        snprintf(buf, (size_t) size, "%.*s", (int) info_stored(&b), (char *) b.rec);
    kfree(b.rec);
    return r;
}

// The path the file was opened by, or what it is. Such a name leads nowhere (on Linux
// it still opens the file)
static int link_fd(process_t *p, kobject_t *o, int index, char *buf, int size) {
    (void) o;
    vfile_t *f = fd_get(p, index);
    if(f == NULL)
        return VFS_ENOENT;
    const char *fs = f->vn->mnt->fsname;
    int pipe = strcmp(fs, "pipefs") == 0;
    if(f->path)
        strlcpy(buf, f->path[0] ? f->path : "/", (size_t) size);
    else if(pipe || strcmp(fs, "sockfs") == 0)
        snprintf(buf, (size_t) size, "%s:[%lu]", pipe ? "pipe" : "socket", UL(f->vn->ino));
    else
        snprintf(buf, (size_t) size, "anon_inode:[%s]", fs);
    fd_put(f);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Files                                                                     */
/* ------------------------------------------------------------------------- */

typedef struct {
    const char *name;
    int type;           // FS_FILE, FS_LINK, FS_DIR (only fd)
    // o: the process, NULL for the files of the machine. 0 or -errno
    int (*gen)(text_t *t, kobject_t *o);
    int (*link)(process_t *p, kobject_t *o, int index, char *buf, int size);
} pfile_t;

static const pfile_t root_files[] = {
    {"version", FS_FILE, gen_version, NULL},
    {"uptime", FS_FILE, gen_uptime, NULL},
    {"loadavg", FS_FILE, gen_loadavg, NULL},
    {"stat", FS_FILE, gen_stat, NULL},
    {"meminfo", FS_FILE, gen_meminfo, NULL},
    {"cpuinfo", FS_FILE, gen_cpuinfo, NULL},
    {"mounts", FS_FILE, gen_mounts, NULL},
    {"interrupts", FS_FILE, gen_interrupts, NULL},
};
#define N_ROOT ((int) (sizeof(root_files) / sizeof(root_files[0])))

static const pfile_t pid_files[] = {
    {"stat", FS_FILE, gen_pid_stat, NULL},
    {"statm", FS_FILE, gen_statm, NULL},
    {"status", FS_FILE, gen_status, NULL},
    {"cmdline", FS_FILE, gen_cmdline, NULL},
    {"maps", FS_FILE, gen_maps, NULL},
    {"cwd", FS_LINK, NULL, link_cwd},
    {"exe", FS_LINK, NULL, link_exe},
    {"fd", FS_DIR, NULL, NULL},
};
#define N_PID ((int) (sizeof(pid_files) / sizeof(pid_files[0])))

static const pfile_t fd_link = {"", FS_LINK, NULL, link_fd};

// The text of a file, longer than any of them needs to be
#define TEXT_MAX    (16u << 20)

/* ------------------------------------------------------------------------- */
/* Vnodes                                                                    */
/* ------------------------------------------------------------------------- */

#define P_ROOT      0
#define P_FILE      1   // /proc/<name>
#define P_SELF      2   // /proc/self
#define P_NETDIR    3   // /proc/net
#define P_NETFILE   4   // /proc/net/<name>
// Of a process; may be asked about by who controls it
#define P_PIDDIR    5   // /proc/<pid>
#define P_PIDFILE   6   // /proc/<pid>/<name>
#define P_FD        7   // /proc/<pid>/fd/<index>

typedef struct {
    int kind;
    int pid;
    int index;          // in root_files, pid_files or the files of the network stack; a descriptor
} pnode_t;

typedef struct {
    uint32_t len;
    char data[];
} snapshot_t;

static const vnode_ops_t proc_vnode_ops;
static const file_ops_t proc_file_ops;

_Static_assert(PROC_MAX_FILES <= 128 && N_PID < 127, "ino_of has room for 256 numbers per process");

static uint64_t ino_of(int kind, int pid, int index) {
    uint64_t process = (uint64_t) (pid + 1) << 8;
    switch(kind) {
        case P_ROOT:    return 1;
        case P_FILE:    return 2 + index;
        case P_SELF:    return 3ULL << 40;
        case P_NETDIR:  return 1ULL << 40;
        case P_NETFILE: return (2ULL << 40) | index;
        case P_PIDDIR:  return process;
        case P_FD:      return process | 128 | index;
        default:        return process | (index + 1);
    }
}

static int type_of(int kind, int index) {
    if(kind == P_PIDFILE)
        return pid_files[index].type;
    if(kind == P_SELF || kind == P_FD)
        return FS_LINK;
    return kind == P_FILE || kind == P_NETFILE ? FS_FILE : FS_DIR;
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
    *n = (pnode_t) {kind, pid, index};
    vn = vnode_new(m, ino, type_of(kind, index), &proc_vnode_ops, &proc_file_ops, n);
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

/*
 * The process of n if the caller may ask about it as with object_query, that is
 * controls it: a reference, or NULL and why
 */
static process_t *process_of(const pnode_t *n, int *err) {
    process_t *p = proc_get(n->pid);
    *err = p == NULL ? VFS_ENOENT : subject_controls(p) ? VFS_OK : VFS_EACCES;
    if(*err == VFS_OK)
        return p;
    proc_put(p);
    return NULL;
}

// The first open descriptor of the process from fd on, -1: none
static int next_fd(process_t *p, int fd) {
    for(; fd < PROC_MAX_FILES; fd++) {
        vfile_t *f = fd_get(p, fd);
        fd_put(f);
        if(f)
            return fd;
    }
    return -1;
}

static int find_file(const pfile_t *files, int n, const char *name) {
    for(int i = 0; i < n; i++)
        if(strcmp(name, files[i].name) == 0)
            return i;
    return -1;
}

static int lookup_root(vnode_t *dir, const char *name, vnode_t **out) {
    int i = find_file(root_files, N_ROOT, name);
    if(i >= 0)
        return get_node(dir->mnt, P_FILE, 0, i, out);
    if(strcmp(name, "net") == 0)
        return get_node(dir->mnt, P_NETDIR, 0, 0, out);
    if(strcmp(name, "self") == 0)
        return get_node(dir->mnt, P_SELF, 0, 0, out);
    int pid = parse_pid(name);
    return pid < 0 || !proc_exists(pid) ? VFS_ENOENT : get_node(dir->mnt, P_PIDDIR, pid, 0, out);
}

static int lookup_fd(vnode_t *dir, const pnode_t *d, const char *name, vnode_t **out) {
    int r, fd = parse_pid(name);
    process_t *p = process_of(d, &r);
    if(p == NULL)
        return r;
    int there = fd >= 0 && next_fd(p, fd) == fd;
    proc_put(p);
    return there ? get_node(dir->mnt, P_FD, d->pid, fd, out) : VFS_ENOENT;
}

static int proc_lookup(vnode_t *dir, const char *name, vnode_t **out) {
    pnode_t *d = (pnode_t *) dir->priv;
    if(d->kind == P_ROOT)
        return lookup_root(dir, name, out);
    if(d->kind == P_PIDFILE)
        return lookup_fd(dir, d, name, out);
    if(d->kind == P_PIDDIR) {
        int i = find_file(pid_files, N_PID, name);
        return i < 0 || !proc_exists(d->pid) ? VFS_ENOENT : get_node(dir->mnt, P_PIDFILE, d->pid, i, out);
    }
    for(int i = 0; i < net_proc_count(); i++)
        if(strcmp(name, net_proc_name(i)) == 0)
            return get_node(dir->mnt, P_NETFILE, 0, i, out);
    return VFS_ENOENT;
}

// Positions in /proc: the files, "net", "self", then POS_PID + pid
#define POS_PID     0x10000

static int readdir_root(uint64_t pos, vfs_dirent_t *out) {
    if(pos < N_ROOT + 2) {
        out->is_dir = pos == N_ROOT;
        strcpy(out->name, pos < N_ROOT ? root_files[pos].name : pos == N_ROOT ? "net" : "self");
        return 1;
    }
    int pid = pos > 0x7FFFFFFF ? -1 : process_next_pid(pos > POS_PID ? (int) pos - POS_PID : 0);
    if(pid < 0)
        return 0;
    out->is_dir = 1;
    snprintf(out->name, sizeof(out->name), "%d", pid);
    out->next = (uint64_t) POS_PID + pid + 1;
    return 1;
}

static int readdir_fd(const pnode_t *d, uint64_t pos, vfs_dirent_t *out) {
    int r;
    process_t *p = process_of(d, &r);
    if(p == NULL)
        return r;
    int fd = pos < PROC_MAX_FILES ? next_fd(p, (int) pos) : -1;
    proc_put(p);
    if(fd < 0)
        return 0;
    snprintf(out->name, sizeof(out->name), "%d", fd);
    out->next = (uint64_t) fd + 1;
    return 1;
}

static int proc_readdir(vnode_t *dir, uint64_t pos, vfs_dirent_t *out) {
    pnode_t *d = (pnode_t *) dir->priv;
    memset(out, 0, sizeof(*out));
    out->next = pos + 1;
    if(d->kind == P_ROOT)
        return readdir_root(pos, out);
    if(d->kind == P_PIDFILE)
        return readdir_fd(d, pos, out);
    if(d->kind == P_PIDDIR && !proc_exists(d->pid))
        return VFS_ENOENT;
    if(pos >= (uint64_t) (d->kind == P_PIDDIR ? N_PID : net_proc_count()))
        return 0;
    strlcpy(out->name, d->kind == P_PIDDIR ? pid_files[pos].name : net_proc_name((int) pos), sizeof(out->name));
    out->is_dir = d->kind == P_PIDDIR && pid_files[pos].type == FS_DIR;
    return 1;
}

static int proc_readlink(vnode_t *vn, char *buf, int size) {
    pnode_t *n = (pnode_t *) vn->priv;
    process_t *p = get_cur_proc();
    if(n->kind == P_SELF) {
        if(p == NULL)
            return VFS_ENOENT;
        snprintf(buf, (size_t) size, "%d", p->thread_list->pid);
        return VFS_OK;
    }
    int r;
    if((p = process_of(n, &r)) == NULL)
        return r;
    kobject_t *o;
    r = task_process_object(n->pid, &o);
    if(r == 0) {
        r = (n->kind == P_FD ? &fd_link : &pid_files[n->index])->link(p, o, n->index, buf, size);
        kobj_put(o);
    }
    proc_put(p);
    return r == -EBADFD ? VFS_ENOENT : r;
}

/*
 * What a program must be allowed to, the same as for object_query: to look at the
 * machine for its files, to control a process for the process's. What ps shows of
 * one is also in the list of processes, which belongs to the machine
 */
static int may_open(pnode_t *n) {
    int inspect = subject_privileged(H_SUBJECT_PRIV_INSPECT);
    if(n->kind != P_PIDFILE || (inspect && pid_files[n->index].gen != gen_maps))
        return inspect;
    int r;
    proc_put(process_of(n, &r));
    return r != VFS_EACCES;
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
    .readlink = proc_readlink,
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
    .flags = FS_LINKS,
    .mount = procfs_mount,
};

void procfs_init() {
    vfs_mount("/proc", &procfs_type, "proc", NULL);
}
