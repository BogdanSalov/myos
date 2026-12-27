#include "diag.h"

/*
 * The hardware as the kernel sees it: drivers, disks, CPUs, clocks, random numbers
 */

static void print_property(const mx_property_record_t *p) {
    if(p->kind == MX_PROPERTY_TEXT)
        printf("%s", p->text);
    else if(p->kind == MX_PROPERTY_FLAG)
        printf("%s", p->value ? "yes" : "no");
    else
        printf(p->kind == MX_PROPERTY_HEX ? "0x%lx" : "%lu", UL(p->value));
}

int show_drivers(int n, char **args) {
    uint32_t count, nd, shown = 0;
    mx_property_record_t *list = need_list(MX_INFO_DRIVER_STATE, &count);
    mx_device_info_t *devices = need_list(MX_INFO_DEVICES, &nd);
    for(uint32_t i = 0; i < count; i++) {
        const mx_property_record_t *p = &list[i], *before = i ? p - 1 : NULL;
        const char *driver = strncmp(p->device, "usb/", 4) == 0 ? "usb-storage" : "";
        for(uint32_t k = 0; k < nd; k++)
            if(strcmp(devices[k].name, p->device) == 0)
                driver = devices[k].driver;
        if(n && strstr(p->device, args[0]) == NULL && strcmp(driver, args[0]) != 0 && strcmp(p->part, args[0]) != 0)
            continue;
        int same = shown++ && before && strcmp(before->device, p->device) == 0;
        if(!same)
            printf("%s%s %s", shown > 1 ? "\n\n" : "", p->device, driver);
        // The parts have a line each, the device one for every value
        if(p->part[0] && (!same || strcmp(before->part, p->part) != 0))
            printf("\n  %s:", p->part);
        printf(p->part[0] ? " %s=" : "\n  %-20s ", p->name);
        print_property(p);
    }
    printf(shown ? "\n" : "No driver tells about such a device\n");
    free(list);
    free(devices);
    return shown == 0;
}

int show_disks(int n, char **args) {
    (void) n;
    (void) args;
    uint32_t count;
    mx_disk_record_t *d = need_list(MX_INFO_DISKS, &count);
    printf("NAME    DRIVER  SIZE        SECTOR  FILESYSTEM  MODEL\n");
    for(uint32_t i = 0; i < count; i++) {
        char size[16] = "?";
        if(d[i].size)
            fmt_size(size, sizeof(size), d[i].size);
        printf("%-7s %-7s %-11s %-7u %-11s %s\n", d[i].name, d[i].driver, size, d[i].sector_size,
               d[i].filesystem[0] ? d[i].filesystem : "-", d[i].model);
    }
    free(d);
    mx_disk_cache_info_t c;
    need_info(MX_INFO_DISK_CACHE, &c);
    uint64_t total = c.hits + c.misses;
    printf("Sector cache: %u of %u sectors used, %lu hits, %lu misses (%lu%%), %lu reads and %lu writes to the drivers\n",
           c.used, c.sectors, UL(c.hits), UL(c.misses), UL(total ? c.hits * 100 / total : 0), UL(c.reads), UL(c.writes));
    return 0;
}

int show_cpus(int n, char **args) {
    static const char *const tsc[] = {"-", "in step", "moved", "NOT IN STEP"};
    (void) n;
    (void) args;
    uint32_t count, nv, nc;
    mx_cpu_record_t *c = need_list(MX_INFO_CPUS, &count);
    printf("CPU  APIC  PACKAGE/CORE/THREAD  RUNNING         QUEUED  SWITCHES   WAKEUPS  PULLED  PUSHED  BUSY  TSC\n");
    for(uint32_t i = 0; i < count; i++) {
        if(!(c[i].flags & MX_CPU_ONLINE)) {
            printf("%3u  %4u  not started\n", c[i].id, c[i].apic_id);
            continue;
        }
        uint64_t busy = c[i].user_ms + c[i].sys_ms, all = busy + c[i].idle_ms;
        char place[24];
        snprintf(place, sizeof(place), "%u/%u/%u", c[i].package_id, c[i].core_id, c[i].smt_id);
        printf("%3u  %4u  %-19s  %-14s %7u %9lu %9lu %7lu %7lu  %3lu%%  %s\n", c[i].id, c[i].apic_id, place,
               c[i].running[0] ? c[i].running : "-", c[i].queued, UL(c[i].switches), UL(c[i].wakeups), UL(c[i].pulled),
               UL(c[i].pushed), UL(all ? busy * 100 / all : 0), tsc[c[i].tsc_sync < 4 ? c[i].tsc_sync : 0]);
    }
    mx_interrupt_record_t *v = need_list(MX_INFO_INTERRUPTS, &nv);
    mx_interrupt_count_record_t *counts = need_list(MX_INFO_INTERRUPT_COUNTS, &nc);
    printf("\nVECTOR  GOES TO  SOURCE                    COUNT ON EACH CPU\n");
    for(uint32_t i = 0; i < nv; i++) {
        char to[12] = "-";
        if(v[i].target_cpu >= 0)
            snprintf(to, sizeof(to), "CPU %d", v[i].target_cpu);
        printf("0x%02x    %-7s  %-24s", v[i].vector, to, v[i].name);
        for(uint32_t k = 0; k < count; k++) {
            uint64_t times = 0;
            for(uint32_t j = 0; j < nc; j++)
                if(counts[j].vector == v[i].vector && counts[j].cpu == c[k].id)
                    times = counts[j].count;
            if(c[k].flags & MX_CPU_ONLINE)
                printf(" %9lu", UL(times));
        }
        printf("\n");
    }
    free(counts);
    free(v);
    free(c);
    return 0;
}

int show_timer(int n, char **args) {
    (void) n;
    (void) args;
    mx_timer_info_t i;
    need_info(MX_INFO_TIMER, &i);
    printf("Clock source:      %s, %lu Hz, resolution %u ns\n", i.clock_source, UL(i.clock_hz), i.resolution_ns);
    printf("Monotonic:         %lu ns\n", UL(i.monotonic_ns));
    printf("Realtime:          %lu.%09lu s since 1970\n", UL(i.realtime_ns / 1000000000), UL(i.realtime_ns % 1000000000));
    printf("TSC:               %lu Hz (%s), %s, deadline mode %s, %s\n", UL(i.tsc_hz), i.tsc_from,
           (i.flags & MX_TIMER_TSC_INVARIANT) ? "invariant" : "not invariant",
           (i.flags & MX_TIMER_TSC_DEADLINE) ? "supported" : "not supported",
           (i.flags & MX_TIMER_TSC_IN_STEP) ? "CPUs in step" : "CPUs NOT in step");
    if(i.flags & MX_TIMER_TSC_ADJUST)
        printf("TSC adjust:        %ld\n", (long) i.tsc_adjust);
    if(i.hpet_hz)
        printf("HPET:              %lu Hz, %d bit counter, %u comparators, vendor 0x%04x\n", UL(i.hpet_hz),
               (i.flags & MX_TIMER_HPET_64BIT) ? 64 : 32, i.hpet_comparators, i.hpet_vendor);
    if(i.pm_timer_port)
        printf("PM timer:          port 0x%x, %u bit\n", i.pm_timer_port, i.pm_timer_bits);
    printf("Event timer:       %s\n", i.event_timer);
    if(i.lapic_hz)
        printf("Local APIC timer:  %lu Hz\n", UL(i.lapic_hz));
    printf("IPI self test:     %s\n", (i.flags & MX_TIMER_IPI_OK) ? "ok" :
           (i.flags & MX_TIMER_LOCAL_APIC) ? "failed" : "no local APIC");
    printf("Watchdog:          %s, %lu NMIs", (i.flags & MX_TIMER_WATCHDOG) ? "on" : "off", UL(i.nmis));
    if(i.nmi_comparator >= 0)
        printf(", HPET comparator %d, GSI %u, %s", i.nmi_comparator, i.nmi_gsi,
               (i.flags & MX_TIMER_NMI_PERIODIC) ? "periodic" : "one-shot");
    printf("\n");
    return 0;
}

int show_random(int n, char **args) {
    (void) n;
    (void) args;
    mx_random_info_t i;
    need_info(MX_INFO_RANDOM, &i);
    if(i.flags & MX_RANDOM_READY)
        printf("Ready:          yes (%s, %lu ms after boot)\n", i.ready_by, UL(i.ready_ms));
    else
        printf("Ready:          no\n");
    printf("Pool bits:      %u of %u credited\n", i.pool_bits, i.pool_size_bits);
    printf("CPU generator:  %s%s%s, %lu words at boot\n", (i.flags & MX_RANDOM_RDSEED) ? "RDSEED " : "",
           (i.flags & MX_RANDOM_RDRAND) ? "RDRAND" : "none", (i.flags & MX_RANDOM_CPU_TRUSTED) ? "" : " (not trusted)",
           UL(i.cpu_words));
    printf("Jitter:         %lu samples, %lu bits\n", UL(i.jitter_samples), UL(i.jitter_bits));
    printf("Interrupts:     %lu fast pool dumps\n", UL(i.interrupt_dumps));
    printf("Input events:   %lu\n", UL(i.input_events));
    printf("Device bytes:   %lu\n", UL(i.device_bytes));
    printf("User bytes:     %lu\n", UL(i.user_bytes));
    printf("Reseeds:        %lu (last %lu ms ago), %lu extractions\n", UL(i.reseeds), UL(i.reseeded_ago_ms),
           UL(i.extractions));
    return 0;
}
