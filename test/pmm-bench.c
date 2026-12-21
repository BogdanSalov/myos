#include "pmm-host.h"

static long now(void) {
    struct timestamp t;
    clock_gettime(1, &t);
    return t.sec * 1000000000L + t.ns;
}

static void *pages[4096];
static void workload(int run) {
    if(run) {
        for(int i = 0; i < 16; i++) {
            pages[i] = pmm_malloc_contiguous(256);
            if(!pages[i])
                abort();
        }
        for(int i = 0; i < 16; i++)
            pmm_free_range(pages[i], 256);
    } else {
        for(int i = 0; i < 4096; i++) {
            pages[i] = pmm_malloc();
            if(!pages[i])
                abort();
        }
        for(int i = 0; i < 4096; i++)
            pmm_free(pages[i]);
    }
}

int main(int argc, char **argv) {
    if(argc != 3)
        return 2;
    unsigned prefix = atoi(argv[1]);
    int run = atoi(argv[2]);
    if(prefix < 8 || prefix > 3072)
        return 2;
    mem_region_t region = {.size = 20, .addr_low = prefix << 20,
                           .len_low = 128 << 20, .type = 1};
    pmm_init(0, &region, sizeof(region));
    unsigned before = get_used_blocks();
    workload(run);
#ifdef CACHE_SIM
    CACHEGRIND_START_INSTRUMENTATION;
    workload(run);
    CACHEGRIND_STOP_INSTRUMENTATION;
#else
    long times[11];
    for(int j = 0; j < 11; j++) {
        long start = now();
        workload(run);
        long t = now() - start;
        int i = j;
        while(i && times[i-1] > t) {
            times[i] = times[i-1];
            i--;
        }
        times[i] = t;
    }
    printf("%u MiB prefix, %s, median %ld ns\n", prefix, run ? "16 runs" : "4096 frames", times[5]);
#endif
    if(before != get_used_blocks())
        abort();
    return 0;
}
