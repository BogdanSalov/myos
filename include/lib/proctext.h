#ifndef PROCTEXT_H
#define PROCTEXT_H

/*
 * Helpers for the text files of /proc ("Key:   value" lines)
 */

#include "../types.h"
#include "sysinfo.h"

// A whole text file into buf (at most max - 1 bytes): its length, -1 if it can't be read
int read_text(char *path, char *buf, int max);
// Value of the line "key: value" (after the spaces), NULL if there is none
char *text_field(char *text, char *key);
uint64_t text_num(char *text, char *key);          // 0 if missing
void text_str(char *text, char *key, char *out, int max);
uint64_t parse_dec(char **p);       // moves *p after the number
uint64_t parse_hex(char **p);
int is_number(char *s);
// Process ids from the directories of /proc, -1 if /proc is missing
int proc_pids(int *pids, int max);
// One process from /proc/<pid>/status
int proc_status(int pid, procinfo_t *o);

#endif
