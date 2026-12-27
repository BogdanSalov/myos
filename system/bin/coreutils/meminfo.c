#include "util.h"

/*
 * meminfo   physical memory, kernel memory, programs, firmware memory map
 */
static char *region_type(uint32_t t) {
    switch(t) {
        case 1: return "usable";
        case 2: return "reserved";
        case 3: return "ACPI tables";
        case 4: return "ACPI NVS";
        case 5: return "bad memory";
        default: return "other";
    }
}

int main() {
    mx_memory_info_t m;
    mx_display_info_t screen;
    mx_system_info_t s;
    uint32_t n, regions;
    mx_process_record_t *list = system_list(MX_INFO_PROCESSES, &n);
    mx_memory_region_record_t *map = system_list(MX_INFO_MEMORY_MAP, &regions);
    if(list == NULL || map == NULL || system_info(MX_INFO_MEMORY, &m) < 0 ||
       system_info(MX_INFO_DISPLAY, &screen) < 0 || system_info(MX_INFO_SYSTEM, &s) < 0) {
        fail("meminfo", "system");
        return 1;
    }
    uint64_t used = m.total_kb - m.free_kb;
    int pct = m.total_kb ? (int) (used * 100 / m.total_kb) : 0;
    char bar[40], a[16], b[16], c[16];
    fmt_bar(bar, 30, pct);

    printf("Physical memory\n");
    fmt_size(a, sizeof(a), m.installed_kb * 1024);
    printf("  installed         %10s  (reported by the firmware)\n", a);
    fmt_size(a, sizeof(a), m.total_kb * 1024);
    printf("  managed           %10s  (the kernel uses the first 4 GB)\n", a);
    fmt_size(a, sizeof(a), used * 1024);
    printf("  used              %10s  %d%% %s\n", a, pct, bar);
    fmt_size(a, sizeof(a), m.free_kb * 1024);
    printf("  free              %10s\n", a);
    fmt_size(a, sizeof(a), m.page_cache_kb * 1024);
    printf("  files in memory   %10s  (part of used, given back when needed)\n", a);
    printf("  page size         %7u B\n", s.page_size);

    printf("Kernel\n");
    fmt_size(a, sizeof(a), m.kernel_area_kb * 1024);
    printf("  kernel area       %10s  (identity mapped, not given to programs)\n", a);
    fmt_size(a, sizeof(a), m.kernel_image_kb * 1024);
    printf("  kernel image      %10s\n", a);
    fmt_size(a, sizeof(a), m.kernel_heap_kb * 1024);
    fmt_size(b, sizeof(b), m.kernel_heap_used_kb * 1024);
    int hp = m.kernel_heap_kb ? (int) (m.kernel_heap_used_kb * 100 / m.kernel_heap_kb) : 0;
    printf("  kernel heap       %10s  %s used (%d%%)\n", a, b, hp);
    if(screen.bpp) {
        fmt_size(a, sizeof(a), m.framebuffer_kb * 1024);
        printf("  screen buffer     %10s  (%ux%u, %u bits per pixel)\n", a, screen.width, screen.height, screen.bpp);
    } else {
        printf("  screen            none\n");
    }

    printf("Programs\n");
    int programs = 0;
    for(uint32_t i = 0; i < n; i++) {
        mx_process_record_t *p = &list[i];
        if(p->flags & MX_PROCESS_KERNEL)
            continue;
        programs++;
        uint64_t total = p->image_kb + p->stack_kb + p->heap_kb + p->mapped_kb;
        fmt_size(a, sizeof(a), total * 1024);
        fmt_size(b, sizeof(b), p->heap_kb * 1024);
        fmt_size(c, sizeof(c), p->image_kb * 1024);
        printf("  %5d %-12s %10s  (code+data %s, stack %lu KB, heap %s, mapped %lu KB)\n", p->pid, p->name, a, c,
               (unsigned long) p->stack_kb, b, (unsigned long) p->mapped_kb);
    }
    if(!programs)
        printf("  none\n");

    printf("Memory map from the firmware\n");
    for(uint32_t i = 0; i < regions; i++) {
        fmt_size(a, sizeof(a), map[i].length);
        printf("  %016lx - %016lx  %9s  %s\n", (unsigned long) map[i].base,
               (unsigned long) (map[i].base + map[i].length - 1), a, region_type(map[i].type));
    }
    return 0;
}
