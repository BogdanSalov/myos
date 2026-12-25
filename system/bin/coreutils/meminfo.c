#include "util.h"

/*
 * meminfo   physical memory, kernel memory, processes, firmware memory map
 *           (read from /proc/meminfo, /proc/<pid>/status and /proc/memmap)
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
    sysinfo_t s;
    if(proc_sysinfo(&s) != 0) {
        printf("meminfo: cannot read /proc\n");
        return 1;
    }
    uint64_t used = s.mem_total_kb - s.mem_free_kb;
    int pct = s.mem_total_kb ? (int) (used * 100 / s.mem_total_kb) : 0;
    char bar[40], a[16], b[16], c[16];
    fmt_bar(bar, 30, pct);

    printf("Physical memory\n");
    fmt_size(a, sizeof(a), s.mem_installed_kb * 1024);
    printf("  installed         %10s  (reported by the firmware)\n", a);
    fmt_size(a, sizeof(a), s.mem_total_kb * 1024);
    printf("  managed           %10s  (the kernel uses the first 4 GB)\n", a);
    fmt_size(a, sizeof(a), used * 1024);
    printf("  used              %10s  %d%% %s\n", a, pct, bar);
    fmt_size(a, sizeof(a), s.mem_free_kb * 1024);
    printf("  free              %10s\n", a);
    printf("  page size         %7u B\n", s.page_size);

    printf("Kernel\n");
    fmt_size(a, sizeof(a), s.mem_kernel_kb * 1024);
    printf("  kernel area       %10s  (identity mapped, not given to programs)\n", a);
    fmt_size(a, sizeof(a), s.kernel_image_kb * 1024);
    printf("  kernel image      %10s\n", a);
    fmt_size(a, sizeof(a), s.kernel_heap_kb * 1024);
    fmt_size(b, sizeof(b), s.kernel_heap_used_kb * 1024);
    int hp = s.kernel_heap_kb ? (int) (s.kernel_heap_used_kb * 100 / s.kernel_heap_kb) : 0;
    printf("  kernel heap       %10s  %s used (%d%%)\n", a, b, hp);
    if(s.screen_bpp) {
        fmt_size(a, sizeof(a), s.framebuffer_kb * 1024);
        printf("  screen buffer     %10s  (%ux%u, %u bits per pixel)\n", a, s.screen_width, s.screen_height, s.screen_bpp);
    } else {
        printf("  screen            text mode %ux%u\n", s.screen_width, s.screen_height);
    }

    static procinfo_t list[64];
    int n = proc_list(list, 64);
    printf("Programs\n");
    int programs = 0;
    for(int i = 0; i < n; i++) {
        procinfo_t *p = &list[i];
        if(p->kernel)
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

    // "base length type name" in hexadecimal
    static char text[4096];
    printf("Memory map from the firmware\n");
    if(read_text("/proc/memmap", text, sizeof(text)) >= 0) {
        char *p = text;
        while(*p) {
            uint64_t base = parse_hex(&p);
            while(*p == ' ')
                p++;
            uint64_t length = parse_hex(&p);
            while(*p == ' ')
                p++;
            uint32_t type = parse_dec(&p);
            fmt_size(a, sizeof(a), length);
            printf("  %016lx - %016lx  %9s  %s\n", (unsigned long) base,
                   (unsigned long) (base + length - 1), a, region_type(type));
            char *nl = strchr(p, '\n');
            if(nl == NULL)
                break;
            p = nl + 1;
        }
    }
    return 0;
}
