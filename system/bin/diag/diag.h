/*
 * diag: what is wrong with the system, from what the kernel tells about its objects
 * (object_info.h). The kernel only gives the facts; what follows from them is found here
 */
#ifndef DIAG_H
#define DIAG_H

#include "../coreutils/util.h"

#define UL(x)   ((unsigned long) (x))

// A whole list (malloc'ed): the program ends if the kernel doesn't give it
void *need_list(uint32_t topic, uint32_t *n);
void need_info(uint32_t topic, void *record);
void out_of_memory(void);
// "1.3 us", "12 ms"
void fmt_ns(char *out, int len, uint64_t ns);

// Every process with its handles, by pid; without those the caller doesn't control
typedef struct {
    int32_t pid;
    uint32_t n;
    mx_handle_record_t *h;
} holder_t;
holder_t *load_holders(const mx_process_record_t *procs, uint32_t nprocs, uint32_t *n);
void free_holders(holder_t *h, uint32_t n);

// The commands: the exit code. args[0..n-1] is what follows the name
int show_waits(int n, char **args);         // waits.c
int count_stuck(int print);                 // threads that nobody can wake any more
int show_leaks(int n, char **args);         // usage.c
int show_time(int n, char **args);
int show_latency(int n, char **args);
int show_drivers(int n, char **args);       // machine.c
int show_disks(int n, char **args);
int show_cpus(int n, char **args);
int show_timer(int n, char **args);
int show_random(int n, char **args);

#endif
