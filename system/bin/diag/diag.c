#include "diag.h"

/*
 * diag [command]   the state of the kernel and what is wrong with it (diag.h)
 */

void out_of_memory(void) {
    fprintf(stderr, "diag: out of memory\n");
    exit(1);
}

void *need_list(uint32_t topic, uint32_t *n) {
    void *list = system_list(topic, n);
    if(list == NULL) {
        fail("diag", "system");
        exit(1);
    }
    return list;
}

void need_info(uint32_t topic, void *record) {
    if(system_info(topic, record) < 0) {
        fail("diag", "system");
        exit(1);
    }
}

void fmt_ns(char *out, int len, uint64_t ns) {
    static const char *const units[] = {"ns", "us", "ms", "s"};
    int u = 0;
    uint64_t tenths = ns * 10;
    for(; u < 3 && tenths >= 10000; u++)
        tenths /= 1000;
    if(tenths < 100 && u)
        snprintf(out, len, "%lu.%lu %s", UL(tenths / 10), UL(tenths % 10), units[u]);
    else
        snprintf(out, len, "%lu %s", UL(tenths / 10), units[u]);
}

holder_t *load_holders(const mx_process_record_t *procs, uint32_t nprocs, uint32_t *n) {
    holder_t *list = calloc(nprocs + 1, sizeof(*list));
    if(list == NULL)
        out_of_memory();
    *n = 0;
    for(uint32_t i = 0; i < nprocs; i++) {
        mx_handle_t h;
        if((procs[i].flags & MX_PROCESS_KERNEL) || mx_process_open(system_handle(), procs[i].pid, &h) != MX_OK)
            continue;
        holder_t *x = &list[*n];
        x->pid = procs[i].pid;
        x->h = h_query_list(h, MX_INFO_PROCESS_HANDLES, &x->n);
        *n += x->h != NULL;         // (it may have ended meanwhile)
        mx_handle_close(h);
    }
    return list;
}

void free_holders(holder_t *h, uint32_t n) {
    for(uint32_t i = 0; i < n; i++)
        free(h[i].h);
    free(h);
}

static int overview(void) {
    mx_system_info_t s;
    mx_memory_info_t m;
    need_info(MX_INFO_SYSTEM, &s);
    need_info(MX_INFO_MEMORY, &m);
    char up[24];
    fmt_duration(up, sizeof(up), s.uptime_ms);
    printf("%s\nup %s, load %u.%02u %u.%02u %u.%02u, %u processes, %u threads, %lu of %lu MB free\n\n", s.version, up,
           s.load[0] / 1000, s.load[0] % 1000 / 10, s.load[1] / 1000, s.load[1] % 1000 / 10, s.load[2] / 1000,
           s.load[2] % 1000 / 10, s.processes, s.threads, UL(m.free_kb / 1024), UL(m.total_kb / 1024));
    int stuck = count_stuck(1);
    if(stuck == 0)
        printf("No thread waits for something that can't happen.\n");
    printf("\n");
    show_latency(0, NULL);
    return stuck != 0;
}

static const struct {
    const char *name;
    int (*run)(int n, char **args);
    const char *args, *help;
} commands[] = {
    {"waits", show_waits, "[-s] [pid]", "who waits for what and who can wake it (-s: kernel stacks)"},
    {"leaks", show_leaks, "[seconds]", "what has grown meanwhile: objects, memory, handles, files"},
    {"time", show_time, "[pid]", "where the time of processes went, or of the threads of one"},
    {"latency", show_latency, "", "how long wake-ups, interrupts and disks take, and the worst case"},
    {"drivers", show_drivers, "[device]", "what the drivers tell about their hardware"},
    {"disks", show_disks, "", "disks and the cache of their sectors"},
    {"cpus", show_cpus, "", "run queues, interrupts and clocks of the CPUs"},
    {"timer", show_timer, "", "the clock and the event timers"},
    {"random", show_random, "", "the random number generator"},
};
#define N_COMMANDS  ((int) (sizeof(commands) / sizeof(commands[0])))

static int usage(void) {
    printf("usage: diag             an overview; exit code 1 if threads block each other\n");
    for(int i = 0; i < N_COMMANDS; i++)
        printf("       diag %-8s %-10s %s\n", commands[i].name, commands[i].args, commands[i].help);
    printf("Who holds an object: handles -k <koid>\n");
    return 2;
}

int main(int argc, char **argv) {
    if(argc < 2)
        return overview();
    for(int i = 0; i < N_COMMANDS; i++)
        if(strcmp(argv[1], commands[i].name) == 0)
            return commands[i].run(argc - 2, argv + 2);
    return usage();
}
