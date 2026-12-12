#include "util.h"

/*
 * cpuinfo (also "cpuid")   processor information read with the CPUID instruction
 *   -a: all the feature flags (otherwise only the most important ones)
 */

typedef struct {
    uint32_t a, b, c, d;
} regs_t;

static regs_t cpuid(uint32_t leaf, uint32_t sub) {
    regs_t r;
    asm volatile("cpuid" : "=a" (r.a), "=b" (r.b), "=c" (r.c), "=d" (r.d) : "a" (leaf), "c" (sub));
    return r;
}

static uint64_t rdtsc() {
    uint32_t lo, hi;
    asm volatile("rdtsc" : "=a" (lo), "=d" (hi));
    return ((uint64_t) hi << 32) | lo;
}

typedef struct {
    int reg;        // 0 = ecx, 1 = edx, 2 = ebx
    int bit;
    char *name;
    int important;
} flag_t;

// CPUID leaf 1
static flag_t flags1[] = {
    {1, 0, "fpu", 0}, {1, 4, "tsc", 1}, {1, 5, "msr", 0}, {1, 6, "pae", 1}, {1, 8, "cx8", 0},
    {1, 9, "apic", 1}, {1, 11, "sep", 0}, {1, 12, "mtrr", 0}, {1, 13, "pge", 0}, {1, 15, "cmov", 0},
    {1, 16, "pat", 0}, {1, 19, "clflush", 0}, {1, 23, "mmx", 1}, {1, 24, "fxsr", 0}, {1, 25, "sse", 1},
    {1, 26, "sse2", 1}, {1, 28, "htt", 1}, {0, 0, "sse3", 1}, {0, 1, "pclmulqdq", 0}, {0, 5, "vmx", 1},
    {0, 6, "smx", 0}, {0, 7, "est", 0}, {0, 9, "ssse3", 1}, {0, 12, "fma", 1}, {0, 13, "cx16", 0},
    {0, 19, "sse4.1", 1}, {0, 20, "sse4.2", 1}, {0, 21, "x2apic", 1}, {0, 22, "movbe", 0},
    {0, 23, "popcnt", 1}, {0, 24, "tsc-deadline", 0}, {0, 25, "aes", 1}, {0, 26, "xsave", 0},
    {0, 27, "osxsave", 0}, {0, 28, "avx", 1}, {0, 29, "f16c", 0}, {0, 30, "rdrand", 1},
    {0, 31, "hypervisor", 1},
};

// CPUID leaf 7, subleaf 0
static flag_t flags7[] = {
    {2, 0, "fsgsbase", 0}, {2, 3, "bmi1", 0}, {2, 4, "hle", 0}, {2, 5, "avx2", 1}, {2, 7, "smep", 1},
    {2, 8, "bmi2", 0}, {2, 9, "erms", 0}, {2, 10, "invpcid", 0}, {2, 11, "rtm", 0},
    {2, 16, "avx512f", 1}, {2, 17, "avx512dq", 0}, {2, 18, "rdseed", 1}, {2, 19, "adx", 0},
    {2, 20, "smap", 1}, {2, 23, "clflushopt", 0}, {2, 24, "clwb", 0}, {2, 28, "avx512cd", 0},
    {2, 29, "sha", 1}, {2, 30, "avx512bw", 0}, {2, 31, "avx512vl", 0}, {0, 1, "avx512vbmi", 0},
    {0, 2, "umip", 0}, {0, 3, "pku", 0}, {0, 7, "cet-ss", 0}, {0, 8, "gfni", 0}, {0, 9, "vaes", 0},
    {0, 22, "rdpid", 0}, {1, 4, "fsrm", 0}, {1, 20, "cet-ibt", 0}, {1, 26, "ibrs", 0},
};

// CPUID leaf 0x80000001
static flag_t flags_ext[] = {
    {1, 11, "syscall", 1}, {1, 20, "nx", 1}, {1, 26, "1gb-pages", 1}, {1, 27, "rdtscp", 0},
    {1, 29, "long-mode", 1}, {0, 0, "lahf-lm", 0}, {0, 2, "svm", 1}, {0, 5, "lzcnt", 0},
    {0, 6, "sse4a", 0}, {0, 8, "prefetchw", 0},
};

static int col = 0;

static void print_flags(flag_t *f, int count, regs_t r, int all) {
    for(int i = 0; i < count; i++) {
        uint32_t v = f[i].reg == 0 ? r.c : (f[i].reg == 1 ? r.d : r.b);
        if(!(v & (1U << f[i].bit)) || (!all && !f[i].important))
            continue;
        int len = strlen(f[i].name) + 1;
        if(col + len > 72) {
            printf("\n                 ");
            col = 0;
        }
        printf(" %s", f[i].name);
        col += len;
    }
}

static void copy_regs(char *out, regs_t r) {
    memcpy(out, &r.a, 4);
    memcpy(out + 4, &r.b, 4);
    memcpy(out + 8, &r.c, 4);
    memcpy(out + 12, &r.d, 4);
}

static void caches_intel(uint32_t max) {
    if(max < 4)
        return;
    for(int i = 0; i < 16; i++) {
        regs_t r = cpuid(4, i);
        int type = r.a & 31;
        if(type == 0)
            break;
        int level = (r.a >> 5) & 7;
        uint32_t ways = ((r.b >> 22) & 0x3FF) + 1;
        uint32_t parts = ((r.b >> 12) & 0x3FF) + 1;
        uint32_t line = (r.b & 0xFFF) + 1;
        uint32_t sets = r.c + 1;
        uint32_t size = ways * parts * line * sets;
        uint32_t shared = ((r.a >> 14) & 0xFFF) + 1;
        char sz[16];
        fmt_size(sz, sizeof(sz), size);
        printf("  L%d %-12s %8s  %u-way, %u byte lines, shared by %u threads\n", level,
               type == 1 ? "data" : (type == 2 ? "instruction" : "unified"), sz, ways, line, shared);
    }
}

static void caches_amd(uint32_t max_ext) {
    if(max_ext >= 0x80000005) {
        regs_t r = cpuid(0x80000005, 0);
        printf("  L1 data         %5u KB  %u-way, %u byte lines\n", r.c >> 24, (r.c >> 16) & 0xFF, r.c & 0xFF);
        printf("  L1 instruction  %5u KB  %u-way, %u byte lines\n", r.d >> 24, (r.d >> 16) & 0xFF, r.d & 0xFF);
    }
    if(max_ext >= 0x80000006) {
        regs_t r = cpuid(0x80000006, 0);
        if(r.c >> 16)
            printf("  L2 unified      %5u KB  %u byte lines\n", r.c >> 16, r.c & 0xFF);
        if(r.d >> 18)
            printf("  L3 unified      %5u KB  %u byte lines\n", (r.d >> 18) * 512, r.d & 0xFF);
    }
}

int main(int argc, char **argv) {
    int all = (argc > 1 && strcmp(argv[1], "-a") == 0);
    char vendor[13], brand[49];
    regs_t r = cpuid(0, 0);
    uint32_t max = r.a;
    memcpy(vendor, &r.b, 4);
    memcpy(vendor + 4, &r.d, 4);
    memcpy(vendor + 8, &r.c, 4);
    vendor[12] = 0;

    uint32_t max_ext = cpuid(0x80000000, 0).a;
    brand[0] = 0;
    if(max_ext >= 0x80000004) {
        for(int i = 0; i < 3; i++)
            copy_regs(brand + i * 16, cpuid(0x80000002 + i, 0));
        brand[48] = 0;
    }
    char *b = brand;
    while(*b == ' ')
        b++;

    regs_t r1 = cpuid(1, 0);
    uint32_t family = (r1.a >> 8) & 0xF, model = (r1.a >> 4) & 0xF, stepping = r1.a & 0xF;
    if(family == 0xF)
        family += (r1.a >> 20) & 0xFF;
    if(family == 0x6 || family >= 0xF)
        model += ((r1.a >> 16) & 0xF) << 4;

    printf("Processor        %s\n", *b ? b : "(no brand string)");
    printf("Vendor           %s\n", vendor);
    printf("Family/model     family %u, model %u (0x%x), stepping %u\n", family, model, model, stepping);
    printf("Logical CPUs     %u per package (CPUID), APIC id %u (the CPU this runs on)\n",
           (r1.d & (1 << 28)) ? (r1.b >> 16) & 0xFF : 1, r1.b >> 24);
    long conf = sysconf(_SC_NPROCESSORS_CONF), onln = sysconf(_SC_NPROCESSORS_ONLN);
    printf("CPUs in MyOS   %ld running of %ld listed by the firmware\n", onln, conf);
    if(max_ext >= 0x80000008) {
        regs_t r8 = cpuid(0x80000008, 0);
        printf("Address sizes    %u bits physical, %u bits virtual\n", r8.a & 0xFF, (r8.a >> 8) & 0xFF);
    }
    printf("CPUID leaves     0x%x basic, 0x%x extended\n", max, max_ext);

    if(r1.c & (1U << 31)) {
        char hv[13];
        regs_t h = cpuid(0x40000000, 0);
        memcpy(hv, &h.b, 4);
        memcpy(hv + 4, &h.c, 4);
        memcpy(hv + 8, &h.d, 4);
        hv[12] = 0;
        char *name = hv;
        if(strcmp(hv, "TCGTCGTCGTCG") == 0) name = "QEMU (TCG emulation)";
        else if(strcmp(hv, "KVMKVMKVM") == 0) name = "KVM";
        else if(strcmp(hv, "VBoxVBoxVBox") == 0) name = "VirtualBox";
        else if(strcmp(hv, "VMwareVMware") == 0) name = "VMware";
        else if(strcmp(hv, "Microsoft Hv") == 0) name = "Hyper-V";
        printf("Hypervisor       %s\n", name);
    }

    // Frequency: from CPUID 0x16 if the CPU reports it, and measured with the TSC
    if(max >= 0x16) {
        regs_t f = cpuid(0x16, 0);
        if(f.a)
            printf("Frequency        %u MHz base, %u MHz max (CPUID)\n", f.a & 0xFFFF, f.b & 0xFFFF);
    }
    if(r1.d & (1 << 4)) {
        unsigned long t0 = ticks();
        uint64_t c0 = rdtsc();
        msleep(200);
        uint64_t c1 = rdtsc();
        unsigned long dt = ticks() - t0;
        if(dt)
            printf("TSC frequency    %lu MHz (measured over %lu ms)%s\n", (unsigned long) ((c1 - c0) / dt / 1000), dt,
                   (max_ext >= 0x80000007 && (cpuid(0x80000007, 0).d & (1 << 8))) ? ", invariant" : "");
    }

    printf("Caches\n");
    if(strcmp(vendor, "GenuineIntel") == 0)
        caches_intel(max);
    else
        caches_amd(max_ext);

    printf("Features        ");
    col = 0;
    print_flags(flags1, sizeof(flags1) / sizeof(flags1[0]), r1, all);
    if(max >= 7)
        print_flags(flags7, sizeof(flags7) / sizeof(flags7[0]), cpuid(7, 0), all);
    if(max_ext >= 0x80000001)
        print_flags(flags_ext, sizeof(flags_ext) / sizeof(flags_ext[0]), cpuid(0x80000001, 0), all);
    printf("\n");
    if(!all)
        printf("(cpuinfo -a shows all the features)\n");
    return 0;
}
