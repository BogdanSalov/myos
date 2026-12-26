#include "util.h"

/*
 * uptime   time since boot, CPU use, programs
 */
int main() {
    mx_system_info_t s;
    mx_memory_info_t m;
    if(system_info(MX_INFO_SYSTEM, &s) < 0 || system_info(MX_INFO_MEMORY, &m) < 0) {
        fail("uptime", "system");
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
    printf("%u processes, free memory %lu MB of %lu MB\n", s.processes,
           (unsigned long) (m.free_kb / 1024), (unsigned long) (m.total_kb / 1024));
    return 0;
}
