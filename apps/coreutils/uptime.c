#include "util.h"

/*
 * uptime   time since boot, CPU use, programs (from /proc)
 */
int main() {
    sysinfo_t s;
    if(proc_sysinfo(&s) != 0) {
        printf("uptime: cannot read /proc\n");
        return 1;
    }
    char up[24], busy[24];
    fmt_duration(up, sizeof(up), s.uptime_ms);
    fmt_duration(busy, sizeof(busy), s.uptime_ms - s.idle_ms);
    int load = s.uptime_ms ? (int) ((s.uptime_ms - s.idle_ms) * 100 / s.uptime_ms) : 0;
    char bar[32];
    fmt_bar(bar, 20, load);
    printf("up %s (%lu ms)\n", up, (unsigned long) s.uptime_ms);
    printf("CPU busy %s of the time: %d%% %s\n", busy, load, bar);
    printf("%u processes, free memory %lu MB of %lu MB\n", s.nproc,
           (unsigned long) (s.mem_free_kb / 1024), (unsigned long) (s.mem_total_kb / 1024));
    return 0;
}
