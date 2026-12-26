#ifndef PROCTEXT_H
#define PROCTEXT_H

/*
 * Helpers for the text files of /proc ("Key:   value" lines)
 */

#include <types.h>
#include "sysinfo.h"

#ifdef __cplusplus
extern "C" {
#endif

// A whole text file into buf (at most max - 1 bytes): its length, -1 if it can't be read
int read_text(char *path, char *buf, int max);
// Value of the line "key: value" (after the spaces), NULL if there is none
char *text_field(char *text, char *key);
uint64_t text_num(char *text, char *key);          // 0 if missing
uint64_t text_hex(char *text, char *key);          // bare hex digits; 0 if missing
void text_str(char *text, char *key, char *out, int max);
uint64_t parse_dec(char **p);       // moves *p after the number
uint64_t parse_hex(char **p);
int is_number(char *s);
// Process ids from the directories of /proc, -1 if /proc is missing
int proc_pids(int *pids, int max);
// One process from /proc/<pid>/status
int proc_status(int pid, procinfo_t *o);
// System information (memory, uptime, screen, process count): 0, -1 without /proc
int proc_sysinfo(sysinfo_t *s);
// All the processes (by pid): their number, -1 if /proc is missing
int proc_list(procinfo_t *list, int max);
// The firmware's memory map (/proc/memmap): the number of regions, -1 on error
int proc_memmap(memregion_t *list, int max);

#ifdef __cplusplus
}
#endif

#endif
