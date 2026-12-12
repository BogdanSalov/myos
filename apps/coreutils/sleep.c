#include "util.h"
#include <time.h>
#include <math.h>

/*
 * sleep <seconds>   waits (fractions too: sleep 0.25; suffixes s, m, h: sleep 2m)
 */
int main(int argc, char **argv) {
    if(argc < 2) {
        printf("usage: sleep <seconds>  (0.5, 10, 2m, 1h)\n");
        return 1;
    }
    double total = 0;
    for(int i = 1; i < argc; i++) {
        char *end;
        double v = strtod(argv[i], &end);
        if(end == argv[i] || v < 0 || isnan(v)) {
            fprintf(stderr, "sleep: %s: not a number\n", argv[i]);
            return 1;
        }
        if(*end == 'm')
            v *= 60;
        else if(*end == 'h')
            v *= 3600;
        else if(*end == 'd')
            v *= 86400;
        total += v;
    }
    struct timespec req, rem;
    req.tv_sec = (time_t) total;
    req.tv_nsec = (long) ((total - (double) req.tv_sec) * 1e9);
    while(nanosleep(&req, &rem) < 0 && errno == EINTR)
        req = rem;
    return 0;
}
