/*
 * Who waits for whom (kernel/proc/waits.c): the sleeping threads with what they
 * sleep for, their objects and their kernel stacks
 */

#ifndef PROC_WAITS_H
#define PROC_WAITS_H

#include <proc/info.h>

// The class (MX_WAIT_*) of a reason given with waitq_reason, NULL too
uint32_t wait_class(const char *what);

void waits_list(info_buf_t *b);             // MX_INFO_WAITS
void wait_objects_list(info_buf_t *b);      // MX_INFO_WAIT_OBJECTS

#endif
