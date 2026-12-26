#include "util.h"

/*
 * proc [-l]   processes: state, CPU use, memory
 *   -l: directory, open files and memory of every process
 */
static char *state_name(mx_process_record_t *p) {
    if((p->flags & MX_PROCESS_KILLED) && p->state != MX_PROCESS_STOPPED)
        return "stopping";
    switch(p->state) {
        case MX_PROCESS_RUNNING: return "running";
        case MX_PROCESS_NEW:     return "new";
        default:                return "stopped";
    }
}

static int by_pid(const void *a, const void *b) {
    return ((const mx_process_record_t *) a)->pid - ((const mx_process_record_t *) b)->pid;
}

int main(int argc, char **argv) {
    int longfmt = (argc > 1 && strcmp(argv[1], "-l") == 0);
    mx_system_info_t s;
    uint32_t n;
    mx_process_record_t *list = system_list(MX_INFO_PROCESSES, &n);
    if(list == NULL || system_info(MX_INFO_SYSTEM, &s) < 0) {
        fail("proc", "system");
        return 1;
    }
    qsort(list, n, sizeof(*list), by_pid);

    printf("  PID  PPID  STATE     TYPE     CPU   CPU TIME     MEMORY   STARTED   NAME\n");
    uint64_t total_mem = 0;
    for(uint32_t i = 0; i < n; i++) {
        mx_process_record_t *p = &list[i];
        int kernel = (p->flags & MX_PROCESS_KERNEL) != 0;
        uint64_t alive = s.uptime_ms > p->start_ms ? s.uptime_ms - p->start_ms : 0;
        int cpu = alive ? (int) (p->cpu_ms * 100 / alive) : 0;
        uint64_t mem_kb = p->image_kb + p->stack_kb + p->heap_kb + p->mapped_kb + p->kernel_stack_kb;
        total_mem += mem_kb;
        char t_cpu[24], t_start[24], mem[16];
        fmt_duration(t_cpu, sizeof(t_cpu), p->cpu_ms);
        fmt_duration(t_start, sizeof(t_start), p->start_ms);
        fmt_size(mem, sizeof(mem), mem_kb * 1024);
        printf("%5d %5d  %-8s  %-7s %3d%%  %9s  %9s  %8s   %s%s\n", p->pid, p->ppid, state_name(p),
               kernel ? "kernel" : ((p->flags & MX_PROCESS_BACKGROUND) ? "backgr." : "program"),
               cpu, t_cpu, mem, t_start, p->name, (p->flags & MX_PROCESS_FOREGROUND) ? " (keyboard)" : "");
        if(longfmt) {
            if(!kernel)
                printf("         directory: %s\n", p->cwd);
            if(kernel)
                printf("         kernel stack %lu KB\n", (unsigned long) p->kernel_stack_kb);
            else
                printf("         image %lu KB, stack %lu KB, heap %lu KB, mapped %lu KB, kernel stack %lu KB, %u open files\n",
                       (unsigned long) p->image_kb, (unsigned long) p->stack_kb, (unsigned long) p->heap_kb,
                       (unsigned long) p->mapped_kb,
                       (unsigned long) p->kernel_stack_kb, p->files);
        }
    }
    int busy = s.uptime_ms ? (int) ((s.uptime_ms - s.idle_ms) * 100 / s.uptime_ms) : 0;
    char up[24], mem[16];
    fmt_duration(up, sizeof(up), s.uptime_ms);
    fmt_size(mem, sizeof(mem), total_mem * 1024);
    printf("%u processes, %s of memory; up %s, CPU busy %d%% of the time\n", n, mem, up, busy);
    return 0;
}
